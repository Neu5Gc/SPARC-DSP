// SPDX-License-Identifier: AGPL-3.0-only
#include "AppTest.h"
#include "Audio/Engine/AudioEngine.h"
#include "Audio/Spatial/InstalledHeadphoneExport.h"
#include "Audio/Spatial/IrExport.h"
#include "Brir/BrirData.h"
#include "Measurements/DenseGaussianSmoothing.h"
#include "Persistence/AppStateStore.h"
#include "ResponsiveScrollablePage.h"
#include "SparcLookAndFeel.h"
#include "Ui/Analysis/AnalysisComponent.h"
#include "Ui/Analysis/AnalysisPlotPresentation.h"
#include "Ui/Analysis/AnalysisText.h"
#include "Ui/Analysis/PlotNavigation.h"
#include "Ui/Export/IrExportComponent.h"
#include "Ui/Workflow/SetupAssistant.h"
#include "Xtc/Adaptive/AdaptiveStaticFilterRenderer.h"
#include "Xtc/Evaluation/AnalysisDisplayPolicy.h"
#include "Xtc/Evaluation/XtcAnalysis.h"
#include <atomic>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <random>
#include <set>
#include <utility>
#if JUCE_MAC
 #include <CoreFoundation/CoreFoundation.h>
#elif JUCE_WINDOWS
 #ifndef NOMINMAX
  #define NOMINMAX
 #endif
 #ifndef WIN32_LEAN_AND_MEAN
  #define WIN32_LEAN_AND_MEAN
 #endif
 #include <windows.h>
#endif

using namespace sparc::test;

namespace xtc
{
AnalysisResult buildDisplayAnalysisResultFromRaw (const AnalysisResult&, AnalysisSmoothingMode,
                                                  const std::function<bool()>&, bool includeDeveloperPlots);
bool mergeComparisonPlots (AnalysisResult&, const AnalysisResult&, double,
                           const std::function<bool (const char*)>&);

struct AnalysisShutdownChecks
{
    using C = AnalysisComponent;
    static bool busy (C& c) { return c.analysisJobInFlight; }
    static juce::String summary (C& c) { return c.summaryEditor.getText(); }
    static juce::TextEditor& detailsBox (C& c) { return c.detailedDiagnosticsEditor; }
    static void toggleDetails (C& c) { c.diagnosticsToggleButton.onClick(); }
    static juce::ComboBox& smoothing (C& c) { return c.smoothingSelector; }
    static juce::ComboBox& output (C& c) { return c.outputSelector; }
    static juce::TextButton& keep (C& c) { return c.keepReferenceButton; }
    static std::shared_ptr<const AnalysisResult> raw (C& c) { return c.rawAnalysisResult; }
    static void checkpoint (C& c, std::function<void (const char*)> f) { c.jobShutdown->checkpoint = std::move (f); }
};

struct IrExportChecks
{
    using E = IrExportComponent;
    static void start (E& e, spatial::IrExportSnapshot s, spatial::IrExportStage stage, const juce::File& f) { e.start (std::move (s), stage, f); }
    static bool busy (E& e) { return e.busy; }
    static void block (E& e, juce::WaitableEvent& release) { e.workers.addJob ([&release] { release.wait (20000); }); }
    static void finish (E& e, bool ok, bool cancelled, const juce::String& error, const juce::File& f) { e.finishExport (ok, cancelled, error, f); }
    static juce::File startDirectory (E& e) { return e.startDirectory(); }
    static juce::File& parent (E& e) { return e.lastParent; }
    static void tick (E& e) { e.timerCallback(); }
    static int selected (E& e) { return e.stages.getSelectedId(); }
    static void selectMeasurement (E& e) { e.stages.setSelectedId (E::firstMeasurementId, juce::sendNotificationSync); }
};
}

using namespace xtc;
using Checks = AnalysisShutdownChecks;

namespace
{
juce::String ko (const char* text) { return juce::String::fromUTF8 (text); }

void pump (int milliseconds)
{
    const auto end = juce::Time::getMillisecondCounterHiRes() + milliseconds;
    do
    {
       #if JUCE_MAC
        CFRunLoopRunInMode (kCFRunLoopDefaultMode, 0.005, false);
       #elif JUCE_WINDOWS
        MSG message;
        while (PeekMessage (&message, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage (&message); DispatchMessage (&message); }
        juce::Thread::sleep (2);
       #endif
    }
    while (juce::Time::getMillisecondCounterHiRes() < end);
}
// The limit is a watchdog for a loaded machine, never an expectation.
bool waitFor (const std::function<bool()>& ready, int limitMs = 60000)
{
    const auto end = juce::Time::getMillisecondCounterHiRes() + limitMs;
    while (! ready())
    {
        if (juce::Time::getMillisecondCounterHiRes() > end) return false;
        pump (10);
    }
    return true;
}

// Makes a component "showing" and focusable without an operating system window.
class HeadlessPeer final : public juce::ComponentPeer
{
public:
    HeadlessPeer (juce::Component& c, int flags) : juce::ComponentPeer (c, flags), area (c.getBounds()) {}
    void* getNativeHandle() const override { return nullptr; }
    void setVisible (bool) override {}
    void setTitle (const juce::String&) override {}
    void setBounds (const juce::Rectangle<int>& b, bool) override { area = b; }
    juce::Rectangle<int> getBounds() const override { return area; }
    juce::Point<float> localToGlobal (juce::Point<float> p) override { return p; }
    juce::Point<float> globalToLocal (juce::Point<float> p) override { return p; }
    void setMinimised (bool) override {}
    bool isMinimised() const override { return false; }
    bool isShowing() const override { return true; }
    void setFullScreen (bool) override {}
    bool isFullScreen() const override { return false; }
    void setIcon (const juce::Image&) override {}
    bool contains (juce::Point<int> p, bool) const override { return area.withZeroOrigin().contains (p); }
    OptionalBorderSize getFrameSizeIfPresent() const override { return OptionalBorderSize (juce::BorderSize<int> (0)); }
    juce::BorderSize<int> getFrameSize() const override { return juce::BorderSize<int> (0); }
    bool setAlwaysOnTop (bool) override { return true; }
    void toFront (bool) override {}
    void toBehind (juce::ComponentPeer*) override {}
    bool isFocused() const override { return true; }
    void grabFocus() override {}
    void repaint (const juce::Rectangle<int>&) override {}
    void performAnyPendingRepaintsNow() override {}
    void setAlpha (float) override {}
    juce::StringArray getAvailableRenderingEngines() override { return juce::StringArray { "none" }; }
private:
    void textInputRequired (juce::Point<int>, juce::TextInputTarget&) override {}
    juce::Rectangle<int> area;
};
struct Host final : juce::Component
{
    Host (int width, int height)
    {
        juce::LookAndFeel::setDefaultLookAndFeel (&theme);
        setAccessible (false);
        getProperties().set ("sparc.canonicalNavigation", true);
        setBounds (0, 0, width, height);
        setVisible (true);
        addToDesktop (0);
    }
    ~Host() override { removeFromDesktop(); juce::LookAndFeel::setDefaultLookAndFeel (nullptr); }
    juce::ComponentPeer* createNewPeer (int flags, void*) override { return new HeadlessPeer (*this, flags); }
    void paint (juce::Graphics& g) override { g.fillAll (ui::bodyColour()); }
    ui::SparcLookAndFeel theme;
};

juce::Component* findId (juce::Component& c, const juce::String& id)
{
    if (c.getComponentID() == id) return &c;
    for (auto* child : c.getChildren()) if (auto* found = findId (*child, id)) return found;
    return nullptr;
}
juce::Button& button (juce::Component& c, const juce::String& id)
{
    auto* found = dynamic_cast<juce::Button*> (findId (c, id));
    check (found != nullptr, "No button " + id.toStdString());
    return *found;
}
void visit (juce::Component& c, const std::function<void (juce::Component&)>& f)
{ for (auto* child : c.getChildren()) if (child->isVisible()) { f (*child); visit (*child, f); } }

struct Fixture
{
    std::shared_ptr<BrirData> brir;
    std::shared_ptr<adaptive::Design> design;
    std::shared_ptr<DesignedFilterSet> filters;
};
Fixture makeFixture (float peak, float decay = 1500.0f, int samples = 4096)
{
    std::array<std::vector<float>, 4> h;
    for (auto& v : h) v.assign ((size_t) samples, 0.0f);
    std::mt19937 random (7);
    const auto noise = [&] { return (float) ((double) random() / 4294967296.0 * 2.0 - 1.0); };
    const int start[4] = { 200, 212, 212, 200 };
    const float gain[4] = { 1.f, .45f, .42f, .95f };
    for (size_t c = 0; c < 4; ++c)
    {
        h[c][(size_t) start[c]] = gain[c];
        for (int i = start[c] + 40; i < samples; ++i)
            h[c][(size_t) i] = gain[c] * .06f * noise() * std::exp (-(float) (i - start[c]) / decay);
    }
    for (auto& v : h) for (auto& x : v) x *= peak;
    Fixture f;
    f.brir = BrirData::createFromChannels ("fixture", 48000, h);
    f.design = adaptive::createDesign (*f.brir, adaptive::Settings {}, adaptive::StaticDesignSource::personalizedMeasuredBrir);
    f.filters = std::make_shared<DesignedFilterSet> (adaptive::renderStaticFilterSet (*f.design));
    check (f.design->isValid() && f.filters->isValid(), "Could not design the fixture filter");
    return f;
}
const Fixture& standard() { static const auto f = makeFixture (0.5f); return f; }
AnalysisResult analyse (const Fixture& f)
{
    return XtcAnalysis::analyse (*f.brir, *f.design, f.filters.get(), AnalysisStaticMode::publicStatic,
                                 AnalysisCanonicalMode::inPhase, AnalysisSmoothingMode::off);
}
const AnalysisPlotData& plotNamed (const AnalysisResult& r, const juce::String& title)
{
    for (const auto& p : r.plots) if (p.title == title) return p;
    throw Failure ("No plot " + title.toStdString());
}

struct Page
{
    explicit Page (int width = 1240, bool smoothingOff = true, const std::function<void (AnalysisViewState&)>& change = {})
        : host (width, 900)
    {
        juce::PropertiesFile::Options options;
        options.applicationName = "analysis-test"; options.filenameSuffix = "settings";
        options.folderName = folder.path.getFullPathName(); options.osxLibrarySubFolder = "Application Support";
        options.doNotSave = true;
        properties.setStorageParameters (options);
        store = std::make_unique<AppStateStore> (properties, folder.path);
        auto view = store->loadAnalysisViewState();
        view = AnalysisViewState {};
        if (smoothingOff) view.smoothingModeIndex = smoothingComboId (FractionalOctaveSmoothingMode::off);
        if (change) change (view);
        store->deferAnalysisViewState (view);
        page = std::make_unique<ui::ResponsiveScrollablePage<AnalysisComponent>> (1, *store, engine);
        host.addAndMakeVisible (*page);
        page->setBounds (host.getLocalBounds());
    }
    AnalysisComponent& a() { return page->getContent(); }
    void settle() { check (waitFor ([this] { return ! Checks::busy (a()); }), "Analysis did not finish"); pump (20); }
    void begin (const Fixture& f) { a().setAnalysisData (f.brir, f.design, f.filters); }
    void load (const Fixture& f) { begin (f); settle(); }
    void choose (FractionalOctaveSmoothingMode mode) { Checks::smoothing (a()).setSelectedId (smoothingComboId (mode), juce::sendNotificationSync); }
    std::vector<juce::Component*> cards()
    {
        std::vector<juce::Component*> result;
        for (auto* c : a().getChildren()) if (c->isVisible() && findId (*c, "analysis.navigation.0") != nullptr) result.push_back (c);
        return result;
    }
    ScopedFolder folder;
    AudioEngine engine;
    juce::ApplicationProperties properties;
    std::unique_ptr<AppStateStore> store;
    Host host;
    std::unique_ptr<ui::ResponsiveScrollablePage<AnalysisComponent>> page;
};

bool same (const juce::Image& a, const juce::Image& b)
{
    if (a.getBounds() != b.getBounds()) return false;
    for (int y = 0; y < a.getHeight(); ++y)
        for (int x = 0; x < a.getWidth(); ++x)
            if (a.getPixelAt (x, y) != b.getPixelAt (x, y)) return false;
    return true;
}
juce::Image plotPicture (juce::Component& card)
{ const auto b = card.getLocalBounds(); return card.createComponentSnapshot (b.withTrimmedTop (b.getHeight() / 2), true, 1.0f); }

double luminance (juce::Colour c)
{
    const auto linear = [] (juce::uint8 v) { const auto x = v / 255.0; return x <= 0.04045 ? x / 12.92 : std::pow ((x + 0.055) / 1.055, 2.4); };
    return 0.2126 * linear (c.getRed()) + 0.7152 * linear (c.getGreen()) + 0.0722 * linear (c.getBlue());
}
double contrast (juce::Colour a, juce::Colour b)
{
    const auto x = luminance (a), y = luminance (b);
    return (std::max (x, y) + 0.05) / (std::min (x, y) + 0.05);
}
juce::Colour onWhite (juce::Colour c) { return juce::Colours::white.overlaidWith (c); }
bool hasHangul (const juce::String& text)
{ for (auto p = text.getCharPointer(); ! p.isEmpty();) { const auto c = p.getAndAdvance(); if (c >= 0xac00 && c <= 0xd7a3) return true; } return false; }

// F1
void cancelObsoleteJob()
{
    Page page;
    page.load (standard());
    juce::WaitableEvent reached, release;
    std::atomic<int> polls { 0 }, starts { 0 };
    Checks::checkpoint (page.a(), [&] (const char* stage)
    {
        const juce::String name (stage);
        if (name == "display-start") ++starts;
        if (name != "display-series" || starts != 1) return;
        if (++polls == 3) { reached.signal(); release.wait (20000); }
    });
    page.choose (FractionalOctaveSmoothingMode::octave3);
    const auto arrived = reached.wait (20000);
    page.choose (FractionalOctaveSmoothingMode::off);
    release.signal();
    page.settle();
    Checks::checkpoint (page.a(), {});
    check (arrived, "The smoothing job did not start");
    check (starts == 2, "The new choice did not start one new job");
    check (polls <= 4, "The obsolete job polled " + std::to_string (polls.load() - 3) + " more times before the new choice could start");
    check (page.cards().size() >= 6, "The page lost its curves");
}
void hiddenPageStopsJob()
{
    Page page;
    page.load (standard());
    juce::WaitableEvent reached, release;
    std::atomic<int> polls { 0 }, starts { 0 };
    Checks::checkpoint (page.a(), [&] (const char* stage)
    {
        const juce::String name (stage);
        if (name == "analysis-start") ++starts;
        if (name == "analysis-primary-complete" && starts == 1) { reached.signal(); release.wait (20000); }
        if (name == "display-start") ++polls;
    });
    static const auto next = makeFixture (0.5f, 400.0f, 1024);
    page.begin (next);
    const auto arrived = reached.wait (20000);
    page.page->setVisible (false);
    page.begin (standard());
    release.signal();
    page.settle();
    check (arrived && polls == 0, "A hidden page finished a result nobody asked for");
    page.page->setVisible (true);
    page.a().refreshIfPending();
    pump (30);
    page.settle();
    Checks::checkpoint (page.a(), {});
    check (polls == 1 && Checks::raw (page.a())->isReady(), "The page did not refresh after it was shown again");
}
void compareSmoothers (const std::vector<double>& axis, const std::vector<double>& values, const char* what)
{
    double span = 1.0;
    for (const auto a : values) span = std::max (span, std::abs (a));
    for (const auto mode : { FractionalOctaveSmoothingMode::octave48, FractionalOctaveSmoothingMode::octave12, FractionalOctaveSmoothingMode::octave3 })
    {
        const auto divisor = smoothingOctaveDivisor (mode);
        const auto direct = applyFractionalOctaveSmoothingToTargetAxis (axis, values, axis, mode, 20.0);
        const auto fast = measurements::smoothDenseGaussianSpectrum (axis, values, 20.0, [divisor] (double) { return divisor; });
        check (direct.size() == fast.size(), "Smoother length");
        for (size_t i = 0; i < direct.size(); ++i)
            checkNear (fast[i], direct[i], 2.0e-9 * span, std::string (what) + " 1/" + std::to_string ((int) divisor) + " bin " + std::to_string (i));
    }
}
void smootherEquality()
{
    std::mt19937 random (3);
    const auto uniform = [&] { return (double) random() / 4294967296.0; };
    std::vector<double> fft (4097), noise, nulls, step, flat, huge;
    for (size_t i = 0; i < fft.size(); ++i)
    {
        fft[i] = 24000.0 * (double) i / 4096.0;
        noise.push_back (12.0 * uniform() - 6.0);
        nulls.push_back (i % 97 == 0 ? -180.0 : 3.0 * uniform());
        step.push_back (i < 1500 ? -400.0 : 60.0);
        flat.push_back (-3.25);
        huge.push_back (i % 2 == 0 ? 1.0e6 : -1.0e6);
    }
    compareSmoothers (fft, noise, "noise"); compareSmoothers (fft, nulls, "nulls");
    compareSmoothers (fft, step, "step"); compareSmoothers (fft, flat, "flat"); compareSmoothers (fft, huge, "alternating");
    std::vector<double> sparse, sparseValues;
    for (double f = 5.0; f < 48000.0; f *= 1.013) { sparse.push_back (f); sparseValues.push_back (40.0 * uniform() - 60.0); }
    compareSmoothers (sparse, sparseValues, "log axis");
    // A long BRIR and the extremes a dB curve can hold.
    std::vector<double> dense (16385), extreme;
    for (size_t i = 0; i < dense.size(); ++i) { dense[i] = 48000.0 * (double) i / 16384.0; extreme.push_back (i % 251 == 0 ? -400.0 : i % 503 == 0 ? 300.0 : 0.0); }
    compareSmoothers (dense, extreme, "dense extremes");
    compareSmoothers ({ 1000.0 }, { -7.0 }, "one point");
    compareSmoothers ({ 0.0, 0.0, 10.0, 10.0, 19.0, 21.0 }, { 1, 2, 3, 4, 5, 6 }, "below 20 Hz");
}
void displayCurves()
{
    const auto raw = analyse (standard());
    const auto shown = buildDisplayAnalysisResultFromRaw (raw, AnalysisSmoothingMode::octave12, {}, true);
    check (shown.plots.size() == raw.plots.size(), "Developer display lost a plot");
    for (size_t p = 0; p < raw.plots.size(); ++p)
    {
        const auto& title = raw.plots[p].title;
        const bool keepsRaw = title == "Filter Gain" || title == "Generator Regularization" || title == "Maximum Coloration";
        if (title == "Speaker Row Diagnostics") continue; // Branches are aligned to their envelope afterwards.
        for (size_t s = 0; s < raw.plots[p].series.size(); ++s)
        {
            const auto& before = raw.plots[p].series[s];
            const auto& after = shown.plots[p].series[s];
            const auto expected = keepsRaw ? before.rawValuesDb
                : applyFractionalOctaveSmoothingToTargetAxis (before.frequenciesHz, before.rawValuesDb, before.frequenciesHz, AnalysisSmoothingMode::octave12, 20.0);
            check (after.valuesDb.size() == expected.size(), "Curve length changed");
            for (size_t i = 0; i < expected.size(); ++i)
                if (before.frequenciesHz[i] >= 20.0 && before.frequenciesHz[i] <= 20000.0)
                    checkNear (after.valuesDb[i], expected[i], 1.0e-6, (title + " " + before.name).toStdString());
        }
    }
    // The default axis of both responses is the shared one, on smoothed data and with a leakage far below the original.
    auto original = plotNamed (shown, "Original response"), estimate = plotNamed (shown, "Estimate response");
    const auto range = estimate.suggestedRangeDb;
    XtcAnalysis::shareResponseRange (original, estimate);
    checkNear (range.getStart(), estimate.suggestedRangeDb.getStart(), 1.0e-9, "Estimate axis start hides its crosstalk");
    checkNear (range.getEnd(), estimate.suggestedRangeDb.getEnd(), 1.0e-9, "Estimate axis end");
    check (buildDisplayAnalysisResultFromRaw (raw, AnalysisSmoothingMode::octave12, [] { return true; }, true).plots.empty(), "A stopped build returned curves");
}
void developerPlots()
{
    Page page;
    page.load (standard());
    const auto normal = page.cards().size();
    page.a().setDeveloperModeEnabled (true); page.settle();
    check (page.cards().size() == normal + 2, "Developer mode must add its two plots");
    page.a().setDeveloperModeEnabled (false); page.settle();
    check (page.cards().size() == normal, "Normal mode must drop the developer plots");
}

// F2
void comparisonLevel()
{
    static const auto quiet = makeFixture (0.05f);
    Page page;
    page.load (standard());
    check (page.a().captureCurrentComparisonReference(), "Could not keep the comparison");
    page.settle();
    check (! Checks::summary (page.a()).contains ("20.0 dB"), "A comparison with itself reported a level difference");
    page.load (quiet);
    const auto text = Checks::summary (page.a());
    check (text.contains ("20.0 dB"), "The 20 dB quieter BRIR is not mentioned: " + text.toStdString());

    // The reference is 20 dB louder than the current one, so it lies 20 dB above it.
    const auto raw = analyse (standard());
    auto shown = buildDisplayAnalysisResultFromRaw (raw, AnalysisSmoothingMode::off, {}, false);
    check (mergeComparisonPlots (shown, raw, 20.0, {}), "Merge stopped");
    for (const char* title : { "Original response", "Estimate response", "Cross/Direct Ratio", "Filter Gain", "Ipsilateral Response Error" })
    {
        const auto& plot = plotNamed (shown, title);
        const auto offset = juce::String (title).endsWith (" response") ? 20.0 : 0.0;
        const auto count = plot.series.size() / 2;
        check (count > 0 && plot.series.size() == 2 * count, "Reference curves missing");
        for (size_t s = 0; s < count; ++s)
            checkNear (plot.series[count + s].valuesDb[300] - plot.series[s].valuesDb[300], offset, 1.0e-9, std::string (title) + " reference level");
        check (! plot.subtitle.contains ("no level alignment"), "The caption still denies the level handling");
    }
    // Both response cards keep one axis that holds the shifted reference.
    const auto range = plotNamed (shown, "Original response").suggestedRangeDb;
    check (range == plotNamed (shown, "Estimate response").suggestedRangeDb, "The comparison split the shared axis");
    const auto& responses = plotNamed (shown, "Original response").series;
    check (range.contains (responses[responses.size() / 2].valuesDb[300]), "The louder reference leaves the axis");

    // An unknown level is named and never guessed.
    auto unknown = buildDisplayAnalysisResultFromRaw (raw, AnalysisSmoothingMode::off, {}, false);
    check (mergeComparisonPlots (unknown, raw, std::numeric_limits<double>::quiet_NaN(), {}), "Merge stopped");
    const auto& same = plotNamed (unknown, "Original response");
    checkNear (same.series[same.series.size() / 2].valuesDb[300], same.series[0].valuesDb[300], 0.0, "Unknown level moved a curve");
    check (analysis_ui::displayText (same.subtitle).contains (ko ("녹음 레벨 차이는 보이지 않습니다")), "Unknown level is not explained");
}

// F3
std::shared_ptr<spatial::SpatialGraph> scene (AudioEngine& engine, bool xtcScene)
{
    using namespace spatial;
    const auto routing = engine.getRoutingState();
    SpatialGraphDesign d;
    d.sceneGraph = true; d.matrixInputs = 2; d.virtualChannels = 3;
    d.physicalOutputs = (int) routing.outputChannels.size(); d.outputBindings = routing.outputChannels;
    d.sceneSources = pcmScene (2, false); d.sceneBasis = makeLayout (LayoutKind::stereo);
    d.sceneBasis.channels.push_back ({ "LFE", "LFE", 0, 0, 1, true });
    auto& c = d.configuration;
    c.enabled = true; c.rawBrirPlayback = true; c.inputCount = 2; c.explicitOutputRouting = true;
    c.rendererMode = xtcScene ? RendererMode::xtcOnly : RendererMode::spatial;
    c.destination = RenderDestination::speakers; c.stereoListening = true; c.stereoXtc = xtcScene; c.speakerXtcEnabled = xtcScene;
    c.spatialToVirtual.clear(); c.virtualToHardware.clear();
    auto filters = std::make_shared<OutputMatrixFilters>();
    for (int i = 0; i < d.physicalOutputs; ++i)
    {
        c.spatialToVirtual.push_back ({ i, i, 1.f }); c.virtualToHardware.push_back ({ i, i, 1.f });
        filters->c.push_back ({ i, i, { 1.f } }); filters->d.push_back ({ i, i, { 1.f } });
        if (i < 2) d.outputs.push_back ({ i, i, { 1.f } });
    }
    d.outputFilters = filters;
    if (xtcScene) d.physicalXtc = engine.getRendererXtcCoefficients();
    juce::String error;
    auto graph = std::make_shared<SpatialGraph>();
    check (graph->prepare (std::move (d), 512, nullptr, error), "Prepare scene: " + error.toStdString());
    return graph;
}
// The engine drops output rows that no open device has, so scenes need a silent one.
struct SilentDevice final : juce::AudioIODevice
{
    SilentDevice() : AudioIODevice ("Analysis", "AnalysisDummy") { channels.setRange (0, 2, true); }
    juce::StringArray getOutputChannelNames() override { return { "Out 1", "Out 2" }; }
    juce::StringArray getInputChannelNames() override { return { "In 1", "In 2" }; }
    juce::Array<double> getAvailableSampleRates() override { return { 48000.0 }; }
    juce::Array<int> getAvailableBufferSizes() override { return { 512 }; }
    int getDefaultBufferSize() override { return 512; }
    juce::String open (const juce::BigInteger&, const juce::BigInteger&, double, int) override { opened = true; return {}; }
    void close() override { stop(); opened = false; }
    bool isOpen() override { return opened; }
    void start (juce::AudioIODeviceCallback* next) override { callback = next; if (callback != nullptr) callback->audioDeviceAboutToStart (this); }
    void stop() override { if (auto* old = std::exchange (callback, nullptr)) old->audioDeviceStopped(); }
    bool isPlaying() override { return callback != nullptr; }
    juce::String getLastError() override { return {}; }
    int getCurrentBufferSizeSamples() override { return 512; }
    double getCurrentSampleRate() override { return 48000.0; }
    int getCurrentBitDepth() override { return 32; }
    juce::BigInteger getActiveOutputChannels() const override { return channels; }
    juce::BigInteger getActiveInputChannels() const override { return channels; }
    int getOutputLatencyInSamples() override { return 0; }
    int getInputLatencyInSamples() override { return 0; }
    juce::BigInteger channels;
    bool opened = false;
    juce::AudioIODeviceCallback* callback = nullptr;
};
struct SilentType final : juce::AudioIODeviceType
{
    SilentType() : AudioIODeviceType ("AnalysisDummy") {}
    void scanForDevices() override {}
    juce::StringArray getDeviceNames (bool) const override { return { "Analysis" }; }
    int getDefaultDeviceIndex (bool) const override { return 0; }
    int getIndexOfDevice (juce::AudioIODevice*, bool) const override { return 0; }
    bool hasSeparateInputsAndOutputs() const override { return true; }
    juce::AudioIODevice* createDevice (const juce::String&, const juce::String&) override { return new SilentDevice(); }
};
void playSilence (AudioEngine& engine, int blocks)
{
    juce::AudioBuffer<float> in (2, 512), out (2, 512);
    in.clear();
    const juce::ScopedLock lock (engine.getDeviceManager().getAudioCallbackLock());
    for (int i = 0; i < blocks; ++i)
        engine.audioDeviceIOCallbackWithContext (in.getArrayOfReadPointers(), 2, out.getArrayOfWritePointers(), 2, 512, {});
}
// Callbacks are driven here, never by a driver.
struct ScopedOutputs
{
    explicit ScopedOutputs (AudioEngine& e) : engine (e) {}
    ~ScopedOutputs() { engine.getDeviceManager().removeAudioCallback (&engine); engine.getDeviceManager().closeAudioDevice(); }
    AudioEngine& engine;
};
void acceptScene (AudioEngine& engine, const std::shared_ptr<spatial::SpatialGraph>& graph)
{
    juce::String error;
    check (engine.installSpatialGraph (graph, engine.getRoutingRevision(), error), "Install scene: " + error.toStdString());
    check (waitFor ([&]
    {
        playSilence (engine, 16); engine.reclaimSpatialTransition();
        const auto accepted = engine.getAcceptedSpatialState();
        return accepted.graph == graph && accepted.spatialEnabled;
    }, 20000), "The scene was not accepted");
}
void installOutputs (AudioEngine& engine)
{
    auto& devices = engine.getDeviceManager();
    devices.addAudioDeviceType (std::make_unique<SilentType>());
    check (devices.getAvailableDeviceTypes().size() == 1, "Refusing a real audio device");
    check (devices.initialise (2, 2, nullptr, false).isEmpty(), "Silent device");
    engine.ensureRoutingStateMatchesCurrentDevice();
    devices.addAudioCallback (&engine);
    auto routing = engine.getRoutingState();
    check (routing.outputChannels.size() >= 2, "The silent device has no outputs");
    for (size_t i = 0; i < 2; ++i) { routing.outputChannels[i].role = OutputRole::speaker; routing.outputChannels[i].speakerPosition = i == 0 ? "FL" : "FR"; }
    juce::String error;
    check (engine.setRoutingState (routing, error), "Routing: " + error.toStdString());
}
juce::String xtcLine (Page& page)
{
    for (const auto& line : juce::StringArray::fromLines (Checks::detailsBox (page.a()).getText())) if (line.startsWith ("XTC")) return line;
    return {};
}
void sceneXtcState()
{
    Page page;
    const ScopedOutputs outputs (page.engine);
    installOutputs (page.engine);
    auto prepared = page.engine.prepareStaticFilterInstall (*standard().filters);
    check (prepared != nullptr && page.engine.installPreparedStaticFilters (prepared, true), "Install filters");
    acceptScene (page.engine, scene (page.engine, true));
    page.load (standard());
    Checks::toggleDetails (page.a());
    check (xtcLine (page).contains (ko ("사용 중")), "An audible XTC scene is reported as: " + xtcLine (page).toStdString());
    check (page.engine.isXtcBypassed(), "The old switch must stay on for this case");
    page.engine.setSpeakerOutputSuppressed (true);
    check (waitFor ([&] { return xtcLine (page).contains (ko ("음소거")); }), "Speaker suppression reported as playing");
    page.engine.setSpeakerOutputSuppressed (false);
    check (waitFor ([&] { return xtcLine (page).contains (ko ("사용 중")); }), "Speaker resume not shown");
    const auto other = makeFixture (0.5f, 400.0f, 1024);
    auto replacement = page.engine.prepareStaticFilterInstall (*other.filters);
    check (replacement && page.engine.installPreparedStaticFilters (replacement, true), "Protected replacement");
    page.a().setAnalysisData (nullptr, nullptr, nullptr);
    page.settle();
    check (Checks::summary (page.a()).contains (ko ("음소거")), "Missing scene filter reported as playing");
    page.load (other);
    check (xtcLine (page).contains (ko ("음소거")), "A mismatched scene reported as playing");
    // The line follows the scene without a new analysis.
    page.engine.disableSpatialGraph();
    check (waitFor ([&] { playSilence (page.engine, 4); page.engine.reclaimSpatialTransition(); return xtcLine (page).contains (ko ("사용 안 함")); }, 5000), "The line did not follow the disabled scene");
}
void analysisWhileSceneWarms()
{
    Page page;
    auto& engine = page.engine;
    const ScopedOutputs outputs (engine);
    installOutputs (engine);
    auto first = engine.prepareStaticFilterInstall (*standard().filters);
    check (first && engine.installPreparedStaticFilters (first, true), "Install A");
    const auto a = scene (engine, true);
    acceptScene (engine, a);
    page.load (standard());
    Checks::toggleDetails (page.a());

    const auto replace = [&] (const Fixture& source)
    {
        auto prepared = engine.prepareStaticFilterInstall (*source.filters);
        std::uint64_t id = 0;
        check (prepared && engine.installPreparedStaticFiltersWithActiveCrossfade (prepared, true, id)
                   == AudioEngine::ActiveStaticFilterInstallResult::installed && id == 0, "Stage scene FIR");
    };
    const auto second = makeFixture (0.4f, 350.f, 1024);
    replace (second);
    const auto b = scene (engine, true);
    juce::String error;
    check (engine.installSpatialGraph (b, engine.getRoutingRevision(), error), error.toStdString());
    replace (makeFixture (0.3f, 700.f, 2048));
    page.load (standard());
    check (engine.getAcceptedSpatialState().graph == a && xtcLine (page).contains (ko ("이전 필터 사용 중")),
           "Analysis lost A during B warmup");
    check (waitFor ([&] {
        playSilence (engine, 16);
        engine.reclaimSpatialTransition();
        return engine.getAcceptedSpatialState().graph == b;
    }), "B did not finish warming");
    page.load (second);
    check (xtcLine (page).contains (ko ("이전 필터 사용 중")), "Analysis reported B muted after C was staged");
}

void sceneWithoutXtc()
{
    Page page;
    const ScopedOutputs outputs (page.engine);
    installOutputs (page.engine);
    auto prepared = page.engine.prepareStaticFilterInstall (*standard().filters);
    check (prepared != nullptr && page.engine.installPreparedStaticFilters (prepared, false), "Install filters");
    acceptScene (page.engine, scene (page.engine, false));
    page.load (standard());
    Checks::toggleDetails (page.a());
    check (xtcLine (page).contains (ko ("사용 안 함")), "A plain stereo scene is reported as: " + xtcLine (page).toStdString());
}

// F4 and F19
void busyText()
{
    Page page;
    const auto none = ko ("분석할 XTC 결과가 없습니다.");
    checkText (Checks::summary (page.a()), none, "Empty page");
    page.begin (standard());
    check (Checks::busy (page.a()), "The first job must run");
    check (Checks::summary (page.a()).contains (ko ("분석 중")), "While the first job runs the page says: " + Checks::summary (page.a()).toStdString());
    page.settle();
    check (! Checks::summary (page.a()).contains (ko ("분석 중")) && Checks::summary (page.a()) != none, "The result text is missing");
    auto* notice = findId (page.a(), "analysis.busy");
    check (notice != nullptr && ! notice->isVisible(), "The busy notice must be hidden when idle");
    page.choose (FractionalOctaveSmoothingMode::octave12);
    check (Checks::busy (page.a()) && notice->isVisible(), "Old curves are shown without a notice");
    page.settle();
    check (! notice->isVisible(), "The busy notice stayed");
    page.a().setAnalysisData (nullptr, nullptr, nullptr); page.settle();
    checkText (Checks::summary (page.a()), none, "Cleared page");
}
void designWithoutFilter()
{
    Page page;
    page.a().setAnalysisData (standard().brir, standard().design, nullptr);
    page.settle();
    check (! Checks::summary (page.a()).contains (ko ("분석 중")), "The page waits forever without a filter");
    check (page.cards().empty(), "Curves without a filter");
}
void keepWhileBusy()
{
    Page page;
    page.load (standard());
    check (Checks::keep (page.a()).isEnabled(), "Keep must work when idle");
    page.choose (FractionalOctaveSmoothingMode::octave12);
    check (Checks::busy (page.a()) && ! Checks::keep (page.a()).isEnabled(), "Keep is offered while it cannot work");
    page.settle();
    check (Checks::keep (page.a()).isEnabled(), "Keep did not come back");
    Checks::keep (page.a()).onClick();
    page.settle();
    check (page.a().hasComparisonReference() && Checks::keep (page.a()).isEnabled(), "Nothing was kept");
}

// F5 and I6
void koreanPage()
{
    Page page;
    page.load (standard());
    const std::set<juce::String> symbols { "C_LL", "C_LR", "C_RL", "C_RR", "R_LL", "R_LR", "R_RL", "R_RR", "X -", "X +", "Y -", "Y +", "L", "R" };
    const auto inspect = [&]
    {
        Checks::toggleDetails (page.a());
        visit (page.a(), [&] (juce::Component& c)
        {
            if (auto* b = dynamic_cast<juce::Button*> (&c))
            {
                if (b->getWidth() > 0) check (symbols.count (b->getButtonText()) != 0 || hasHangul (b->getButtonText()), "English button: " + b->getButtonText().toStdString());
                check (b->getTooltip().isEmpty() || hasHangul (b->getTooltip()), "English tooltip: " + b->getTooltip().toStdString());
            }
        });
        for (const auto& line : juce::StringArray::fromLines (Checks::summary (page.a())))
            check (line.isEmpty() || hasHangul (line), "English summary: " + line.toStdString());
        const auto details = Checks::detailsBox (page.a()).getText();
        for (const auto& line : juce::StringArray::fromLines (details))
            check (line.isEmpty() || hasHangul (line), "English details: " + line.toStdString());
        check (! details.contains ("{"), "Raw generator data in the details");
        for (auto* card : page.cards())
        {
            check (hasHangul (card->getTitle()), "Card without a Korean title");
            check (hasHangul (card->getDescription()), "English caption: " + card->getDescription().toStdString());
            check (! card->getDescription().contains (" reference") && ! card->getDescription().contains ("Reference"), "Half translated caption");
        }
        Checks::toggleDetails (page.a());
    };
    inspect();
    const auto details = [&] { Checks::toggleDetails (page.a()); const auto t = Checks::detailsBox (page.a()).getText(); Checks::toggleDetails (page.a()); return t; }();
    for (const char* fact : { "필터 길이", "지연", "최대 게인" }) check (details.contains (ko (fact)), std::string ("Details miss ") + fact);
    Checks::keep (page.a()).onClick(); page.settle();
    inspect();
    page.a().setAnalysisData (nullptr, nullptr, standard().filters); page.settle();
    inspect();
}

// F7
void frequencyTicks()
{
    analysis_ui::PlotNavigation navigation;
    navigation.setDefaults ({ 20.0, 20000.0 }, { -60.0, 12.0 });
    const auto has = [] (const std::vector<double>& ticks, double value)
    { return std::any_of (ticks.begin(), ticks.end(), [value] (double t) { return std::abs (t - value) < 1.0e-6; }); };
    const auto ticks = navigation.frequencyTicks();
    check (has (ticks, 20.0), "No 20 Hz label at the default range");
    check (has (ticks, 20000.0), "No 20 kHz label at the default range");
    check (! has (ui::responseFrequencyTicks ({ 20.001, 19999.0 }), 20.0), "A label outside the range");
    check (! has (ui::responseFrequencyTicks ({ 20.001, 19999.0 }), 20000.0), "A label above the range");
}

// F8 and I9
void colours()
{
    const auto raw = analyse (standard());
    auto shown = buildDisplayAnalysisResultFromRaw (raw, AnalysisSmoothingMode::off, {}, true);
    mergeComparisonPlots (shown, raw, 0.0, {});
    for (const auto& plot : shown.plots)
        for (const auto& series : plot.series)
            check (contrast (onWhite (series.colour), juce::Colours::white) >= 3.0,
                   (plot.title + " / " + series.name).toStdString() + " has contrast " + std::to_string (contrast (onWhite (series.colour), juce::Colours::white)));
    namespace d = analysis_display;
    check (contrast (d::leftPrimaryColour(), d::leftSecondaryColour()) > 1.5 && contrast (d::rightPrimaryColour(), d::rightSecondaryColour()) > 1.5, "Direct and crosstalk look alike");
    juce::TextEditor editor; ui::styleTextEditor (editor);
    const auto fill = onWhite (editor.findColour (juce::TextEditor::highlightColourId));
    check (contrast (fill, juce::Colours::white) >= 1.8, "Selected text is hard to see");
    check (contrast (fill, editor.findColour (juce::TextEditor::highlightedTextColourId)) >= 4.5, "Selected text is hard to read");
}

// F9
void focusRing()
{
    Host host (420, 60);
    juce::TextButton primary ("Primary"), secondary ("Secondary"), other ("Other");
    ui::stylePrimaryButton (primary); ui::styleSecondaryButton (secondary); ui::styleSecondaryButton (other);
    int x = 10;
    for (auto* b : { &primary, &secondary, &other }) { host.addAndMakeVisible (*b); b->setBounds (x, 10, 120, 40); x += 130; }
    for (auto* b : { &primary, &secondary })
    {
        other.grabKeyboardFocus();
        const auto before = b->createComponentSnapshot (b->getLocalBounds());
        b->grabKeyboardFocus();
        check (b->hasKeyboardFocus (true), "No focus");
        const auto after = b->createComponentSnapshot (b->getLocalBounds());
        double best = 1.0;
        for (int y = 0; y < 8; ++y) best = std::max (best, contrast (before.getPixelAt (60, y), after.getPixelAt (60, y)));
        check (best >= 3.0, b->getButtonText().toStdString() + " focus ring contrast " + std::to_string (best));
    }
}

// F10
void resetAfterFit()
{
    Page page;
    page.load (standard());
    int changed = 0;
    for (auto* card : page.cards())
    {
        juce::TextButton* fit = nullptr;
        for (auto* c : card->getChildren()) if (auto* b = dynamic_cast<juce::TextButton*> (c)) if (b->isVisible()) fit = b;
        if (fit == nullptr) continue;
        const auto first = plotPicture (*card);
        fit->onClick();
        const auto fitted = plotPicture (*card);
        if (! same (first, fitted)) ++changed;
        button (*card, "analysis.navigation.0").onClick();
        check (same (first, plotPicture (*card)), "Reset keeps the fitted axis");
    }
    check (changed >= 2, "Fit has no effect any more");
}

// F11, F12, F13
SetupSnapshot readySnapshot()
{ SetupSnapshot s; s.deviceReady = s.inputReady = s.connectionsReady = s.rendererReady = s.outputReviewed = true; return s; }
juce::String heading (SetupAssistant& s)
{ for (auto* c : s.getChildren()) if (auto* l = dynamic_cast<juce::Label*> (c)) return l->getText(); return {}; }
void previousStep()
{
    ScopedFolder folder;
    auto snapshot = readySnapshot();
    snapshot.deviceReady = snapshot.connectionsReady = snapshot.rendererReady = false;
    SetupAssistant setup (folder.path.getChildFile ("guide.json"), false);
    setup.read = [&] { return snapshot; };
    setup.setSize (1180, 900); setup.refresh();
    std::vector<juce::String> shown { heading (setup) };
    const auto press = [&] (const char* id) { button (setup, id).onClick(); shown.push_back (heading (setup)); };
    press ("setup.start"); snapshot.deviceReady = true;
    press ("setup.next"); snapshot.connectionsReady = true;
    press ("setup.next"); snapshot.rendererReady = true;
    press ("setup.optionalCorrection");
    press ("setup.next");
    check (std::set<juce::String> (shown.begin(), shown.end()).size() == 6, "The walk must show all six steps");
    for (size_t i = shown.size() - 1; i > 0; --i)
    {
        button (setup, "setup.previous").onClick();
        checkText (heading (setup), shown[i - 1], "Previous step from " + shown[i].toStdString());
    }
    check (! button (setup, "setup.previous").isVisible(), "Previous on the first step");
    // A guide resumed in the middle has no history: it moves by one step.
    for (const auto& [from, to] : std::map<int, int> { { 1, 0 }, { 2, 1 }, { 3, 2 }, { 4, 3 } })
    {
        SetupProgress p; p.step = 5; p.current = from; p.started = p.pathChosen = true; p.path = 2;
        const auto file = folder.path.getChildFile ("resume.json");
        file.replaceWithText (juce::JSON::toString (p.serialise()));
        SetupAssistant resumed (file, false);
        resumed.read = [] { return readySnapshot(); };
        resumed.setSize (1180, 900); resumed.refresh();
        button (resumed, "setup.previous").onClick();
        checkText (heading (resumed), shown[(size_t) to], "Resumed at step " + std::to_string (from));
    }
}
juce::String setupText (juce::Component& c)
{
    juce::String text;
    visit (c, [&] (juce::Component& child)
    {
        if (auto* l = dynamic_cast<juce::Label*> (&child)) text << l->getText() << "\n";
        if (auto* e = dynamic_cast<juce::TextEditor*> (&child)) text << e->getText() << "\n";
        if (auto* b = dynamic_cast<juce::Button*> (&child)) text << b->getButtonText() << "\n" << b->getTooltip() << "\n";
    });
    return text;
}
void setupTexts()
{
    ScopedFolder folder;
    for (int step = 0; step <= 5; ++step)
    {
        SetupProgress p; p.step = 5; p.current = step; p.started = p.pathChosen = true;
        const auto file = folder.path.getChildFile ("guide.json");
        file.replaceWithText (juce::JSON::toString (p.serialise()));
        SetupAssistant setup (file, false);
        setup.read = [] { return readySnapshot(); };
        setup.setSize (1180, 900); setup.refresh();
        button (setup, "setup.details").onClick();
        const auto text = setupText (setup);
       #if JUCE_MAC
        for (const char* name : { "Windows", "Virtual AVR", "WASAPI", "ASIO" })
            check (! text.contains (name), "Step " + std::to_string (step) + " names " + name + " on macOS");
        if (step == 1) check (text.contains ("Core Audio Tap") && text.contains (ko ("허용")), "Step 1 misses the macOS way");
       #else
        if (step == 1) check (text.contains ("SPARC Virtual AVR"), "Step 1 misses the Windows way");
       #endif
    }
}

// The guide opens at start for a new user until it is finished or hidden.
// One run of the app as ProcessorWindow does it: the settings are read first, the window state is written last.
struct GuideRun
{
    explicit GuideRun (const juce::File& folder)
    {
        juce::PropertiesFile::Options options;
        options.applicationName = "guide";
        options.filenameSuffix = "settings";
        options.folderName = folder.getFullPathName();
        options.osxLibrarySubFolder = "Application Support";
        properties.setStorageParameters (options);
        store = std::make_unique<AppStateStore> (properties, folder);
        const bool established = setupHasEarlierSettings (*store);
        guide = std::make_unique<SetupAssistant> (folder.getChildFile ("guide.json"), established);
        guide->read = [this] { return state; };
        guide->setSize (1180, 900);
        guide->refresh();
    }
    ~GuideRun()
    {
        guide.reset();
        store->saveWindowState ("fs 10 10 900 700");
        properties.saveIfNeeded();
    }
    bool opens() const { return guide->shouldOfferOnStartup(); }
    juce::Button& press (const char* id) { auto& b = button (*guide, id); b.onClick(); return b; }
    juce::Button& toggle() { return button (*guide, "setup.pause"); }

    SetupSnapshot state;
    juce::ApplicationProperties properties;
    std::unique_ptr<AppStateStore> store;
    std::unique_ptr<SetupAssistant> guide;
};

void setupStart()
{
    const auto hide = ko ("시작 시 안내 숨기기"), show = ko ("시작 시 안내 다시 표시");
    {
        ScopedFolder folder;
        {
            GuideRun first (folder.path);
            check (first.opens(), "A new user does not see the guide");
            check (first.toggle().isVisible() && first.toggle().isEnabled() && ! first.toggle().getBounds().isEmpty(), "The guide cannot be hidden");
            checkText (first.toggle().getButtonText(), hide, "Hide");
        }
        // Not started, then started: it keeps opening.
        { GuideRun second (folder.path); check (second.opens() && second.toggle().isVisible(), "Second start, guide not started"); second.press ("setup.start"); }
        { GuideRun third (folder.path); check (third.opens() && third.toggle().isVisible(), "Third start, guide started"); third.press ("setup.pause"); checkText (third.toggle().getButtonText(), show, "Show again"); }
        for (int start = 4; start < 6; ++start)
        {
            GuideRun hidden (folder.path);
            check (! hidden.opens(), "A hidden guide opens at start " + std::to_string (start));
            checkText (hidden.toggle().getButtonText(), show, "Hidden state after a restart");
            check (hidden.toggle().isVisible(), "A hidden guide cannot be shown again");
            if (start == 5) { hidden.press ("setup.pause"); checkText (hidden.toggle().getButtonText(), hide, "Shown state"); }
        }
        {
            GuideRun back (folder.path);
            check (back.opens(), "The guide does not come back");
            back.state.inputReady = back.state.deviceReady = back.state.connectionsReady = back.state.rendererReady = back.state.outputReviewed = true;
            back.press ("setup.start");
            back.press ("setup.next");
            check (back.guide->isCompleted() && ! back.toggle().isVisible(), "Finished guide");
        }
        // Reading it again after it was finished does not bring it back at start.
        for (int start = 0; start < 3; ++start)
        {
            GuideRun finished (folder.path);
            check (! finished.opens() && ! finished.toggle().isVisible(), "A finished guide opens at start");
            if (start == 1) { finished.press ("setup.start"); check (! finished.toggle().isVisible(), "A switch without effect"); }
        }
    }
    // Whoever had settings when the guide first ran is left alone, also with progress of an earlier version.
    for (const char* earlier : { "", R"({"version":1,"step":2,"path":0,"current":2,"pathChosen":true,"started":true,"completed":false,"dismissed":false})",
                                 R"({"version":1,"step":0,"path":0,"started":false,"completed":false,"dismissed":false})" })
        for (int kind = 0; kind < 3; ++kind)
        {
            ScopedFolder folder;
            const std::string what = "Earlier settings " + std::to_string (kind) + (*earlier != 0 ? " with progress" : "");
            {
                GuideRun before (folder.path);
                if (kind == 0) before.store->saveAudioDeviceStateXml ("<DEVICESETUP deviceType=\"Test\"/>");
                if (kind == 1)
                {
                    const auto project = folder.path.getChildFile ("old.sparcproject");
                    check (project.replaceWithText ("x"), "Project");
                    before.store->rememberProjectFile (project);
                }
            }
            const auto file = folder.path.getChildFile ("guide.json");
            if (*earlier != 0) check (file.replaceWithText (earlier), "Earlier progress"); else file.deleteFile();
            for (int start = 0; start < 3; ++start)
            {
                GuideRun known (folder.path);
                check (! known.opens() && ! known.toggle().isVisible(), what + ": start " + std::to_string (start));
                if (start == 1) known.press ("setup.start");
            }
        }
}

// F5: the table itself, including the texts only an old FDRP result has.
void displayTexts()
{
    using analysis_ui::displayText;
    checkText (displayText ("H_LL"), "H_LL", "Unknown text stays");
    checkText (displayText ("Original responses"), "Original responses", "A longer word is not a match");
    checkText (displayText ("Filter Gain and more"), ko ("필터 게인 and more"), "Only the known part is translated");
    checkText (displayText ({}), {}, "Empty text");
    checkText (displayText ("Ref: Shape error L"), ko ("비교 형태 오차 L"), "Reference legend");
    const auto gamma = displayText ("Gamma -3.25 dB; limiting sample 1234.50 Hz (20 Hz-20 kHz). Raw selection-grid inverse; narrow minima are not smoothed."
                                    " FIR includes the common 20 kHz low-pass. Physical C; common a=0.125000. Gamma is filter gain, not a flat ear-response guarantee.");
    check (gamma.contains ("-3.25 dB") && gamma.contains ("1234.50 Hz") && gamma.contains ("a=0.125000") && ! gamma.contains ("limiting") && ! gamma.contains ("guarantee"),
           "FDRP caption: " + gamma.toStdString());
    analysis_ui::MaximumColorationSummary summary;
    check (hasHangul (analysis_ui::formatMaximumColorationSummary (summary)), "Empty FDRP summary");
    summary.hasPlot = summary.hasGamma = summary.hasFirMaximum = summary.hasSolverMaximum = true;
    summary.gammaDb = 3.0; summary.firMaximumDb = 4.0;
    check (analysis_ui::formatMaximumColorationSummary (summary).contains (ko ("넘음")), "The exceeded ceiling is not named");
}

// F14, F15, F16, I4, I5
struct ExportPage
{
    ExportPage() : host (900, 700), page (1, engine)
    { host.addAndMakeVisible (page); page.setBounds (host.getLocalBounds()); page.getContent().activatePage(); }
    IrExportComponent& e() { return page.getContent(); }
    void settle() { check (waitFor ([this] { return ! IrExportChecks::busy (e()); }), "Export did not finish"); pump (20); }
    juce::String status() { return dynamic_cast<juce::Label*> (findId (e(), "export.status"))->getText(); }
    bool openOffered() { auto& b = button (e(), "export.openFolder"); return b.isVisible() && b.isEnabled(); }
    AudioEngine engine;
    Host host;
    ui::ResponsiveScrollablePage<IrExportComponent> page;
};
spatial::IrExportSnapshot roomSnapshot()
{
    spatial::IrExportSnapshot s; s.roomMeasurementsAvailable = true;
    measurements::RoomCorrectionWorkspace::Snapshot room;
    s.room = std::move (room);
    return s;
}
std::shared_ptr<spatial::SpatialGraph> headphoneGraph (int correctionMode, spatial::SpatialGraphDesign* designOut = nullptr)
{
    using namespace spatial;
    SpatialGraphDesign d;
    d.matrixInputs = 2; d.virtualChannels = 2; d.physicalOutputs = 2;
    auto& c = d.configuration;
    c.enabled = c.rawBrirPlayback = true; c.destination = RenderDestination::headphones; c.correctionMode = correctionMode;
    c.virtualLayout = LayoutKind::stereo;
    for (int i = 0; i < 2; ++i)
    {
        d.binaural.push_back ({ i, i, { 0.f, .5f } });
        d.outputs.push_back ({ i, i, { 1.f } });
    }
    if (designOut != nullptr) *designOut = d;
    return {};
}
void exportCancel()
{
    ExportPage page;
    ScopedFolder folder;
    juce::WaitableEvent release;
    IrExportChecks::block (page.e(), release);
    IrExportChecks::start (page.e(), roomSnapshot(), spatial::IrExportStage::roomMeasurements, folder.path.getChildFile ("cancelled"));
    button (page.e(), "export.cancel").onClick();
    release.signal();
    page.settle();
    check (! folder.path.getChildFile ("cancelled").exists(), "Nothing may be written before the cancel");
    checkText (page.status(), ko ("내보내기를 취소했습니다."), "Cancel before writing");
    check (! page.openOffered(), "A folder that does not exist is offered");
    check (! page.e().diagnosticText().contains ("cancelled"), "The page names a folder that does not exist");
}
void exportFailure()
{
    ExportPage page;
    ScopedFolder folder;
    const auto blocker = folder.path.getChildFile ("file");
    check (blocker.replaceWithText ("x"), "Blocking file");
    IrExportChecks::start (page.e(), roomSnapshot(), spatial::IrExportStage::roomMeasurements, blocker.getChildFile ("inside"));
    page.settle();
    check (page.status().contains (ko ("폴더를 만들 수 없습니다")), "Failure text: " + page.status().toStdString());
    check (! page.openOffered(), "A folder that does not exist is offered after a failure");
}
void exportMeasurement()
{
    ExportPage page;
    int wrote = 0;
    std::vector<IrExportComponent::MeasurementExport> entries;
    entries.push_back ({ ko ("측정"), ko ("설명"), [] { return true; }, [&] { ++wrote; }, {} });
    page.e().setMeasurementExports (std::move (entries));
    IrExportChecks::selectMeasurement (page.e());
    button (page.e(), "export.start").onClick();
    check (wrote == 1, "The writer did not run");
    auto* status = findId (page.e(), "export.status");
    check (status->isVisible() && page.status().isNotEmpty(), "The page says nothing about the export of a measurement");

    // A writer that reports: success, failure and a closed dialog are all visible here.
    ScopedFolder folder;
    IrExportComponent::MeasurementExport::Report report;
    IrExportComponent::MeasurementExport reporting { ko ("측정"), ko ("설명"), [] { return true; }, {}, {} };
    reporting.writeAndReport = [&] (IrExportComponent::MeasurementExport::Report r) { report = std::move (r); };
    page.e().setMeasurementExports ({ reporting });
    IrExportChecks::selectMeasurement (page.e());
    button (page.e(), "export.start").onClick();
    check (report != nullptr, "The reporting writer did not run");
    report (true, {}, folder.path);
    check (page.status().contains (ko ("저장했습니다")) && page.openOffered(), "Success is not shown");
    report (false, ko ("디스크가 가득 찼습니다."), folder.path.getChildFile ("missing"));
    checkText (page.status(), ko ("디스크가 가득 찼습니다."), "Failure text");
    check (page.openOffered() && page.e().diagnosticText().contains (folder.path.getFullPathName()), "The last real folder was lost");
    report (false, {}, {});
    check (page.status().isEmpty(), "A closed dialog must not look like a result");
}
void exportOutcomes()
{
    ExportPage page;
    ScopedFolder folder;
    const auto good = folder.path.getChildFile ("good"), partial = folder.path.getChildFile ("partial");
    check (good.createDirectory().wasOk() && partial.createDirectory().wasOk(), "Folders");
    IrExportChecks::finish (page.e(), true, false, {}, good);
    check (page.openOffered() && page.status().contains (ko ("완료")), "Success");
    IrExportChecks::finish (page.e(), false, false, "Cannot create export folder.", folder.path.getChildFile ("none"));
    check (page.openOffered() && page.e().diagnosticText().contains (good.getFullPathName()), "A failure must keep the last real folder");
    IrExportChecks::finish (page.e(), false, true, "Installed headphone export cancelled.", partial);
    check (page.status().contains (ko ("취소")) && page.status().contains ("INCOMPLETE") && ! page.status().contains ("cancelled"), "Cancel while writing: " + page.status().toStdString());
    // The cancel came too late: the export is complete.
    IrExportChecks::finish (page.e(), true, true, {}, good);
    check (page.status().contains (ko ("완료")), "A finished export must not be called cancelled");
    good.deleteRecursively();
    button (page.e(), "export.openFolder").onClick();
    check (page.status().contains (ko ("그 자리에 없습니다")) && ! page.openOffered(), "A deleted folder needs an answer");
}
void exportStartFolder()
{
    ExportPage page;
    ScopedFolder folder;
    check (IrExportChecks::startDirectory (page.e()) == juce::File::getSpecialLocation (juce::File::userDocumentsDirectory), "The first export must start in Documents");
    IrExportChecks::parent (page.e()) = folder.path;
    check (IrExportChecks::startDirectory (page.e()) == folder.path, "The last folder was forgotten");
    IrExportChecks::parent (page.e()) = folder.path.getChildFile ("gone");
    check (IrExportChecks::startDirectory (page.e()) != IrExportChecks::parent (page.e()), "A deleted folder is offered");
}
void exportListRefresh()
{
    ExportPage page;
    bool ready = false;
    page.e().setMeasurementExports ({ { ko ("하나"), ko ("설명"), [&] { return ready; }, [] {}, {} }, { ko ("둘"), ko ("설명"), [] { return false; }, [] {}, {} } });
    IrExportChecks::selectMeasurement (page.e());
    auto& start = button (page.e(), "export.start");
    check (! start.isEnabled(), "Nothing to export yet");
    IrExportChecks::tick (page.e());
    check (! start.isEnabled(), "Unchanged");
    ready = true;
    IrExportChecks::tick (page.e());
    check (start.isEnabled(), "The list did not notice the finished measurement");
    check (IrExportChecks::selected (page.e()) == 100, "The selection moved");
}

// F17
void detailsScroll()
{
    Page page;
    page.load (standard());
    Checks::toggleDetails (page.a());
    auto& box = Checks::detailsBox (page.a());
    box.setText (juce::String::repeatedString (ko ("긴 줄\n"), 60), false);
    pump (20);
    const auto viewport = [&] { for (auto* c : box.getChildren()) if (auto* v = dynamic_cast<juce::Viewport*> (c)) return v; return (juce::Viewport*) nullptr; }();
    check (viewport != nullptr && viewport->getVerticalScrollBar().isVisible(), "The details cannot be scrolled");
    // The normal text fits without a bar and starts at its first line.
    Checks::toggleDetails (page.a()); Checks::toggleDetails (page.a()); pump (20);
    check (! viewport->getVerticalScrollBar().isVisible() && viewport->getViewPositionY() == 0, "The normal details do not start at the top");
}

// F18 and I10
void timeCards()
{
    Page page (592);
    page.load (standard());
    const auto toggles = [&] (juce::Component& card) { int n = 0; for (auto* c : card.getChildren()) if (auto* t = dynamic_cast<juce::ToggleButton*> (c)) n += t->isVisible(); return n; };
    const auto timeCard = [&] { auto cards = page.cards(); std::vector<juce::Component*> found; for (auto* c : cards) if (setupText (*c).contains ("<- In") || setupText (*c).contains (ko ("← 입력"))) found.push_back (c); return found; };
    auto cards = timeCard();
    check (cards.size() == 2, "Two time cards expected");
    for (auto* c : cards) check (toggles (*c) == 4, "Both outputs need four toggles");
    const auto plain = cards[0]->getHeight();
    Checks::output (page.a()).setSelectedId (2, juce::sendNotificationSync); pump (20);
    for (auto* c : cards) check (toggles (*c) == 2, "Output L still offers " + std::to_string (toggles (*c)) + " toggles");
    Checks::output (page.a()).setSelectedId (1, juce::sendNotificationSync); pump (20);
    for (auto* c : cards) check (toggles (*c) == 4, "The toggles did not come back");
    check (page.a().captureCurrentComparisonReference(), "Keep"); page.settle();
    for (auto* c : cards)
    {
        int bottom = 0;
        for (auto* child : c->getChildren()) if (dynamic_cast<juce::ToggleButton*> (child) != nullptr && child->isVisible()) bottom = std::max (bottom, child->getBottom());
        check (toggles (*c) == 8 && c->getHeight() - bottom >= 150, "Only " + std::to_string (c->getHeight() - bottom) + " px remain below the legend");
    }
    page.a().clearComparisonReference(); page.settle();
    check (cards[0]->getHeight() == plain, "The card stayed larger without a comparison");
}

// F20
void accessibleNames()
{
    const auto inspect = [] (juce::Component& page, const char* name)
    {
        std::map<juce::String, int> buttons;
        visit (page, [&] (juce::Component& c)
        {
            if (dynamic_cast<juce::ComboBox*> (&c) != nullptr || dynamic_cast<juce::Slider*> (&c) != nullptr || dynamic_cast<juce::TextEditor*> (&c) != nullptr)
                check (c.getTitle().isNotEmpty(), std::string (name) + ": a control has no name " + c.getComponentID().toStdString());
            if (auto* b = dynamic_cast<juce::Button*> (&c)) if (b->getWidth() > 0) ++buttons[b->getTitle().isNotEmpty() ? b->getTitle() : b->getButtonText()];
        });
        for (const auto& [title, count] : buttons) check (count == 1, std::string (name) + ": " + std::to_string (count) + " buttons are called " + title.toStdString());
    };
    Page page;
    page.load (standard());
    Checks::toggleDetails (page.a());
    inspect (page.a(), "analysis");
    ExportPage exportPage;
    inspect (exportPage.e(), "export");
    ScopedFolder folder;
    SetupAssistant setup (folder.path.getChildFile ("guide.json"), false);
    setup.read = [] { return readySnapshot(); };
    setup.setSize (1180, 900); setup.refresh();
    button (setup, "setup.details").onClick();
    inspect (setup, "setup");
}

// F21 and I1
void wheel()
{
    juce::Component c; c.setSize (600, 320);
    const juce::Rectangle<int> plot (60, 20, 500, 240);
    struct Result { bool handled; juce::Range<double> x, y; };
    const auto turn = [&] (juce::Point<float> at, int mods, float dx, float dy)
    {
        analysis_ui::PlotNavigation navigation;
        navigation.setDefaults ({ 20, 20000 }, { -60, 12 });
        const auto now = juce::Time::getCurrentTime();
        const juce::MouseEvent e (juce::Desktop::getInstance().getMainMouseSource(), at, juce::ModifierKeys (mods), 0, 0, 0, 0, 0, &c, &c, now, at, now, 1, false);
        juce::MouseWheelDetails d; d.deltaX = dx; d.deltaY = dy; d.isReversed = d.isSmooth = d.isInertial = false;
        const auto handled = navigation.wheel (e, d, plot);
        return Result { handled, navigation.xRange(), navigation.yRange() };
    };
    using M = juce::ModifierKeys;
    const juce::Point<float> inside (300, 120), left (30, 120), below (300, 270), outside (590, 310);
    const auto mac = turn (inside, M::shiftModifier, .117f, 0.f), windows = turn (inside, M::shiftModifier, 0.f, .117f);
    check (mac.handled && mac.y.getLength() < 71.9, "Shift and a mouse wheel do nothing on macOS");
    check (mac.y == windows.y && mac.x == windows.x, "Shift and the wheel differ between the systems");
    const auto plain = turn (inside, 0, 0.f, .117f);
    check (! plain.handled && plain.x.getLength() > 19979.0, "The wheel over a plot must scroll the page");
    const auto command = turn (inside, M::commandModifier, 0.f, .117f);
    check (command.handled && command.x.getLength() < 19000.0 && command.y.getLength() > 71.9, "Command and the wheel must zoom the frequency axis");
    check (turn (left, 0, 0.f, .117f).y.getLength() < 71.9, "The value axis lost its zoom");
    check (turn (below, 0, 0.f, .117f).x.getLength() < 19000.0, "The frequency axis lost its zoom");
    check (! turn (inside, 0, .117f, 0.f).handled && ! turn (outside, M::commandModifier, 0.f, .117f).handled, "An unrelated wheel event was taken");
}

// F22
void firstWindow()
{
    juce::DocumentWindow window ("test", juce::Colours::white, juce::DocumentWindow::allButtons, false);
    ui::restoreOrMaximiseWindow (window, {}, false, 1440, 920);
   #if JUCE_MAC
    const auto* display = juce::Desktop::getInstance().getDisplays().getPrimaryDisplay();
    check (! window.isFullScreen(), "The first start opens a full-screen space");
    if (display != nullptr)
    {
        check (display->userArea.contains (window.getBounds()), "The first window leaves the user area");
        check (window.getWidth() == display->userArea.getWidth() && window.getHeight() >= display->userArea.getHeight() - 40, "The first window does not fill the user area");
    }
   #else
    check (window.isFullScreen(), "The first window must be maximised");
   #endif
    juce::DocumentWindow review ("test", juce::Colours::white, juce::DocumentWindow::allButtons, false);
    ui::restoreOrMaximiseWindow (review, {}, true, 700, 500);
    check (! review.isFullScreen() && review.getWidth() == 700 && review.getHeight() == 500, "Review size changed");
}

// F23
void sourceMimoManifest()
{
    ScopedFolder folder;
    for (int mode = 0; mode <= 4; ++mode)
    {
        spatial::SpatialGraphDesign d;
        headphoneGraph (mode, &d);
        const auto target = folder.path.getChildFile ("mode" + juce::String (mode));
        juce::String error;
        check (spatial::exportInstalledHeadphoneFilters (d, { 0, 1 }, false, target, error), "Export: " + error.toStdString());
        const auto json = juce::JSON::parse (target.getChildFile ("installed.json"));
        check ((bool) json["sourceMimoIncluded"] == (mode == 3 || mode == 4), "Mode " + std::to_string (mode) + " is described wrongly");
    }
}

// I3
void tapZoom()
{
    Page page;
    auto filters = std::make_shared<DesignedFilterSet> (*standard().filters);
    const auto length = filters->impulseResponses[0].size();
    for (auto& ir : filters->impulseResponses) std::fill (ir.begin(), ir.end(), 0.0f);
    const auto middle = length / 2;
    // Neighbouring taps of opposite sign share one bucket of the full view.
    for (size_t i = 0; i < 6; ++i) filters->impulseResponses[0][middle - 3 + i] = i % 2 == 0 ? 1.0f : -1.0f;
    for (size_t p = 1; p < 4; ++p) filters->impulseResponses[p][0] = 1.0e-3f;
    page.a().setAnalysisData (nullptr, nullptr, filters); page.settle();
    juce::Component* card = nullptr;
    for (auto* c : page.cards()) if (setupText (*c).contains ("<- In") || setupText (*c).contains (ko ("← 입력"))) { card = c; break; }
    check (card != nullptr, "No impulse card");
    // Zoom in on the centre until about 30 taps are visible.
    for (int i = 0; i < 12; ++i) button (*card, "analysis.navigation.3").onClick();
    int legendBottom = 0;
    for (auto* c : card->getChildren()) if (dynamic_cast<juce::ToggleButton*> (c) != nullptr && c->isVisible()) legendBottom = std::max (legendBottom, c->getBottom());
    const auto picture = card->createComponentSnapshot (card->getLocalBounds());
    int top = picture.getHeight(), bottom = 0;
    std::vector<std::pair<int, int>> hits;
    for (int y = legendBottom; y < picture.getHeight(); ++y)
        for (int x = 80; x < picture.getWidth(); ++x)
            if (const auto pixel = picture.getPixelAt (x, y); pixel.getBlue() > pixel.getRed() + 90) { hits.push_back ({ x, y }); top = std::min (top, y); bottom = std::max (bottom, y); }
    check (hits.size() > 50, "No curve found");
    std::set<int> high, low;
    for (const auto& [x, y] : hits) { if (y < top + 8) high.insert (x); if (y > bottom - 8) low.insert (x); }
    std::vector<int> both;
    std::set_intersection (high.begin(), high.end(), low.begin(), low.end(), std::back_inserter (both));
    check (! high.empty() && ! low.empty() && both.size() * 4 < high.size(), "Neighbouring taps are drawn in one column");
}

// I8
void hiddenWindow()
{
    const auto level = [] (Page& page)
    { return plotNamed (*Checks::raw (page.a()), "Original response").series[0].rawValuesDb; };
    static const auto roomy = makeFixture (0.5f, 3000.0f, 8192);
    std::vector<double> plain, gated;
    { Page page; page.load (roomy); plain = level (page); }
    Page page (1240, true, [] (AnalysisViewState& v) { v.measurementGatingModeIndex = 2; v.measurementTimeWindowMs = 5.0; });
    page.load (roomy); gated = level (page);
    check (plain == gated, "A time window without a visible control changes the report");
    page.a().setDeveloperModeEnabled (true); page.settle();
    check (level (page) != plain, "Developer mode must use its own time window");
    page.a().setDeveloperModeEnabled (false); page.settle();
    check (level (page) == plain, "Leaving developer mode keeps the window");
}

const Suite suite { "analysis", {
    { "cancel", cancelObsoleteJob }, { "hidden-job", hiddenPageStopsJob }, { "smoother-equality", smootherEquality },
    { "display-curves", displayCurves }, { "developer-plots", developerPlots }, { "comparison-level", comparisonLevel },
    { "scene-prewarm", analysisWhileSceneWarms },
    { "scene-xtc", sceneXtcState }, { "scene-plain", sceneWithoutXtc }, { "busy-text", busyText },
    { "design-only", designWithoutFilter }, { "keep-while-busy", keepWhileBusy }, { "korean", koreanPage },
    { "frequency-ticks", frequencyTicks }, { "colours", colours }, { "focus-ring", focusRing }, { "reset-after-fit", resetAfterFit },
    { "previous-step", previousStep }, { "setup-texts", setupTexts }, { "setup-start", setupStart }, { "export-cancel", exportCancel }, { "export-failure", exportFailure },
    { "export-measurement", exportMeasurement }, { "export-outcomes", exportOutcomes }, { "export-start-folder", exportStartFolder },
    { "export-refresh", exportListRefresh }, { "display-texts", displayTexts }, { "details-scroll", detailsScroll }, { "time-cards", timeCards },
    { "names", accessibleNames }, { "wheel", wheel }, { "first-window", firstWindow }, { "source-mimo", sourceMimoManifest },
    { "tap-zoom", tapZoom }, { "hidden-window", hiddenWindow }
} };
}
