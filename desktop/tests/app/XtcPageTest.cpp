// SPDX-License-Identifier: AGPL-3.0-only
#include "AppTest.h"
#include "Audio/Engine/AudioEngine.h"
#include "Audio/Spatial/SpatialGraph.h"
#include "Brir/HeadTrackedBrirBundle.h"
#include "HeadTracking/HeadTrackingService.h"
#include "InlineFeatureHost.h"
#include "Measurements/RoomCorrectionWorkspace.h"
#include "Persistence/AppStateStore.h"
#include "Persistence/SystemPresetSerializer.h"
#include "Spatialization/RetargetableBrirConvolver.h"
#include "Ui/Analysis/AnalysisComponent.h"
#include "Ui/Project/ProjectComponent.h"
#include "Ui/Project/ProjectController.h"
#include "Ui/Routing/PlaybackOutputController.h"
#include "Ui/Routing/RoutingComponent.h"
#include "Ui/Spatial/PlaybackPresentation.h"
#include "Ui/Spatial/SpatialRendererComponent.h"
#include "Ui/Spatial/SpatialSession.h"
#include "Ui/Xtc/MainComponent.h"

#include <array>
#include <functional>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#if JUCE_MAC
 #include <CoreFoundation/CFRunLoop.h>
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
using namespace xtc;

namespace xtc
{
struct XtcSessionStatusTestAccess
{
    using Main = MainComponent;
    static juce::String status (Main& m) { return m.statusEditor.getText(); }
    static juce::String summary (Main& m) { return m.measurementSummaryEditor.getText(); }
    static juce::String sourceSummary (Main& m) { return m.activeDesignInputSummary; }
    static juce::String trackingStatus (Main& m) { return m.headTrackedRuntimeStatus; }
    static juce::Slider& timeWindow (Main& m) { return m.designTimeWindowSlider; }
    static juce::ToggleButton& itdToggle (Main& m) { return m.headModelItdToggle; }
    static juce::Button& itdSetup (Main& m) { return m.headModelItdSetupButton; }
    static juce::Button& clear (Main& m) { return m.clearFiltersButton; }
    static juce::Button& bypass (Main& m) { return m.bypassXtcFilterButton; }
    static juce::ComboBox& mode (Main& m) { return m.modeBox; }
    static GeneratorSettingsComponent& generator (Main& m) { return m.generatorControls; }
    static std::shared_ptr<DesignedFilterSet> filters (Main& m) { return m.activeStaticFilters; }
    static int generation (Main& m) { return m.latestDesignGeneration.load(); }
    // The native file dialog stays closed. Its callback ends in finishExport.
    static bool exportBlocked (Main& m) { return m.exportChooser != nullptr; }
    static void answerExport (Main& m, const juce::File& chosen, std::function<void (const juce::File&)> save)
    {
        m.exportChooser = std::make_unique<juce::FileChooser> ("test");
        m.finishExport (chosen, save);
    }
    static bool bypassRestorePending (Main& m) { return m.startupBypassRestorePending; }
    static void changeInputs (Main& m) { ++m.designInputRevision; }
    static bool pendingInstall (Main& m) { return m.pendingStaticDesignInstall != nullptr; }
    static bool busy (Main& m)
    {
        return m.designJobInFlight || m.autoDesignRefreshPending || m.pendingStaticDesignInstall != nullptr;
    }
    static bool bankReady (Main& m)
    {
        return ! busy (m) && m.activeHeadTrackedBankGeneration > 0 && ! m.headTrackedBankStale
            && m.audibleHeadTrackedBankGeneration == m.activeHeadTrackedBankGeneration;
    }
    static void makeBankStale (Main& m) { m.headTrackedBankStale = true; }
    // A newer bank took over the cells but its centre filter never became audible.
    static void replaceSilentBank (Main& m)
    {
        for (auto& filter : m.headTrackedFilters) filter = std::make_shared<DesignedFilterSet> (*filter);
        m.activeHeadTrackedBankGeneration += 1;
        m.headTrackedBankStale = true;
    }
    static void awaitBypassForFilter (Main& m)
    {
        m.pendingStaticDesignInstall->phase = Main::PendingStaticInstallPhase::waitingForCleanBypass;
        m.pendingStaticDesignInstall->cleanBypassReason = Main::PendingStaticCleanBypassReason::latencyChange;
    }
    static void awaitBypassForBank (Main& m)
    {
        m.deferHeadTrackedInstallUntilCleanBypass (2, Main::HeadTrackedCleanBypassReason::latencyChange);
    }
    static XtcPlayback playback (const AnalysisComponent& analysis) { return analysis.xtcPlayback(); }
    static bool analysingCell (Main& m, size_t cell)
    {
        return m.getActiveStaticFilters() == m.headTrackedFilters[cell]
            && m.getEffectiveMeasurementForAnalysis() == m.headTrackedMeasurements[cell]
            && m.getActiveDesign() == m.headTrackedDesigns[cell];
    }
    static int requestedCell (Main& m) { return m.scenePhysicalTracking.requestedCell; }
    static void track (Main& m, const std::shared_ptr<spatial::SpatialGraph>& graph,
                       const head_tracking::HeadTrackingRuntimeSnapshot& pose)
    { m.updateScenePhysicalTracking (graph, pose); }
    static void rotate (Main& m, const std::shared_ptr<spatial::SpatialGraph>& audible)
    { m.enqueueSceneListenerPose ({ spatial::ListenerRotation::fromDegrees (10, 0, 0) }, audible); }
    static void startCacheLoads (Main& m)
    {
        m.importUpdatedCachedMeasurementIfAvailable();
        m.importUpdatedCachedHeadTrackedBundleIfAvailable();
    }
    static void measure (Main& m, std::shared_ptr<BrirData> brir)
    { m.setMeasurement (std::move (brir), "measured", false, true); }
    static void measureBank (Main& m, std::shared_ptr<HeadTrackedBrirBundle> bank)
    { m.setHeadTrackedBundle (std::move (bank), "measured bank", true); }
};

// ProjectComponent grants friendship only to this exact type. Keep its definition
// token-identical to PersistenceTest.cpp in the shared test executable.
struct ProjectPromptTestAccess
{
    static void choose(ProjectComponent& page,int answer)
    {
        page.unsavedPromptOverride=[answer](auto complete){complete(answer);};
    }
    static void answer(ProjectComponent& page,int& asked,const int& choice)
    {
        page.unsavedPromptOverride=[&asked,&choice](auto complete){++asked;complete(choice);};
    }
};

struct SpatialEngineTestAccess
{
    // A renderer exchange in progress refuses filter installs.
    static void holdRenderer (AudioEngine& e, bool hold)
    {
        e.spatialModePhase = hold ? AudioEngine::SpatialModePhase::fadingOut : AudioEngine::SpatialModePhase::idle;
        e.pendingSpatialEnable.store (hold ? (e.isSpatialEnabled() ? 1 : 0) : -1);
        if (hold) e.spatialModeOrigin = { e.spatialGraph, {}, e.spatialEnabled.load() };
    }
    static void changeDeviceGeometry (AudioEngine& e) { e.xtcProcessorGeometryRevision.fetch_add (2); }
};
}

namespace
{
using Access = XtcSessionStatusTestAccess;
using EngineAccess = SpatialEngineTestAccess;
using Buffer = juce::AudioBuffer<float>;
constexpr int block = 128;

juce::String ko (const char* text) { return juce::String::fromUTF8 (text); }

void contains (const juce::String& text, const char* wanted, const std::string& what)
{
    check (text.contains (ko (wanted)), what + ": \"" + wanted + "\" is missing in \"" + text.toStdString() + "\"");
}

void lacks (const juce::String& text, const char* unwanted, const std::string& what)
{
    check (! text.containsIgnoreCase (ko (unwanted)), what + ": \"" + unwanted + "\" must not appear in \"" + text.toStdString() + "\"");
}

void pump (double milliseconds)
{
    const auto end = juce::Time::getMillisecondCounterHiRes() + milliseconds;
    do
    {
       #if JUCE_MAC
        CFRunLoopRunInMode (kCFRunLoopDefaultMode, 0.002, true);
       #elif JUCE_WINDOWS
        MSG message;
        while (PeekMessage (&message, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage (&message); DispatchMessage (&message); }
        juce::Thread::sleep (1);
       #else
        juce::Thread::sleep (1);
       #endif
    }
    while (juce::Time::getMillisecondCounterHiRes() < end);
}

// The limit only bounds a failure on a busy machine. It is not a timing check.
constexpr double defaultWaitMs = 40000;
bool waitFor (const std::function<bool()>& done, double maximumMilliseconds = defaultWaitMs)
{
    const auto end = juce::Time::getMillisecondCounterHiRes() + maximumMilliseconds;
    while (! done())
    {
        if (juce::Time::getMillisecondCounterHiRes() > end) return false;
        pump (4);
    }
    return true;
}

struct SilentDevice final : juce::AudioIODevice
{
    SilentDevice() : AudioIODevice ("XtcPage", "XtcPageDummy") { channels.setRange (0, 2, true); }
    juce::StringArray getOutputChannelNames() override { return { "Out 1", "Out 2" }; }
    juce::StringArray getInputChannelNames() override { return { "In 1", "In 2" }; }
    juce::Array<double> getAvailableSampleRates() override { return { 48000.0 }; }
    juce::Array<int> getAvailableBufferSizes() override { return { block }; }
    int getDefaultBufferSize() override { return block; }
    juce::String open (const juce::BigInteger&, const juce::BigInteger&, double, int) override { opened = true; return {}; }
    void close() override { stop(); opened = false; }
    bool isOpen() override { return opened; }
    void start (juce::AudioIODeviceCallback* next) override { callback = next; if (callback) callback->audioDeviceAboutToStart (this); }
    void stop() override { if (auto* old = std::exchange (callback, nullptr)) old->audioDeviceStopped(); }
    bool isPlaying() override { return callback != nullptr; }
    juce::String getLastError() override { return {}; }
    int getCurrentBufferSizeSamples() override { return block; }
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
    SilentType() : AudioIODeviceType ("XtcPageDummy") {}
    void scanForDevices() override {}
    juce::StringArray getDeviceNames (bool) const override { return { "XtcPage" }; }
    int getDefaultDeviceIndex (bool) const override { return 0; }
    int getIndexOfDevice (juce::AudioIODevice*, bool) const override { return 0; }
    bool hasSeparateInputsAndOutputs() const override { return true; }
    juce::AudioIODevice* createDevice (const juce::String&, const juce::String&) override { return new SilentDevice(); }
};

std::shared_ptr<BrirData> brir (float cross = 0.4f, double rate = 48000, int delay = 72)
{
    std::array<std::vector<float>, 4> h;
    for (auto& path : h) path.assign (2048, 0.0f);
    h[0][64] = h[3][64] = 0.5f;
    h[1][(size_t) delay] = 0.5f * cross;
    h[2][(size_t) delay + 1] = 0.45f * cross;
    return BrirData::createFromChannels ("test", rate, h);
}

struct Page
{
    explicit Page (bool project = true, const std::function<void (AppStateStore&, juce::ApplicationProperties&)>& before = {})
    {
        juce::PropertiesFile::Options options;
        options.applicationName = "xtcpage";
        options.filenameSuffix = "settings";
        options.folderName = folder.path.getFullPathName();
        options.osxLibrarySubFolder = "Application Support";
        options.doNotSave = true;
        options.millisecondsBeforeSaving = -1;
        properties.setStorageParameters (options);
        store = std::make_unique<AppStateStore> (properties, folder.path);
        if (project) store->beginProjectSession();
        if (before) before (*store, properties);

        // The shared model reads its built-in response from the source folder.
        check (juce::File (__FILE__).getParentDirectory().getParentDirectory().getParentDirectory().setAsCurrentWorkingDirectory(), "Source folder");

        engine = std::make_unique<AudioEngine>();
        auto& devices = engine->getDeviceManager();
        devices.addAudioDeviceType (std::make_unique<SilentType>());
        check (devices.getAvailableDeviceTypes().size() == 1, "Refusing a real audio device");
        check (devices.initialise (2, 2, nullptr, false).isEmpty(), "Silent device");
        engine->ensureRoutingStateMatchesCurrentDevice();
        devices.addAudioCallback (engine.get());
        auto routing = engine->getRoutingState();
        for (size_t i = 0; i < 2; ++i)
        {
            routing.outputChannels[i].role = OutputRole::speaker;
            routing.outputChannels[i].speakerPosition = i == 0 ? "FL" : "FR";
        }
        juce::String error;
        check (engine->setRoutingState (routing, error), "Stereo routing");
        engine->setXtcBypassed (true); // The app starts like this.
        openPage();
    }

    ~Page()
    {
        main.reset();
        engine->getDeviceManager().removeAudioCallback (engine.get());
        engine->getDeviceManager().closeAudioDevice();
    }

    void openPage()
    {
        main = std::make_unique<MainComponent> (*store, *engine, tracker, ! store->isProjectSession());
        main->getProperties().set ("sparc.canonicalNavigation", true);
        main->setSize (1100, main->getPreferredContentHeight (1100));
    }

    float play (int blocks = 1, int samples = block)
    {
        Buffer in (2, samples), out (2, samples);
        in.clear();
        in.setSample (0, 0, 0.0f);
        juce::FloatVectorOperations::fill (in.getWritePointer (0), 0.125f, samples);
        const juce::ScopedLock lock (engine->getDeviceManager().getAudioCallbackLock());
        for (int i = 0; i < blocks; ++i)
            engine->audioDeviceIOCallbackWithContext (in.getArrayOfReadPointers(), 2, out.getArrayOfWritePointers(), 2, samples, {});
        return out.getMagnitude (0, samples);
    }

    std::shared_ptr<spatial::SpatialGraph> beginScene (spatial::SpatialGraphDesign design)
    {
        juce::String error;
        auto graph = std::make_shared<spatial::SpatialGraph>();
        const bool ready = graph->prepare (std::move (design), block, nullptr, error);
        check (ready, "Prepare scene: " + error.toStdString());
        const bool installed = engine->installSpatialGraph (graph, engine->getRoutingRevision(), error);
        check (installed, "Install scene: " + error.toStdString());
        return graph;
    }

    void accept (spatial::SpatialGraphDesign design)
    {
        const auto graph = beginScene (std::move (design));
        check (waitFor ([&]
        {
            play (32);
            engine->reclaimSpatialTransition();
            const auto accepted = engine->getAcceptedSpatialState();
            return accepted.graph == graph && accepted.spatialEnabled;
        }), "Scene was not accepted");
    }

    // The smallest scene that plays FL and FR, with or without the installed XTC bank.
    spatial::SpatialGraphDesign stereoDesign (bool withXtc)
    {
        using namespace spatial;
        SpatialGraphDesign d;
        d.sceneGraph = true;
        d.matrixInputs = d.physicalOutputs = 2;
        d.virtualChannels = 3;
        d.outputBindings = engine->getRoutingState().outputChannels;
        d.sceneSources = pcmScene (2, false);
        d.sceneBasis = makeLayout (LayoutKind::stereo);
        d.sceneBasis.channels.push_back ({ "LFE", "LFE", 0, 0, 1, true });
        if (withXtc) d.physicalXtc = engine->getRendererXtcCoefficients();
        auto& c = d.configuration;
        c.enabled = c.rawBrirPlayback = c.explicitOutputRouting = c.stereoListening = true;
        c.stereoXtc = c.speakerXtcEnabled = withXtc;
        c.rendererMode = withXtc ? RendererMode::xtcOnly : RendererMode::direct;
        c.inputCount = 2;
        c.destination = RenderDestination::speakers;
        c.spatialToVirtual.clear();
        c.virtualToHardware.clear();
        auto matrices = std::make_shared<OutputMatrixFilters>();
        for (int i = 0; i < 2; ++i)
        {
            c.spatialToVirtual.push_back ({ i, i, 1.0f });
            c.virtualToHardware.push_back ({ i, i, 1.0f });
            matrices->c.push_back ({ i, i, { 1.0f } });
            matrices->d.push_back ({ i, i, { 1.0f } });
            d.outputs.push_back ({ i, i, { 1.0f } });
        }
        d.outputFilters = matrices;
        return d;
    }

    void playStereo (bool withXtc)
    {
        accept (stereoDesign (withXtc));
        check (play (8) > 0.01f, "The scene is silent");
    }

    PlaybackPresentation card (bool failed = false, bool preparing = false)
    {
        const auto accepted = engine->getAcceptedSpatialState();
        check (accepted.graph != nullptr, "No accepted scene");
        const auto& c = accepted.graph->design().configuration;
        return makePlaybackPresentation (c, &c, accepted.spatialEnabled, 0, false, preparing, {}, main->getSessionStatus(), failed, failed);
    }

    void measured (std::shared_ptr<BrirData> data)
    {
        Access::measure (*main, std::move (data));
        check (waitFor ([&] { return ! Access::busy (*main); }), "Design did not finish");
    }

    void designed()
    {
        measured (brir());
        check (Access::filters (*main) != nullptr && engine->hasActiveFilters(),
               "No filter: " + Access::status (*main).toStdString());
    }

    template <typename Type> Type* find (const juce::String& id)
    {
        std::function<juce::Component* (juce::Component&)> visit = [&] (juce::Component& parent) -> juce::Component*
        {
            for (auto* child : parent.getChildren())
            {
                if (child->getComponentID() == id) return child;
                if (auto* found = visit (*child)) return found;
            }
            return nullptr;
        };
        return dynamic_cast<Type*> (visit (*main));
    }

    juce::Button& button (const char* id)
    {
        auto* found = find<juce::Button> (id);
        check (found != nullptr, std::string ("No button ") + id);
        return *found;
    }

    juce::Label& label (const char* id)
    {
        auto* found = find<juce::Label> (id);
        check (found != nullptr, std::string ("No line ") + id);
        return *found;
    }

    ScopedFolder folder;
    juce::ApplicationProperties properties;
    std::unique_ptr<AppStateStore> store;
    std::unique_ptr<AudioEngine> engine;
    head_tracking::HeadTrackingService tracker;
    std::unique_ptr<MainComponent> main;
};

HeadTrackedBrirBundle bundle (const juce::String& source = "fixture")
{
    HeadTrackedBrirBundle result;
    result.sampleRate = 48000;
    result.numSamples = 2048;
    result.rawLateralSpan = 10;
    result.leftRawLateralDelta = -10;
    result.leftDirectionSign = -1;
    result.observedRightRawLateralDelta = 10;
    for (int i = 0; i < 5; ++i)
    {
        HeadTrackedBrirAnchor anchor;
        anchor.id = "p" + juce::String (i);
        anchor.canonicalLateralPosition = 0.5 * (i - 2);
        anchor.rawLateralCoordinate = anchor.canonicalLateralPosition * 10;
        anchor.trackingSource = source;
        anchor.poseSequence = (std::uint64_t) i + 1;
        anchor.capturedAtSeconds = i;
        anchor.brir = brir (0.3f + 0.05f * (float) i, 48000, 70 + i);
        result.anchors.push_back (std::move (anchor));
    }
    return result;
}

void saveBrir (Page& page, const std::shared_ptr<BrirData>& data)
{
    const auto file = page.store->getBrirCacheFile();
    file.getParentDirectory().createDirectory();
    juce::String error;
    const bool saved = data->saveToWavFile (file, page.engine->getFormatManager(), error);
    check (saved, error.toStdString());
}

void saveBundle (Page& page, const HeadTrackedBrirBundle& data)
{
    const auto file = page.store->getHeadTrackedBrirCacheFile();
    file.getParentDirectory().createDirectory();
    juce::String error;
    const bool saved = HeadTrackedBrirBundleSerializer::save (file, data, error);
    check (saved, error.toStdString());
}

void newMeasurementAfterProjectOpen()
{
    Page page;
    page.main->restoreProjectMeasurement ({}, {});
    saveBrir (page, brir (0.4f));
    check (waitFor ([&] { return page.main->getMeasurement() != nullptr; }, 8000), "The new BRIR never reached the XTC page");
    check (waitFor ([&] { return Access::filters (*page.main) != nullptr; }), "The new BRIR was not designed");

    // A second measurement replaces the first one.
    const auto first = page.main->getMeasurement();
    page.main->restoreProjectMeasurement (first, {});
    pump (1100); // File identities use whole seconds on some file systems.
    saveBrir (page, brir (0.2f));
    check (waitFor ([&] { return page.main->getMeasurement() != first; }, 8000), "The second BRIR never reached the XTC page");
}

void newBundleAfterProjectOpen()
{
    Page page;
    Access::mode (*page.main).setSelectedId (xtc_mode::measuredHeadTracking, juce::sendNotificationSync);
    page.main->restoreProjectMeasurement ({}, {});
    saveBundle (page, bundle());
    check (waitFor ([&] { return page.main->getProjectTrackingMeasurement() != nullptr; }, 8000), "The new bundle never reached the XTC page");
}

void olderFilesStayIgnored()
{
    Page page;
    saveBrir (page, brir());
    saveBundle (page, bundle());
    page.main->restoreProjectMeasurement ({}, {});
    pump (900);
    check (page.main->getMeasurement() == nullptr && page.main->getProjectTrackingMeasurement() == nullptr,
           "A file from before the project was opened replaced the project source");

    // Outside a project, restored exact filters keep their own source.
    Page plain (false);
    plain.main->restoreProjectMeasurement ({}, {});
    saveBrir (plain, brir());
    pump (900);
    check (plain.main->getMeasurement() == nullptr, "Restored filters lost their source");
}

void clearSaysMuted()
{
    Page page;
    page.designed();
    page.playStereo (true);
    lacks (Access::status (*page.main), "음소거", "While XTC plays");
    lacks (page.card (true).changeText, "음소거", "Failed preparation while the old filter plays");
    contains (page.card (true).changeText, "기존 필터 유지", "Failed preparation while the old filter plays");

    Access::clear (*page.main).onClick();
    checkNear (page.play (8), 0, 0, "Protective mute after clearing");
    pump (300);
    contains (Access::status (*page.main), "음소거", "Page after clearing");
    contains (Access::status (*page.main), "XTC 생성", "Page names the way back");
    lacks (Access::status (*page.main), "bypass path", "Page after clearing");
    for (const bool preparing : { false, true })
    {
        const auto card = page.card (! preparing, preparing);
        contains (card.title, "음소거", "Card title after clearing");
        contains (card.changeText, "음소거", "Card after clearing");
        contains (card.detail, "XTC 생성", "Card names the way back");
        lacks (card.changeText + card.detail, "기존 필터 유지", "Card after clearing");
    }
}

void clearWithoutXtcKeepsSound()
{
    Page page;
    page.designed();
    page.playStereo (false);
    const auto before = page.play (4);
    const auto card = page.card (true);
    Access::clear (*page.main).onClick();
    checkNear (page.play (8), before, 1.0e-6, "Plain stereo after clearing");
    pump (300);
    lacks (Access::status (*page.main), "음소거", "Page with plain stereo");
    checkText (page.card (true).changeText, card.changeText, "Card with plain stereo");
    contains (page.card (true).changeText, "기존 필터 유지", "Card with plain stereo");
}

void missingSourceSaysMuted()
{
    {
        Page page;
        page.designed();
        page.playStereo (true);
        Access::mode (*page.main).setSelectedId (xtc_mode::measuredHeadTracking, juce::sendNotificationSync);
        checkNear (page.play (8), 0, 0, "Mute without a bundle");
        pump (300);
        contains (Access::status (*page.main), "음소거", "Page without a bundle");
        contains (Access::status (*page.main), "BRIR 묶음", "Page names the missing source");
        contains (page.card (true).changeText, "음소거", "Card without a bundle");
    }
    Page page;
    page.designed();
    page.playStereo (true);
    page.measured (brir (0.4f, 44100)); // The designer accepts 48 kHz only.
    check (Access::filters (*page.main) == nullptr, "Expected a failed design");
    pump (300);
    contains (Access::status (*page.main), "음소거", "Page after a failed design");
    contains (page.card (true).changeText, "음소거", "Card after a failed design");
}

void oldFilterNeedsNoGenerator()
{
    // A saved generator of another version cannot replace the filter of the previous source.
    Page page;
    page.designed();
    page.playStereo (true);
    auto settings = Access::generator (*page.main).getSettings();
    settings.kind = generation::GeneratorKind::fdrpLegacy;
    Access::generator (*page.main).setSettings (settings);
    page.main->setSharedSource (true);
    checkNear (page.play (8), 0, 0, "Filter of the previous source");
    check (! page.engine->hasActiveFilters(), "The filter of the previous source stayed installed");
    contains (Access::status (*page.main), "생성기", "Page with an unsupported generator");
}

void replaceWhileSceneWarms()
{
    Page page;
    page.designed();
    page.playStereo (true);
    auto& main = *page.main;
    const auto a = main.getActiveStaticFilters();
    const auto graphA = page.engine->getAcceptedSpatialState().graph;
    auto displayed = a;
    main.setAnalysisStateChangedCallback ([&] { displayed = main.getActiveStaticFilters(); });
    const auto redesign = [&] (double ms)
    {
        Access::timeWindow (main).setValue (ms, juce::sendNotificationSync);
        check (waitFor ([&] { return ! Access::busy (main); }), "Replacement did not finish");
        return Access::filters (main);
    };
    const auto b = redesign (9.0);
    const auto graphB = page.beginScene (page.stereoDesign (true));
    // No callbacks run while C installs. A remains accepted but B owns the
    // renderer's retention decision and will finish without another design.
    const auto c = redesign (8.0);
    check (a && b && c && a != b && b != c && page.engine->getSpatialGraph() == graphB
           && page.engine->getAcceptedSpatialState().graph == graphA, "B was not warming under A");
    check (displayed == a && main.getActiveStaticFilters() == a, "Analysis left A before B was audible");
    check (waitFor ([&]
    {
        page.play (32);
        page.engine->reclaimSpatialTransition();
        return page.engine->getAcceptedSpatialState().graph == graphB;
    }), "B was not accepted");
    check (page.play (8) > 0.01f && main.getSessionStatus().playback == XtcPlayback::retained,
           "Audible B was reported muted");
    check (main.getActiveStaticFilters() == b && waitFor ([&] { return displayed == b; }, 3000),
           "A to B did not update analysis while both scenes were retained");
    page.playStereo (true);
    check (waitFor ([&] { return displayed == c; }, 3000), "C did not replace B");
    main.setAnalysisStateChangedCallback ({});
}

// "기존 필터 유지" and the sound must agree in every step.
void cardAgreesWithTheSound()
{
    Page page;
    page.designed();
    page.playStereo (true);
    const auto playing = page.play (8);
    const auto original = page.main->getActiveStaticFilters();
    const auto design = page.main->getActiveDesign();
    const auto measurement = page.main->getEffectiveMeasurementForAnalysis();
    check (original && design && measurement, "No analysis input for the first scene");
    auto displayed = original;
    page.main->setAnalysisStateChangedCallback ([&] { displayed = page.main->getActiveStaticFilters(); });
    Access::timeWindow (*page.main).setValue (9.0, juce::sendNotificationSync);
    contains (page.card (false, true).changeText, "기존 필터 유지", "Card while a setting change is designed");
    check (waitFor ([&] { return ! Access::busy (*page.main); }), "Design did not finish");
    checkNear (page.play (8), playing, 1.0e-3, "Same-mode replacement keeps the old scene audible");
    check (Access::filters (*page.main) != original && displayed == original
           && page.main->getActiveDesign() == design && page.main->getEffectiveMeasurementForAnalysis() == measurement,
           "Analysis changed before the playing scene did");
    contains (page.card (false, true).changeText, "기존 필터 유지", "Card after a same-mode replacement");
    lacks (page.card (false, true).title, "음소거", "Card after a same-mode replacement");
    pump (300);
    contains (page.label ("xtc.playbackState").getText(), "이전 XTC 필터", "Page after a same-mode replacement");

    // A second replacement before the scene arrives is still the same case.
    Access::timeWindow (*page.main).setValue (8.0, juce::sendNotificationSync);
    check (waitFor ([&] { return ! Access::busy (*page.main); }), "Second design did not finish");
    checkNear (page.play (8), playing, 1.0e-3, "Second replacement");
    check (page.main->getActiveStaticFilters() == original && displayed == original,
           "A second edit replaced the audible analysis with an intermediate result");
    contains (page.card (true).changeText, "기존 필터 유지", "Card after the second replacement");

    // The new scene uses the new filter.
    page.playStereo (true);
    pump (300);
    check (displayed == Access::filters (*page.main) && displayed != original && page.main->getActiveDesign() != design,
           "Scene adoption did not update the analysis callback");
    contains (page.label ("xtc.playbackState").getText(), "재생에 사용 중", "Page with the new scene");

    // Another measurement is a protected change: silent until the scene follows.
    page.measured (brir (0.2f));
    checkNear (page.play (8), 0, 0, "Protected replacement");
    check (! displayed && ! page.main->getActiveStaticFilters() && ! page.main->getActiveDesign()
           && ! page.main->getEffectiveMeasurementForAnalysis(), "A muted scene exposed an unapplied analysis");
    for (const bool failed : { false, true })
    {
        const auto card = page.card (failed, ! failed);
        contains (card.changeText, "음소거", "Card after a protected replacement");
        lacks (card.changeText + card.detail, "기존 필터 유지", "Card after a protected replacement");
        PlaybackProblemFacts facts;
        facts.preparationFailed = failed;
        facts.rendererInstalled = true;
        facts.speakerXtcMuted = card.mutedReason;
        contains (playbackProblemText (facts).headline, "음소거", "Dock after a protected replacement");
        lacks (playbackProblemText (facts).detail, "유지", "Dock after a protected replacement");
    }
    // The held router reports a role change, but the cause is a missing file.
    PlaybackProblemFacts missing; missing.spatialFault = 2;
    contains (playbackProblemText (missing).headline, "출력 배정 변경", "Dock after a role change");
    missing.missingFilter = juce::String::fromUTF8 ("\"room.sparcmimo\"을 찾을 수 없습니다.");
    contains (playbackProblemText (missing).headline, "필터 파일 없음", "Dock without the filter file");
    contains (playbackProblemText (missing).detail, "room.sparcmimo", "Dock without the filter file");
    lacks (playbackProblemText (missing).detail, "배정", "Dock without the filter file");
    page.playStereo (true);
    lacks (page.card().title, "음소거", "Card with the scene of the new measurement");
    check (waitFor ([&] { return displayed && displayed == Access::filters (*page.main); }),
           "Analysis did not resume with the new measurement");
    page.main->setAnalysisStateChangedCallback ({});
    check (page.card().mutedReason.isEmpty(), "Muted reason while the scene plays");
}

juce::File stereoResponse (const juce::File& folder, int side)
{
    Buffer audio (2, 8192);
    audio.clear();
    audio.setSample (side, 400, 0.5f);
    audio.setSample (1 - side, 412, 0.3f);
    audio.setSample (side, 1364, 0.05f);
    audio.setSample (1 - side, 1376, 0.03f);
    const auto file = folder.getChildFile (side == 0 ? "fl.wav" : "fr.wav");
    std::unique_ptr<juce::OutputStream> stream = file.createOutputStream();
    juce::WavAudioFormat wav;
    auto writer = wav.createWriterFor (stream, juce::AudioFormatWriterOptions{}.withSampleRate (48000).withNumChannels (2).withBitsPerSample (24));
    check (writer && writer->writeFromAudioSampleBuffer (audio, 0, audio.getNumSamples()), "Write field response");
    return file;
}

// A full scene design with a measured lateral bank, installed as the app installs it.
void playTrackedField (Page& page)
{
    using namespace spatial;
    SpatialConfiguration c;
    c.enabled = c.rawBrirPlayback = c.projectWorkflow = c.roleManagedOutputs = c.speakerXtcEnabled = true;
    c.rendererMode = RendererMode::spatial;
    c.destination = RenderDestination::speakers;
    c.inputCount = 2;
    c.upmixMode = UpmixMode::routingOnly;
    c.sharedModel = false;
    c.virtualLayout = LayoutKind::stereo;
    c.continuousBrir = c.field.enabled = true;
    c.field.mode = 1;
    c.explicitOutputRouting = true;
    c.spatialToVirtual = c.virtualToHardware = { { 0, 0, 1 }, { 1, 1, 1 } };
    c.headphoneEtcTargetCsv.clear();
    for (int side = 0; side < 2; ++side)
    {
        BrirAssignment entry;
        entry.channelId = side == 0 ? "FL" : "FR";
        entry.stereoFile = stereoResponse (page.folder.path, side).getFullPathName();
        c.virtualBrirs.push_back (entry);
    }
    auto design = designSpatialGraph (c, page.engine->getRoutingState(), {}, false, page.engine->getRendererXtcCoefficients());
    check (bool (design) && design.trackedField && design.physicalXtc, "Tracked field: " + design.error.toStdString());
    page.accept (std::move (design));
}

head_tracking::HeadTrackingRuntimeSnapshot pose (double lateral, std::uint64_t sequence)
{
    head_tracking::HeadTrackingRuntimeSnapshot result;
    result.config.enabled = true;
    result.state = head_tracking::HeadTrackingRuntimeState::tracking;
    result.freshness.freshness = head_tracking::Freshness::fresh;
    head_tracking::PoseSample sample;
    sample.sequence = 1;
    result.referenceSample = sample;
    sample.sequence = sequence;
    sample.lateralCoordinate = head_tracking::LateralCoordinate { lateral * 10 };
    result.source.latestPose = sample;
    result.relativePose = sample.pose;
    result.relativeLateralCoordinate = sample.lateralCoordinate;
    result.hasReferencePose = true;
    result.referenceGeneration = 1;
    return result;
}

void trackedCellChangesWithinPartition()
{
    using Decoder = spatial::RetargetableBrirConvolver;
    Page page;
    auto& main = *page.main;
    Access::mode (main).setSelectedId (xtc_mode::measuredHeadTracking, juce::sendNotificationSync);
    saveBundle (page, bundle (head_tracking::headTrackingSourceIdentity (pose (0, 1))));
    check (waitFor ([&] { return Access::bankReady (main); }), "No tracking bank");
    playTrackedField (page);
    const auto graph = page.engine->getSpatialGraph();
    std::uint64_t sequence = 1;
    const auto request = [&] (int cell)
    {
        for (int i = 0; i < 3; ++i)
            Access::track (main, graph, pose (0.5 * (cell - 2), ++sequence));
        check (Access::requestedCell (main) == cell, "Tracking request rejected");
        return graph->trackingStats().requested;
    };
    const auto callback = [&] (int samples)
    {
        Decoder::Stats stats;
        auto* previous = Decoder::exchangeThreadStatsTarget (&stats);
        page.play (1, samples);
        Decoder::exchangeThreadStatsTarget (previous);
        check (stats.captured, "The callback did not render the live decoder");
        return stats;
    };
    // Observe the decoder itself. Do not pump the UI timer (which would request
    // centre) or assume which block the asynchronous filter worker will meet.
    const auto awaitCommit = [&] (std::uint64_t generation, int samples)
    {
        const auto deadline = juce::Time::getMillisecondCounterHiRes() + defaultWaitMs;
        for (;;)
        {
            auto stats = callback (samples);
            if (stats.committedGeneration == generation)
            {
                check (stats.appliedGeneration != generation, "Missed the split partition");
                return;
            }
            callback (block - samples);
            check (juce::Time::getMillisecondCounterHiRes() < deadline, "Decoder never committed the target");
        }
    };
    const auto checkCell = [&] (int cell)
    {
        check (Access::analysingCell (main, (size_t) cell) && main.getSessionStatus().audibleTrackingCell == cell,
               "Wrong analysis or playback status for applied cell " + std::to_string (cell));
    };
    const auto left = request (0);
    awaitCommit (left, 64);
    const auto right = request (4);
    check (right > left, "Right did not advance the generation");
    checkCell (2);
    check (callback (64).appliedGeneration == left, "Left did not finish its partition");
    checkCell (0);
    awaitCommit (right, 64);
    checkCell (0);
    check (callback (64).appliedGeneration == right, "Right did not finish its partition");
    checkCell (4);

    // Supersede the middle request before it can commit, right at the final sample.
    const auto transitions = graph->trackingStats().applied;
    const auto centre = request (2);
    awaitCommit (centre, 127);
    const auto skipped = request (4);
    const auto latest = request (0);
    check (latest > skipped && skipped > centre, "Missing rapid tracking requests");
    check (callback (1).appliedGeneration == centre, "Centre lost its last sample");
    checkCell (2);
    awaitCommit (latest, 1);
    checkCell (2);
    check (callback (127).appliedGeneration == latest, "Latest request did not replace the skipped cell");
    check (graph->trackingStats().applied == transitions + 2, "Skipped generations changed the transition count");
    checkCell (0);

    // Reset clears the counters, but retains the last applied decoder.
    graph->reset();
    check (callback (block).appliedGeneration == latest && graph->trackingStats().applied == 0,
           "Reset lost the retained decoder or kept its transition count");
    checkCell (0);

    // Forward a rotation while the old graph still plays. Render just the old
    // graph so the handover cannot finish while its worker builds the filters.
    const auto warming = page.beginScene (page.stereoDesign (true));
    check (page.engine->getSpatialGraph() == warming && page.engine->getAcceptedSpatialState().graph == graph,
           "No previous graph during warmup");
    Access::rotate (main, graph);
    const auto rotated = graph->trackingStats().requested;
    check (rotated > latest, "The previous graph did not receive the rotation");
    Buffer silence (2, block);
    silence.clear();
    check (waitFor ([&]
    {
        const juce::ScopedLock lock (page.engine->getDeviceManager().getAudioCallbackLock());
        check (graph->process (silence, block), "Previous graph failed");
        return graph->trackingStats().appliedGeneration == rotated;
    }), "Forwarded rotation was not applied");
    checkCell (0);
}

void trackedXtcFollowsTheHead()
{
    Page page;
    Access::mode (*page.main).setSelectedId (xtc_mode::measuredHeadTracking, juce::sendNotificationSync);
    saveBundle (page, bundle (head_tracking::headTrackingSourceIdentity (pose (0, 1))));
    check (waitFor ([&] { return Access::bankReady (*page.main); }), "No five-position bank: " + Access::status (*page.main).toStdString());
    playTrackedField (page);
    const auto graph = page.engine->getSpatialGraph();
    std::uint64_t sequence = 1;
    const auto look = [&] (double lateral)
    {
        for (int i = 0; i < 3; ++i) Access::track (*page.main, graph, pose (lateral, ++sequence));
        return Access::requestedCell (*page.main);
    };
    auto displayed = page.main->getActiveStaticFilters();
    page.main->setAnalysisStateChangedCallback ([&] { displayed = page.main->getActiveStaticFilters(); });
    checkNear (look (0), 2, 0, "Filter position at the centre");
    check (Access::analysingCell (*page.main, 2), "Centre analysis input");
    checkNear (look (-1), 0, 0, "Filter position at the left edge");
    checkNear (look (1), 4, 0, "Filter position at the right edge");

    check (Access::analysingCell (*page.main, 2), "A queued pose was reported as already applied");

    auto stale = pose (-1, ++sequence);
    stale.freshness.freshness = head_tracking::Freshness::stale;
    stale.state = head_tracking::HeadTrackingRuntimeState::stale;
    for (int i = 0; i < 3; ++i) Access::track (*page.main, graph, stale);
    checkNear (Access::requestedCell (*page.main), 4, 0, "A stale pose must hold the last filter");
    checkNear (look (-1.5), 4, 0, "A pose outside the measured range must hold the last filter");
    Access::makeBankStale (*page.main);
    checkNear (look (0), 4, 0, "A stale bank must hold the last filter");
    // Hold the target through the timer's disabled-tracker polls. The audio
    // callback, not the request itself, must advance all three analysis inputs.
    check (waitFor ([&] {
        page.play (16);
        return graph->trackingStats().applied > 0 && Access::analysingCell (*page.main, 4)
            && displayed == page.main->getActiveStaticFilters();
    }, 8000), "The applied right cell never reached analysis");
    page.main->setAnalysisStateChangedCallback ({});

    const auto status = page.main->getSessionStatus();
    check (status.installedTrackingCell == 2 && status.audibleTrackingCell == 4,
           "The scene's audible right cell and the installed centre were confused");

    // Redesign the bank while the retained field is off centre. The immutable
    // graph seed is still the old centre, not the FIR that Analysis must show.
    const auto right = displayed;
    const auto oldCentre = Access::filters (*page.main);
    Access::timeWindow (*page.main).setValue (9.0, juce::sendNotificationSync);
    check (waitFor ([&] { return Access::bankReady (*page.main) && Access::filters (*page.main) != oldCentre; }),
           "Replacement bank did not install");
    check (page.main->getActiveStaticFilters() == right, "The replacement bank displaced the retained right cell");
    AnalysisComponent analysis (*page.store, *page.engine);
    analysis.setAnalysisData (page.main->getEffectiveMeasurementForAnalysis(), page.main->getActiveDesign(), right);
    check (Access::playback (analysis) == XtcPlayback::retained, "Retained right cell was reported muted");
    analysis.setAnalysisData ({}, {}, {});
    check (Access::playback (analysis) == XtcPlayback::muted, "Missing tracked input was reported as playing");
    contains (page.label ("xtc.trackingHint").getText(), "머리", "Hint for a tracked field");
}

void audibleXtcIsNotCalledBypassed()
{
    Page page;
    page.designed();
    page.playStereo (true);
    pump (300);
    check (! page.main->getHeadTrackingMonitorState().bypassed, "The tracking page calls audible XTC bypassed");
    check (! page.main->getSessionStatus().bypassed, "The session calls audible XTC bypassed");
    lacks (Access::status (*page.main), "bypass", "Page while XTC plays");
    lacks (Access::status (*page.main), "우회", "Page while XTC plays");
    check (! Access::bypass (*page.main).isVisible(), "The old bypass control has no effect on a scene");

    page.playStereo (false);
    check (page.main->getHeadTrackingMonitorState().bypassed, "Plain stereo does not use the installed filter");
    check (page.main->getSessionStatus().bypassed, "Plain stereo does not use the installed filter");
}

void deadBypassButtonIsHidden()
{
    Page page;
    page.designed();
    pump (300);
    check (! Access::bypass (*page.main).isVisible(), "A bypass button without effect is shown before the first scene");
}

void generatesAgain()
{
    Page page;
    auto& generate = page.button ("xtc.generate");
    check (generate.isVisible() && ! generate.isEnabled() && generate.getTooltip().isNotEmpty(), "Generate without a source");
    page.designed();
    const auto window = Access::timeWindow (*page.main).getValue();
    page.playStereo (true);
    Access::clear (*page.main).onClick();
    check (generate.isVisible() && generate.isEnabled(), "Generate after clearing");
    check (! generate.getBounds().isEmpty() && generate.getParentComponent()->getLocalBounds().contains (generate.getBounds()), "Generate is not laid out");
    generate.onClick();
    check (waitFor ([&] { return ! Access::busy (*page.main); }), "Generate did not finish");
    check (Access::filters (*page.main) != nullptr && page.engine->hasActiveFilters(), "Generate installed nothing");
    checkNear (Access::timeWindow (*page.main).getValue(), window, 0, "Generate changed a setting");
}

void cancelKeepsTheFilter()
{
    Page page;
    page.designed();
    auto& cancel = page.button ("xtc.cancelGenerate");
    auto& generate = page.button ("xtc.generate");
    check (! cancel.isEnabled(), "Cancel without work");
    const auto kept = Access::filters (*page.main);
    generate.onClick();
    check (cancel.isEnabled() && ! generate.isEnabled(), "Buttons while generating");
    contains (page.label ("xtc.playbackState").getText(), "계산", "Progress while generating");
    cancel.onClick();
    check (! cancel.isEnabled() && generate.isEnabled(), "Buttons after cancelling");
    contains (Access::status (*page.main), "취소", "Page after cancelling");
    check (waitFor ([&] { return ! Access::busy (*page.main); }), "The cancelled worker did not stop");
    pump (400);
    check (Access::filters (*page.main) == kept && page.engine->hasActiveFilters(), "Cancelling changed the installed filter");
    generate.onClick();
    check (waitFor ([&] { return ! Access::busy (*page.main); }), "Generate after cancelling");
    check (Access::filters (*page.main) != nullptr && Access::filters (*page.main) != kept, "Generate after cancelling had no effect");

    // A filter of another source must not come back when its replacement is cancelled.
    page.playStereo (true);
    Access::measure (*page.main, brir (0.2f));
    cancel.onClick();
    check (waitFor ([&] { return ! Access::busy (*page.main); }), "The cancelled worker did not stop");
    pump (300);
    check (Access::filters (*page.main) == nullptr && ! page.engine->hasActiveFilters(), "The filter of the previous source returned");
    checkNear (page.play (8), 0, 0, "Mute after cancelling a new source");
    contains (Access::status (*page.main), "음소거", "Page after cancelling a new source");
}

void cancelKeepsACurrentBank()
{
    Page page;
    Access::mode (*page.main).setSelectedId (xtc_mode::measuredHeadTracking, juce::sendNotificationSync);
    saveBundle (page, bundle());
    check (waitFor ([&] { return Access::bankReady (*page.main); }), "No five-position bank");
    auto& cancel = page.button ("xtc.cancelGenerate");
    page.button ("xtc.generate").onClick();
    cancel.onClick();
    check (waitFor ([&] { return ! Access::busy (*page.main); }), "The cancelled worker did not stop");
    check (Access::bankReady (*page.main), "Cancelling a repeated design dropped the bank");
    persistence::SystemPresetXtcState saved;
    juce::String error;
    check (page.main->captureSystemPresetXtc (saved, error), "The bank cannot be saved: " + error.toStdString());

    // After an edit the bank no longer matches, also when the edit comes while a design runs.
    for (const bool whileRunning : { false, true })
    {
        if (whileRunning)
        {
            page.button ("xtc.generate").onClick();
            check (waitFor ([&] { return Access::bankReady (*page.main); }), "No new bank");
            page.button ("xtc.generate").onClick();
        }
        Access::timeWindow (*page.main).setValue (whileRunning ? 8.0 : 9.0, juce::sendNotificationSync);
        cancel.onClick();
        check (waitFor ([&] { return ! Access::busy (*page.main); }), "The cancelled worker did not stop");
        check (! Access::bankReady (*page.main), "The bank of the old settings counts as current");
        check (Access::filters (*page.main) != nullptr, "The old bank must stay installed");
        check (! page.main->captureSystemPresetXtc (saved, error), "An outdated bank was saved");
        contains (error, "XTC 생성", "Reason why the project cannot be saved");
    }
}

void restore (Page& page, const persistence::SystemPresetXtcState& saved)
{
    juce::String error;
    page.engine->setSystemPresetMuted (true);
    check (waitFor ([&] { page.play (16); return page.engine->isSystemPresetMuteSettled(); }), "Mute");
    std::vector<std::shared_ptr<AudioEngine::PreparedStaticFilterInstall>> prepared;
    for (const auto& artifact : saved.artifacts) prepared.push_back (page.engine->prepareStaticFilterInstall (artifact.filters));
    const auto source = page.main->getMeasurement();
    check (page.main->restoreSystemPresetXtc (saved, prepared, error, false), "Restore: " + error.toStdString());
    page.main->restoreProjectMeasurement (source, {});
    page.engine->setSystemPresetMuted (false);
    page.play (64);
    pump (600);
}

// Cancelling after an edit leaves the filter of the earlier settings, as for the bank.
void cancelAfterAnEditIsOutdated()
{
    Page page;
    page.designed();
    auto& window = Access::timeWindow (*page.main);
    auto& cancel = page.button ("xtc.cancelGenerate");
    persistence::SystemPresetXtcState saved;
    juce::String error;
    const auto state = [&] { return page.main->getSessionStatus(); };
    const auto idle = [&] (const char* what) { check (waitFor ([&] { return ! Access::busy (*page.main); }), what); pump (400); };
    const auto outdated = [&] (const std::string& what)
    {
        check (Access::filters (*page.main) != nullptr && page.engine->hasActiveFilters(), what + ": the installed filter is gone");
        checkText (state().stateText, ko ("갱신 필요"), what);
        contains (state().detail, "XTC 필터가 현재 설정과 다릅니다", what);
        lacks (state().detail, "머리 추적", what);
        contains (Access::status (*page.main), "현재 설정과 다릅니다", what + ", page text");
        check (! page.main->captureSystemPresetXtc (saved, error), what + ": saved with settings of another filter");
        contains (error, "XTC 생성", what + ", reason of the refused save");
        check (page.button ("xtc.generate").isEnabled(), what + ": the advised button is off");
    };
    const auto current = [&] (const std::string& what)
    {
        check (! state().needsUpdate, what + ": " + state().stateText.toStdString());
        lacks (Access::status (*page.main), "현재 설정과 다릅니다", what + ", page text");
        check (page.main->captureSystemPresetXtc (saved, error), what + ": " + error.toStdString());
    };
    current ("New filter");
    page.button ("xtc.generate").onClick();
    cancel.onClick(); idle ("Repeated design");
    current ("Cancelled without an edit");
    window.setValue (4.0, juce::sendNotificationSync);
    cancel.onClick(); idle ("Edit before the design starts");
    outdated ("Cancelled edit");
    page.button ("xtc.generate").onClick();
    idle ("Generate");
    current ("Generated again");
    // An edit while a design runs, and another setting than the time window.
    page.button ("xtc.generate").onClick();
    Access::itdToggle (*page.main).setToggleState (! Access::itdToggle (*page.main).getToggleState(), juce::sendNotificationSync);
    cancel.onClick(); idle ("Edit while a design runs");
    outdated ("Cancelled edit of a running design");
    // Cancelling the repair changes nothing.
    page.button ("xtc.generate").onClick();
    cancel.onClick(); idle ("Cancelled repair");
    outdated ("Cancelled repair");
    // Opening another project keeps a copy to go back to. It must not be refused and stays outdated.
    check (page.main->captureSystemPresetXtc (saved, error, true) && saved.artifacts.size() == 1, "Copy for a rollback: " + error.toStdString());
    restore (page, saved);
    outdated ("After a rollback");
    Access::clear (*page.main).onClick();
    check (! state().needsUpdate && page.main->captureSystemPresetXtc (saved, error), "No filter, nothing outdated");
    page.designed();
    current ("New source");
}

// A project with the five saved filters but without their BRIR bundle.
void restoreSavedBank (Page& page, persistence::SystemPresetXtcState& saved)
{
    juce::String error;
    Access::mode (*page.main).setSelectedId (xtc_mode::measuredHeadTracking, juce::sendNotificationSync);
    saveBundle (page, bundle());
    check (waitFor ([&] { return Access::bankReady (*page.main); }), "No five-position bank");
    check (page.main->captureSystemPresetXtc (saved, error), "Save the bank: " + error.toStdString());
    restore (page, saved);
}

void savedBankSurvivesAnUnrelatedBrir()
{
    for (const bool import : { false, true })
    {
        Page page;
        persistence::SystemPresetXtcState saved;
        restoreSavedBank (page, saved);
        const std::string what = import ? "After an unrelated BRIR" : "Without an import";
        if (import)
        {
            saveBrir (page, brir());
            check (waitFor ([&] { return page.main->getMeasurement() != nullptr; }), "The new BRIR was not loaded");
        }
        Access::timeWindow (*page.main).setValue (4.0, juce::sendNotificationSync);
        pump (600);
        check (Access::bankReady (*page.main), what + ": the saved bank stopped following the head");
        contains (Access::status (*page.main), "저장된 XTC 필터를 그대로 사용합니다", what);
        juce::String error;
        check (page.main->captureSystemPresetXtc (saved, error) && saved.artifacts.size() == 5, what + ": " + error.toStdString());
    }
    // The bundle of the selected mode does replace the saved filters.
    Page page;
    persistence::SystemPresetXtcState saved;
    restoreSavedBank (page, saved);
    const auto old = Access::filters (*page.main);
    pump (1100); // File identities use whole seconds on some file systems.
    saveBundle (page, bundle ("next"));
    check (waitFor ([&] { return Access::bankReady (*page.main) && Access::filters (*page.main) != old; }), "The new bundle was ignored");
    check (! page.main->getSessionStatus().restoredArtifacts, "New filters count as restored");
}

void sourceReportIsCurrent()
{
    Page page;
    page.designed();
    Access::timeWindow (*page.main).setValue (9.0, juce::sendNotificationSync);
    contains (Access::summary (*page.main), "9.0 ms", "Source report after moving the slider");
    lacks (Access::summary (*page.main), "10.0 ms", "Source report after moving the slider");
    check (waitFor ([&] { return ! Access::busy (*page.main); }), "Design did not finish");

    page.main->setSharedSource (true);
    check (waitFor ([&] { return ! Access::busy (*page.main); }), "Shared design did not finish");
    const auto source = Access::sourceSummary (*page.main);
    check (source.isNotEmpty(), "No shared design: " + Access::status (*page.main).toStdString());
    check (Access::summary (*page.main).contains (source), "The report of the shared source is from the previous design");
    Access::clear (*page.main).onClick();
    check (! Access::summary (*page.main).contains (source), "The report describes a cleared design");
}

void manualRaceDisablesUnusedControls()
{
    Page page;
    page.designed();
    auto& generator = Access::generator (*page.main);
    const auto choose = [&] (generation::GeneratorKind kind, generation::RaceModel model)
    {
        auto settings = generator.getSettings();
        settings.kind = kind;
        settings.raceModel = model;
        generator.setSettings (settings);
        generator.onChange();
    };
    const auto enabled = [&]
    {
        const std::array<juce::Component*, 3> controls { &Access::timeWindow (*page.main), &Access::itdToggle (*page.main), &Access::itdSetup (*page.main) };
        int count = 0;
        for (auto* control : controls) count += control->isEnabled() ? 1 : 0;
        return count;
    };
    auto* note = page.find<juce::Label> ("xtc.generator.status");
    choose (generation::GeneratorKind::regularized, generation::RaceModel::basic);
    checkNear (enabled(), 3, 0, "Controls with the inverse filter");
    contains (note->getText(), "측정 BRIR", "Note of the inverse filter");
    choose (generation::GeneratorKind::race, generation::RaceModel::basic);
    checkNear (enabled(), 3, 0, "Controls with automatic RACE");
    choose (generation::GeneratorKind::race, generation::RaceModel::manual);
    checkNear (enabled(), 0, 0, "Controls with manual RACE");
    contains (Access::timeWindow (*page.main).getTooltip(), "수동", "Reason for the time window");
    contains (Access::itdToggle (*page.main).getTooltip(), "수동", "Reason for the ITD correction");
    contains (Access::itdSetup (*page.main).getTooltip(), "수동", "Reason for the ITD setup");
    check (! note->getText().startsWith (ko ("측정 BRIR")), "Manual values are labelled as a measurement");
    contains (note->getText(), "머리 추적", "Note about head tracking");
    lacks (Access::summary (*page.main), "10.0 ms", "Source report with manual RACE");
    choose (generation::GeneratorKind::regularized, generation::RaceModel::manual);
    checkNear (enabled(), 3, 0, "Controls after leaving manual RACE");
    lacks (Access::itdSetup (*page.main).getTooltip(), "수동", "Old reason");
}

bool asksForUpdate (Page& page)
{ return page.main->getSessionStatus().needsUpdate; }

void roomCorrectionNoticeSurvives()
{
    Page page;
    page.designed();
    const auto settle = [&] { check (waitFor ([&] { return ! Access::busy (*page.main); }), "Design did not finish"); };
    check (! asksForUpdate (page), "Notice before any change");
    page.main->notifyRoomCorrectionPlantChanged();
    check (asksForUpdate (page), "Notice after a new room correction");
    page.main->setSharedSource (true);
    settle();
    check (! asksForUpdate (page), "The shared source does not depend on the room");
    page.main->setSharedSource (false);
    settle();
    check (asksForUpdate (page), "Switching the source removed the notice");
    page.measured (brir (0.3f));
    check (! asksForUpdate (page), "A new measurement must clear the notice");

    // The correction can also change while the shared source is selected.
    page.main->setSharedSource (true);
    settle();
    page.main->notifyRoomCorrectionPlantChanged();
    page.main->setSharedSource (false);
    settle();
    check (asksForUpdate (page), "A change during shared playback was forgotten");

    // Measuring while the shared source is selected counts as well.
    page.main->setSharedSource (true);
    settle();
    page.measured (brir (0.25f));
    page.main->setSharedSource (false);
    settle();
    check (! asksForUpdate (page), "The notice stayed after a new measurement");
}

void roomCorrectionPerMeasurement()
{
    Page page;
    auto& main = *page.main;
    page.designed();
    Access::measureBank (main, std::make_shared<HeadTrackedBrirBundle> (bundle()));
    const auto select = [&] (int mode)
    {
        Access::mode (main).setSelectedId (mode, juce::sendNotificationSync);
        check (waitFor ([&] { return mode == xtc_mode::measuredHeadTracking
            ? Access::bankReady (main) : ! Access::busy (main) && Access::filters (main) != nullptr; }),
            "Measurement switch: " + Access::status (main).toStdString());
    };
    main.notifyRoomCorrectionPlantChanged();
    page.measured (brir (.2f));
    check (! asksForUpdate (page), "Static BRIR still stale after replacement");
    select (xtc_mode::measuredHeadTracking);
    check (asksForUpdate (page), "Static replacement cleared the old tracking bank warning");
    main.notifyRoomCorrectionPlantChanged();
    Access::measureBank (main, std::make_shared<HeadTrackedBrirBundle> (bundle ("fresh")));
    check (waitFor ([&] { return Access::bankReady (main); }), "New bank did not install");
    check (! asksForUpdate (page), "Tracking bank still stale after replacement");
    select (xtc_mode::personalizedStatic);
    check (asksForUpdate (page), "Tracking replacement cleared the old static BRIR warning");
}

void roomChangeDuringCacheLoads()
{
    Page page;
    auto& main = *page.main;
    page.designed();
    const auto first = main.getMeasurement();
    saveBrir (page, brir (0.23f));
    saveBundle (page, bundle());

    // Neither completion can run on the message thread until we pump it.
    Access::startCacheLoads (main);
    main.notifyRoomCorrectionPlantChanged();
    check (asksForUpdate (page), "Missing warning during the static load");
    check (waitFor ([&] { return main.getMeasurement() != first && main.getProjectTrackingMeasurement()
                                && ! Access::busy (main); }), "Pre-change files did not arrive");
    check (asksForUpdate (page), "A late BRIR and its redesign cleared the room warning");

    // There was no previous bundle when the room changed.
    Access::mode (main).setSelectedId (xtc_mode::measuredHeadTracking, juce::sendNotificationSync);
    check (waitFor ([&] { return Access::bankReady (main); }), "Late bundle was not designed");
    check (asksForUpdate (page), "A late first bundle was mistaken for a new measurement");
    const auto old = main.getProjectTrackingMeasurement();
    saveBundle (page, bundle ("after room change"));
    Access::startCacheLoads (main);
    check (waitFor ([&] { return main.getProjectTrackingMeasurement() != old && Access::bankReady (main); }),
           "Post-change bundle was not installed");
    check (! asksForUpdate (page), "A post-change bundle did not clear the warning");
}

void roomChangeBeforeFirstCachePoll()
{
    Page page;
    auto& main = *page.main;
    page.designed();
    const auto first = main.getMeasurement();
    // No message pump between publication, the room change and the first poll.
    saveBrir (page, brir (0.21f));
    saveBundle (page, bundle());
    main.notifyRoomCorrectionPlantChanged();
    Access::startCacheLoads (main);
    check (waitFor ([&] { return main.getMeasurement() != first && main.getProjectTrackingMeasurement()
                                && ! Access::busy (main); }), "Unpolled pre-change files did not arrive");
    check (asksForUpdate (page), "First poll assigned the old BRIR to the new room");
    Access::mode (main).setSelectedId (xtc_mode::measuredHeadTracking, juce::sendNotificationSync);
    check (waitFor ([&] { return Access::bankReady (main); }), "Unpolled bundle was not designed");
    check (asksForUpdate (page), "First poll assigned the old tracking bank to the new room");
}

void roomChangeBetweenCacheWrites()
{
    Page page;
    auto& main = *page.main;
    page.designed();
    const auto first = main.getMeasurement();
    saveBrir (page, brir (0.21f));
    saveBundle (page, bundle());
    const auto file = page.store->getBrirCacheFile();
    const juce::Time sameTime (1700000000000LL);
    check (file.setLastModificationTime (sameTime), "Could not set the original timestamp");
    const auto size = file.getSize();
    const auto timestamp = file.getLastModificationTime();
    main.notifyRoomCorrectionPlantChanged();
    main.notifyRoomCorrectionPlantChanged();
    saveBrir (page, brir (0.27f));
    check (file.setLastModificationTime (sameTime), "Could not preserve the timestamp");
    check (file.getSize() == size && file.getLastModificationTime() == timestamp, "Cache metadata did not match");
    Access::startCacheLoads (main);
    check (waitFor ([&] { return main.getMeasurement() != first && main.getProjectTrackingMeasurement()
                                && ! Access::busy (main); }), "Replacement files did not arrive");
    check (! asksForUpdate (page), "A same-size replacement was aged with the old BRIR");
    Access::mode (main).setSelectedId (xtc_mode::measuredHeadTracking, juce::sendNotificationSync);
    check (waitFor ([&] { return Access::bankReady (main); }), "Unchanged bank was not designed");
    check (asksForUpdate (page), "A fresh BRIR made the unchanged bank current");
}

void textsNameVisibleControls()
{
    Page page;
    contains (Access::summary (*page.main), "BRIR WAV 가져오기", "Empty source report");
    contains (Access::summary (*page.main), "프로세서 입력·머리 추적", "Empty source report");
    Access::mode (*page.main).setSelectedId (xtc_mode::measuredHeadTracking, juce::sendNotificationSync);
    contains (Access::summary (*page.main), "BRIR 묶음 가져오기", "Empty tracking report");
    contains (Access::summary (*page.main), "프로세서 입력·머리 추적", "Empty tracking report");
    for (const int mode : { xtc_mode::personalizedStatic, xtc_mode::measuredHeadTracking, xtc_mode::sharedHeadTracking, xtc_mode::sharedDummyStatic })
    {
        Access::mode (*page.main).setSelectedId (mode, juce::sendNotificationSync);
        const auto text = Access::summary (*page.main) + Access::status (*page.main) + Access::trackingStatus (*page.main);
        for (const auto* wrong : { "Spatial Processing", "Load 4ch BRIR", "Preferences >", "Process tab", "Playback >", "Personal-", "Shared-" })
            lacks (text, wrong, "Mode " + std::to_string (mode));
    }
}

void waitsForABusyRenderer()
{
    for (const bool deviceChanges : { false, true })
    {
        Page page;
        EngineAccess::holdRenderer (*page.engine, true);
        Access::measure (*page.main, brir());
        const auto generation = Access::generation (*page.main);
        const bool waiting = waitFor ([&] { return Access::pendingInstall (*page.main) || Access::generation (*page.main) != generation; });
        check (waiting && Access::generation (*page.main) == generation, "A finished filter was thrown away while the renderer was busy");
        lacks (Access::status (*page.main), "device changed", "Page while the renderer is busy");
        lacks (Access::status (*page.main), "장치가 바뀌", "Page while the renderer is busy");
        if (deviceChanges) EngineAccess::changeDeviceGeometry (*page.engine);
        EngineAccess::holdRenderer (*page.engine, false);
        check (waitFor ([&] { return ! Access::busy (*page.main); }), "The filter was not installed afterwards");
        check (Access::filters (*page.main) != nullptr && page.engine->hasActiveFilters(), "The filter was not installed afterwards");
        checkNear (Access::generation (*page.main), generation + (deviceChanges ? 1 : 0), 0, "Designs needed");
    }
}

void bankWaitsForABusyRenderer()
{
    // With a scene playing, the old retry was never reached and the new bank stayed uninstalled.
    Page page;
    page.designed();
    page.playStereo (false);
    Access::mode (*page.main).setSelectedId (xtc_mode::measuredHeadTracking, juce::sendNotificationSync);
    EngineAccess::holdRenderer (*page.engine, true);
    saveBundle (page, bundle());
    check (waitFor ([&] { return page.main->getSessionStatus().generatedTrackingCells == 5; }), "No bank was designed");
    pump (300);
    const auto generation = Access::generation (*page.main);
    check (! Access::bankReady (*page.main) && Access::filters (*page.main) == nullptr, "The renderer was not busy");
    lacks (Access::status (*page.main), "장치가 바뀌", "Page while the renderer is busy");
    EngineAccess::holdRenderer (*page.engine, false);
    check (waitFor ([&] { return Access::bankReady (*page.main); }, 8000), "The bank was never installed");
    checkNear (Access::generation (*page.main), generation, 0, "Designs needed");
    check (Access::filters (*page.main) != nullptr && page.engine->hasActiveFilters(), "The bank was never installed");
    check (! Access::bypassRestorePending (*page.main), "The output protection stayed on");
    contains (Access::status (*page.main), "적용했습니다", "Page after the installation");
}

void exportWorksAgain()
{
    Page page;
    int saved = 0;
    const auto save = [&] (const juce::File&) { ++saved; };
    Access::answerExport (*page.main, {}, save);
    check (waitFor ([&] { return ! Access::exportBlocked (*page.main); }, 4000), "A cancelled export blocks the next one");
    checkNear (saved, 0, 0, "Files after cancelling");
    Access::answerExport (*page.main, page.folder.path.getChildFile ("a.wav"), save);
    check (waitFor ([&] { return ! Access::exportBlocked (*page.main); }, 4000), "A finished export blocks the next one");
    checkNear (saved, 1, 0, "Files after saving");
}

void failureNamesACause()
{
    Page page;
    page.measured (brir (0.4f, 44100));
    const auto text = Access::status (*page.main);
    contains (text, "생성하지 못했습니다", "Failed design");
    contains (text, "48000", "Failed design");
}

void closedEditorIsExplained()
{
    Page page;
    page.designed();
    juce::Component shell;
    shell.setSize (900, 700);
    ui::InlineFeatureHost host (shell);
    shell.addChildComponent (host);
    page.main->resolveInlineFeatureHost = [&] { return &host; };
    const auto before = Access::status (*page.main);
    Access::itdSetup (*page.main).onClick();
    check (host.active(), "The editor did not open");
    pump (200);
    check (host.active(), "The editor closed by itself");
    host.requestCloseForNavigation();
    pump (300);
    check (! host.active(), "The editor did not close");
    checkText (Access::status (*page.main), before, "Closing the editor by hand needs no message");

    Access::itdSetup (*page.main).onClick();
    check (host.active(), "The editor did not open again");
    Access::changeInputs (*page.main);
    check (waitFor ([&] { return ! host.active(); }), "An outdated editor stayed open");
    contains (Access::status (*page.main), "다시 여세요", "Reason for the closed editor");
    page.main->resolveInlineFeatureHost = {};
}

void trackingHintNamesThePlaybackMode()
{
    Page page;
    auto& hint = page.label ("xtc.trackingHint");
    check (! hint.isVisible(), "Fixed XTC needs no tracking hint");
    Access::mode (*page.main).setSelectedId (xtc_mode::measuredHeadTracking, juce::sendNotificationSync);
    saveBundle (page, bundle());
    check (waitFor ([&] { return Access::bankReady (*page.main); }), "No five-position bank");
    page.playStereo (true);
    pump (300);
    check (hint.isVisible() && ! hint.getBounds().isEmpty(), "Hint in tracking mode");
    contains (hint.getText(), "스테레오 XTC", "Hint names the current playback mode");
    contains (hint.getText(), "모델 BRIR + 회전 머리 추적", "Hint names the mode that follows the head");
    page.playStereo (false);
    pump (300);
    contains (hint.getText(), "XTC를 쓰지 않", "Hint with plain stereo");
}

void playbackLineTellsTheTruth()
{
    Page page;
    auto& line = page.label ("xtc.playbackState");
    page.designed();
    pump (300);
    contains (line.getText(), "쓰지 않", "Before XTC playback");
    page.playStereo (true);
    pump (300);
    contains (line.getText(), "재생에 사용 중", "While XTC plays");
    Access::clear (*page.main).onClick();
    pump (300);
    contains (line.getText(), "음소거", "After clearing");
    page.playStereo (false);
    pump (300);
    contains (line.getText(), "쓰지 않", "After choosing plain stereo");
    lacks (Access::status (*page.main), "음소거", "After choosing plain stereo");
}

void storedPresetsSurviveAnExit()
{
    // The second entry comes from a version with a generator that this one cannot read.
    const juce::String stored = R"([{"name":"mine","version":3},{"name":"newer","version":99,"generator":{"schema":"unknown","kind":"future"}}])";
    juce::ApplicationProperties* settings = nullptr;
    Page page (true, [&] (AppStateStore&, juce::ApplicationProperties& p)
    {
        settings = &p;
        p.getUserSettings()->setValue ("xtcPresets", stored);
    });
    page.main.reset();
    checkText (settings->getUserSettings()->getValue ("xtcPresets"), stored, "Stored presets after an exit");
}

constexpr int saveChanges = 1, discardChanges = 2;

// The real project controller next to the page, with the answers of its question.
struct Document
{
    explicit Document (Page& p)
        : page (p), routing (*p.store, *p.engine), session (*p.store, *p.engine), ui (p.folder.path),
          control (*p.store, *p.engine, routing, *p.main, session, workspace, ui)
    {
        answer (discardChanges);
        check (settle(), "The project controller is not idle at the start");
    }
    void answer (int choice) { ProjectPromptTestAccess::choose (ui, choice); }
    bool settle (double maximumMilliseconds = defaultWaitMs)
    {
        return waitFor ([this] { page.play (16); return ! control.isBusy(); }, maximumMilliseconds);
    }
    juce::File file (const char* name) const { return page.folder.path.getChildFile (name); }
    std::string status() const { return ui.getStatus().toStdString(); }
    void save (const char* name)
    {
        const auto target = file (name);
        control.saveProjectFile (target, target.existsAsFile());
        check (settle() && target.existsAsFile() && ! ui.isModified(), std::string ("Save ") + name + ": " + status());
    }
    persistence::SystemPresetSnapshot read (const char* name) const
    {
        persistence::SystemPresetSnapshot state;
        juce::String error;
        check (persistence::SystemPresetSerializer::load (file (name), file ("assets"), state, error,
                                                          persistence::SystemPresetSerializer::AssetLifetime::staged),
               std::string ("Read ") + name + ": " + error.toStdString());
        return state;
    }

    Page& page;
    std::shared_ptr<measurements::RoomCorrectionWorkspace> workspace = std::make_shared<measurements::RoomCorrectionWorkspace>();
    RoutingComponent routing;
    SpatialSession session;
    ProjectComponent ui;
    ProjectController control;
};

void makeFilters (Page& page, bool tracking)
{
    if (! tracking) return page.designed();
    Access::mode (*page.main).setSelectedId (xtc_mode::measuredHeadTracking, juce::sendNotificationSync);
    saveBundle (page, bundle());
    check (waitFor ([&] { return Access::bankReady (*page.main); }), "No five-position bank");
}

// The saved filter must be the one of the saved settings, not the one before the edit.
void checkSavedDesign (Document& doc, const char* name, double window, bool tracking, const std::string& what)
{
    const auto state = doc.read (name);
    checkNear ((double) state.xtc.artifacts.size(), tracking ? 5 : 1, 0, what + ": saved filters");
    const auto presets = state.xtc.settings.getProperty ("presets", {});
    checkNear ((double) presets[0].getProperty ("designTimeWindowMs", -1), window, 1e-9, what + ": saved time window");
    const auto installed = Access::filters (*doc.page.main);
    check (installed != nullptr && state.xtc.artifacts[tracking ? 2u : 0u].filters.impulseResponses == installed->impulseResponses,
           what + ": the saved filter is not the installed one");
}

// Closing, saving, opening and a new project wait for a running design, whatever its text says.
void projectWaitsForADesign()
{
    for (const bool tracking : { false, true })
    {
        const std::string mode = tracking ? "Bank: " : "Fixed filter: ";
        Page page;
        makeFilters (page, tracking);
        Document doc (page);
        doc.save ("a.sparcproject");
        auto& window = Access::timeWindow (*page.main);
        const auto original = window.getValue();
        const auto edit = [&] (double value)
        {
            window.setValue (value, juce::sendNotificationSync);
            check (Access::busy (*page.main), mode + "no design runs after the edit");
        };
        const auto waits = [&] (const std::string& what)
        {
            check (doc.control.isBusy() && doc.ui.cancellationAvailable(), mode + what + " does not wait: " + doc.status());
            lacks (doc.ui.getStatus(), "다시 시도", mode + what + ", text while it waits");
            // A bank design plus serialization and verification of five FIRs can
            // exceed the normal bound under parallel load. Keep other waits unchanged.
            const bool finished = doc.settle (tracking ? 60000 : defaultWaitMs);
            check (finished, mode + what + " did not finish: " + doc.status());
        };

        edit (4.0);
        doc.control.saveProjectFile (doc.file ("a.sparcproject"), true);
        waits ("Save");
        check (! doc.ui.isModified(), mode + "Save: " + doc.status());
        checkSavedDesign (doc, "a.sparcproject", 4.0, tracking, mode + "Save");

        edit (5.0);
        bool closed = false;
        doc.answer (saveChanges);
        doc.control.requestClose ([&] { closed = true; });
        check (! closed, mode + "Closed before the project was saved");
        waits ("Close");
        check (closed && ! doc.ui.isModified(), mode + "Close: " + doc.status());
        checkSavedDesign (doc, "a.sparcproject", 5.0, tracking, mode + "Close");

        edit (6.0);
        doc.answer (discardChanges);
        doc.control.openProjectFile (doc.file ("a.sparcproject"));
        waits ("Open");
        checkNear (window.getValue(), 5.0, 1e-9, mode + "Open: " + doc.status());
        check (! doc.ui.isModified(), mode + "Open: " + doc.status());

        // Save first, then the new project. Both requests survive the wait.
        edit (7.0);
        doc.answer (saveChanges);
        doc.control.newProject();
        waits ("New project after a save");
        const auto presets = doc.read ("a.sparcproject").xtc.settings.getProperty ("presets", {});
        checkNear ((double) presets[0].getProperty ("designTimeWindowMs", -1), 7.0, 1e-9, mode + "Saved before the new project");
        check (doc.ui.getSummary().contains (ko ("제목 없는 프로젝트")), mode + "New project: " + doc.status());
        checkNear (window.getValue(), original, 1e-9, mode + "New project keeps old settings");
        check (Access::filters (*page.main) == nullptr, mode + "New project keeps the old filter");
    }
}

// A filter of other settings is a final refusal: nothing is left waiting, and the reason names the way out.
void outdatedFilterIsRefusedAtOnce()
{
    for (const bool tracking : { false, true })
    {
        const std::string mode = tracking ? "Bank: " : "Fixed filter: ";
        Page page;
        makeFilters (page, tracking);
        Document doc (page);
        doc.save ("a.sparcproject");
        auto& window = Access::timeWindow (*page.main);
        auto& cancel = page.button ("xtc.cancelGenerate");
        const auto refused = [&] (const std::string& what)
        {
            check (! doc.control.isBusy(), mode + what + " still waits");
            contains (doc.ui.getStatus(), "XTC 생성", mode + what);
            check (doc.ui.isModified(), mode + what + ": the change counts as saved");
        };
        window.setValue (4.0, juce::sendNotificationSync);
        cancel.onClick();
        check (waitFor ([&] { return ! Access::busy (*page.main); }), "The cancelled worker did not stop");
        bool closed = false;
        doc.answer (saveChanges);
        doc.control.requestClose ([&] { closed = true; });
        refused ("Close");
        // Cancelled while the request waits: the wait ends with the same refusal.
        window.setValue (6.0, juce::sendNotificationSync);
        doc.control.requestClose ([&] { closed = true; });
        check (doc.control.isBusy(), mode + "Close does not wait: " + doc.status());
        cancel.onClick();
        check (doc.settle(), mode + "Close waits forever after the design was cancelled");
        refused ("Close after cancelling");
        check (! closed, mode + "Closed without saving");
        // The advised way out works, and an old close request does not come back.
        page.button ("xtc.generate").onClick();
        doc.control.saveProjectFile (doc.file ("a.sparcproject"), true);
        check (doc.settle() && ! doc.ui.isModified(), mode + "Save after generating: " + doc.status());
        pump (100);
        check (! closed, mode + "A refused close request came back");
        checkSavedDesign (doc, "a.sparcproject", 6.0, tracking, mode + "Save after generating");
    }
}

// The settings of the outdated filter are discarded with the project, so they block nothing.
void outdatedFilterDoesNotBlockOpening()
{
    for (const bool tracking : { false, true })
        for (const bool fresh : { false, true })
        {
            const std::string what = std::string (tracking ? "Bank, " : "Fixed filter, ") + (fresh ? "new project" : "open");
            Page page;
            makeFilters (page, tracking);
            Document doc (page);
            doc.save ("a.sparcproject");
            auto& window = Access::timeWindow (*page.main);
            const auto original = window.getValue();
            window.setValue (4.0, juce::sendNotificationSync);
            page.button ("xtc.cancelGenerate").onClick();
            check (waitFor ([&] { return ! Access::busy (*page.main); }), "The cancelled worker did not stop");
            fresh ? doc.control.newProject() : doc.control.openProjectFile (doc.file ("a.sparcproject"));
            check (doc.control.isBusy() && doc.settle(), what + " is refused: " + doc.status());
            checkNear (window.getValue(), original, 1e-9, what + ": " + doc.status());
            check (! page.main->getSessionStatus().needsUpdate, what + ": the opened filter counts as outdated");
            check ((Access::filters (*page.main) == nullptr) == fresh, what + ": installed filter");
        }
}

// The spatial page applies its controls once after a project opens. A new project must already hold those values.
void newProjectStaysClean()
{
    Page page;
    Document doc (page);
    doc.control.newProject();
    check (doc.settle() && ! doc.ui.isModified(), doc.status());
    const auto project = doc.session.configuration();
    auto edited = project;
    spatial::SpatialRendererComponent renderer { edited };
    renderer.refreshFromConfiguration();
    spatial::SpatialConfiguration sent;
    renderer.onApplyPreset = [&] (const auto& c) { sent = c; };
    renderer.requestApply();
    sent.enabled = project.enabled; // Playback starts with the first graph.
    check (juce::JSON::toString (spatial::serialise (sent)) == juce::JSON::toString (spatial::serialise (project)),
           "Applying the untouched page changes the new project:\n" + juce::JSON::toString (spatial::serialise (project), true).toStdString()
               + "\n" + juce::JSON::toString (spatial::serialise (sent), true).toStdString());
}

// The copy a project keeps to go back to: always possible once nothing works, and it stays outdated.
void bankCopyForARollback()
{
    for (const bool replaced : { false, true })
    {
        const std::string what = replaced ? "Bank with replaced cells" : "Outdated bank";
        Page page;
        makeFilters (page, true);
        const auto audible = Access::filters (*page.main)->impulseResponses;
        replaced ? Access::replaceSilentBank (*page.main) : Access::makeBankStale (*page.main);
        persistence::SystemPresetXtcState saved;
        juce::String error;
        bool busy = true;
        check (! page.main->captureSystemPresetXtc (saved, error, false, &busy) && ! busy, what + ": the save is not a final refusal");
        contains (error, "XTC 생성", what);
        check (page.main->captureSystemPresetXtc (saved, error, true, &busy) && ! busy, what + ": " + error.toStdString());
        checkNear ((double) saved.artifacts.size(), 5, 0, what + ": filters of the copy");
        restore (page, saved);
        check (Access::filters (*page.main) != nullptr && Access::filters (*page.main)->impulseResponses == audible && page.engine->hasActiveFilters(),
               what + ": another filter plays after going back");
        check (page.main->getSessionStatus().needsUpdate, what + ": counts as current after going back");
        check (! page.main->captureSystemPresetXtc (saved, error, false, &busy) && ! busy, what + ": saved after going back");
    }
    // A current bank goes back as a current one.
    Page page;
    makeFilters (page, true);
    persistence::SystemPresetXtcState saved;
    juce::String error;
    check (page.main->captureSystemPresetXtc (saved, error, true), "Current bank: " + error.toStdString());
    restore (page, saved);
    check (Access::bankReady (*page.main) && page.main->captureSystemPresetXtc (saved, error), "Current bank after going back: " + error.toStdString());
}

// A new filter with another delay waits for a click on the page that opening a project locks.
void newDelayDoesNotBlockOpening()
{
    for (const bool tracking : { false, true })
    {
        const std::string what = tracking ? "Bank" : "Fixed filter";
        Page page;
        makeFilters (page, tracking);
        if (tracking)
            Access::awaitBypassForBank (*page.main);
        else
        {
            EngineAccess::holdRenderer (*page.engine, true);
            page.button ("xtc.generate").onClick();
            check (waitFor ([&] { return Access::pendingInstall (*page.main); }), "No waiting filter");
            Access::awaitBypassForFilter (*page.main);
        }
        persistence::SystemPresetXtcState saved;
        juce::String error;
        bool busy = false;
        check (! page.main->captureSystemPresetXtc (saved, error, false, &busy) && busy, what + ": the save does not wait");
        contains (error, "XTC 우회", what + ": what the save waits for");
        check (page.main->captureSystemPresetXtc (saved, error, true, &busy) && ! busy, what + ": " + error.toStdString());
        check ((bool) saved.provenance.getProperty ("designOutdated", false), what + ": the copy counts as current");
        EngineAccess::holdRenderer (*page.engine, false);
    }
}

// Whether a request waits is a result of its own. The text only explains it.
void busyIsNotReadFromTheText()
{
    Page page;
    Document doc (page);
    int refusals = 0;
    bool waits = true;
    doc.control.capturePlaybackOutputs = [&] (persistence::SystemPresetSnapshot&, juce::String& error, bool& busy)
    {
        if (refusals <= 0) return true;
        --refusals;
        busy = waits;
        error = waits ? ko ("출력을 전환하고 있습니다.") : juce::String ("Wait is only a word here.");
        return false;
    };
    const auto request = [&] (const char* what, const std::function<void()>& start, const char* done)
    {
        refusals = 3;
        waits = true;
        start();
        check (doc.control.isBusy(), std::string (what) + " does not wait: " + doc.status());
        contains (doc.ui.getStatus(), "출력을 전환하고 있습니다", std::string (what) + " names no reason");
        check (doc.settle() && refusals == 0, std::string (what) + " did not finish: " + doc.status());
        contains (doc.ui.getStatus(), done, what);
        refusals = 1;
        waits = false;
        start();
        check (! doc.control.isBusy() && refusals == 0, std::string (what) + " waits for a final refusal");
        contains (doc.ui.getStatus(), "Wait is only a word here.", std::string (what) + " hides the refusal");
        refusals = 0;
    };
    const auto file = doc.file ("a.sparcproject");
    request ("Save", [&] { doc.control.saveProjectFile (file, true); }, "저장 완료");
    request ("Open", [&] { doc.control.openProjectFile (file); }, "열기 완료");
    request ("New project", [&] { doc.control.newProject(); }, "새 프로젝트가 준비");

    // Ui/Spatial still names a wait by its first word.
    doc.control.capturePlaybackOutputs = {};
    doc.save ("a.sparcproject");
    doc.session.flushPendingEditorChanges = [&] (juce::String& error)
    {
        if (refusals <= 0) return true;
        --refusals;
        error = waits ? "Wait for the Renderer changes to finish preparing." : "Check the field parameters.";
        return false;
    };
    refusals = 3;
    waits = true;
    doc.control.saveProjectFile (file, true);
    check (doc.control.isBusy() && ! doc.ui.getStatus().contains ("Wait"), "Renderer change: " + doc.status());
    check (doc.settle() && refusals == 0, "Renderer change: " + doc.status());
    contains (doc.ui.getStatus(), "저장 완료", "Renderer change");
    refusals = 1;
    waits = false;
    doc.control.saveProjectFile (file, true);
    check (! doc.control.isBusy(), "Renderer error waits");
    contains (doc.ui.getStatus(), "Check the field parameters.", "Renderer error");

    // The way out of a wait: the button names what it stops, and an old close request stays stopped.
    refusals = 1000000;
    waits = true;
    bool closed = false;
    doc.answer (saveChanges);
    doc.workspace->setMeasurementInputIdentity ("another microphone");
    doc.control.requestClose ([&] { closed = true; });
    check (doc.control.isBusy() && doc.ui.cancellationAvailable(), "A waiting save cannot be stopped");
    checkText (doc.ui.cancellationCaption(), ko ("저장 취소"), "Button while a save waits");
    doc.ui.cancelOperation();
    refusals = 0;
    check (! doc.control.isBusy() && ! closed && doc.ui.isModified(), "Stopping the waiting save");
    doc.save ("a.sparcproject");
    pump (50);
    check (! closed, "A stopped close request came back");
}

void outputTransitionIsBusy()
{
    Page page;
    page.playStereo (false);
    Document doc (page);
    persistence::SystemPresetSnapshot state;
    juce::String error;
    bool busy = true;
    PlaybackOutputController outputs (*page.store, *page.engine, doc.routing, doc.session, doc.workspace);
    state.routing = page.engine->getRoutingState();
    check (outputs.captureProject (state, error, &busy) && ! busy, "Settled output: " + error.toStdString());
    // The accepted scene still plays the outputs before this change, and no earlier routing was kept.
    auto routing = page.engine->getRoutingState();
    std::swap (routing.outputChannels[0].speakerPosition, routing.outputChannels[1].speakerPosition);
    check (page.engine->setRoutingState (routing, error), "Swapped outputs: " + error.toStdString());
    PlaybackOutputController late (*page.store, *page.engine, doc.routing, doc.session, doc.workspace);
    state.routing = page.engine->getRoutingState();
    check (! late.captureProject (state, error, &busy) && busy, "A transition is not reported as busy: " + error.toStdString());
    check (error.isNotEmpty(), "A transition without a reason");
}

const Suite suite { "xtcpage", {
    { "F1-measurement", newMeasurementAfterProjectOpen },
    { "F1-bundle", newBundleAfterProjectOpen },
    { "F1-older-files", olderFilesStayIgnored },
    { "F2-clear", clearSaysMuted },
    { "F2-plain-stereo", clearWithoutXtcKeepsSound },
    { "F2-missing-source", missingSourceSaysMuted },
    { "F2-unsupported", oldFilterNeedsNoGenerator },
    { "F3-card", cardAgreesWithTheSound },
    { "scene-prewarm", replaceWhileSceneWarms },
    { "F4-tracking", trackedXtcFollowsTheHead },
    { "tracking-split-partition", trackedCellChangesWithinPartition },
    { "F5-audible", audibleXtcIsNotCalledBypassed },
    { "F5-button", deadBypassButtonIsHidden },
    { "F6-generate", generatesAgain },
    { "F7-export", exportWorksAgain },
    { "F8-source-report", sourceReportIsCurrent },
    { "F9-manual-race", manualRaceDisablesUnusedControls },
    { "F10-room-notice", roomCorrectionNoticeSurvives },
    { "room-per-measurement", roomCorrectionPerMeasurement },
    { "room-cache-race", roomChangeDuringCacheLoads },
    { "room-cache-first-poll", roomChangeBeforeFirstCachePoll },
    { "room-cache-replace", roomChangeBetweenCacheWrites },
    { "F11-texts", textsNameVisibleControls },
    { "F11-busy", waitsForABusyRenderer },
    { "F11-busy-bank", bankWaitsForABusyRenderer },
    { "F11-cause", failureNamesACause },
    { "I1-line", playbackLineTellsTheTruth },
    { "I3-cancel", cancelKeepsTheFilter },
    { "I3-cancel-bank", cancelKeepsACurrentBank },
    { "I3-cancel-edit", cancelAfterAnEditIsOutdated },
    { "P1-wait", projectWaitsForADesign },
    { "P1-outdated-save", outdatedFilterIsRefusedAtOnce },
    { "P1-busy-flag", busyIsNotReadFromTheText },
    { "P1-output-busy", outputTransitionIsBusy },
    { "P2-outdated-open", outdatedFilterDoesNotBlockOpening },
    { "P2-bank-copy", bankCopyForARollback },
    { "new-project-clean", newProjectStaysClean },
    { "P2-new-delay", newDelayDoesNotBlockOpening },
    { "F1-saved-bank", savedBankSurvivesAnUnrelatedBrir },
    { "I6-editor", closedEditorIsExplained },
    { "I7-hint", trackingHintNamesThePlaybackMode },
    { "I8-presets", storedPresetsSurviveAnExit },
} };
}
