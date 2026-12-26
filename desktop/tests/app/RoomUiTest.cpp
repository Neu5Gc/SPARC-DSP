// SPDX-License-Identifier: AGPL-3.0-only
#include "AppTest.h"
#include "Audio/Engine/AudioEngine.h"
#include "Measurements/CorrectionFilterExporter.h"
#include "Persistence/AppStateStore.h"
#include "Persistence/SystemPresetSerializer.h"
#include "Ui/Routing/RoutingComponent.h"
#include "Ui/RoomCorrection/FilterDesignComponent.h"
#include "Ui/RoomCorrection/StagedRoomCorrectionComponent.h"
#include "Ui/RoomCorrection/SpeakerLayoutComponent.h"
#include "Ui/RoomCorrection/HeadphoneWornMeasurementComponent.h"
#include "Ui/RoomCorrection/DeviceResponsePage.h"
#include "Routing/CorrectionEq.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <functional>
#include <stdexcept>
#include <utility>
#include <vector>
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

// Defined in AppTestMain.cpp.
namespace sparc::test
{
void passTime (double milliseconds);
bool passTimeUntil (const std::function<bool()>& done, double limitMs, const std::function<void()>& between);
}

namespace xtc
{
using namespace sparc::test;
using namespace measurements;

struct RoomUiEngineTestAccess
{
    static RoutingState& route (AudioEngine& engine) { return engine.routingState; }
    static juce::String& response (AudioEngine& engine) { return engine.physicalResponseIdentity; }
    static spatial::SpatialConfiguration& scene (AudioEngine& engine)
    {
        engine.spatialEnabled = true;
        engine.spatialGraph = std::make_shared<spatial::SpatialGraph>();
        auto& d = const_cast<spatial::SpatialGraphDesign&> (engine.spatialGraph->design());
        d.sceneGraph = true;
        return d.configuration;
    }
};

struct RcDirectPredictionUiTestAccess
{
    static void observe (RoomCorrectionStageSession& s) { s.changeListenerCallback (nullptr); }
    static void deferChanges (RoomCorrectionStageSession& s)
    {
        s.workspace->removeChangeListener (&s);
        s.routing.removeChangeListener (&s);
        s.engine.removeChangeListener (&s);
    }
    static juce::String label (StagedRoomCorrectionComponent& c) { c.refresh(); return c.statusLabel.getText(); }
    static void band (StagedRoomCorrectionComponent& c)
    {
        c.refresh();
        c.session->subRecipeReady = true;
        c.frequency.setValue (90, juce::sendNotificationSync);
        check (c.session->subRecipeReady, "Cutoff discarded integration");
        c.low.setValue (55, juce::sendNotificationSync);
        check (!c.session->subRecipeReady, "Shared band retained stale SUB recipe");
    }
    static void ready (RoomCorrectionStageSession& s)
    {
        s.crossoverRecipeReady = true;
        s.saveRecipe();
    }
    /** The first saved stamps were this live signature, which contains asset paths. */
    static juce::String pathStamp (RoomCorrectionStageSession& s) { return s.lastRoutingSignature; }
    static void live (RoomCorrectionStageSession& s, RoomCorrectionStageResult value)
    {
        s.crossover = std::make_shared<RoomCorrectionStageResult> (std::move (value));
        s.crossoverSignature = s.lastRoutingSignature;
        observe (s);
    }
};

namespace
{
void pump()
{
   #if JUCE_MAC
    CFRunLoopRunInMode (kCFRunLoopDefaultMode, 0.002, true);
   #elif JUCE_WINDOWS
    MSG message;
    while (PeekMessage (&message, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage (&message); DispatchMessage (&message); }
   #endif
    juce::Thread::sleep (1);
}
}

struct RcStartupRoleTestAccess
{
    static void conflict (SpeakerLayoutComponent& page)
    {
        page.setSize (800, 900);
        page.speakerCountBox.setSelectedId (3, juce::sendNotificationSync);
        page.baselineTopology = "old device";
        page.refreshFromRouting (false);
        check (page.externalChange && page.reloadButton.isVisible() && !page.reloadButton.getBounds().isEmpty()
               && page.reloadButton.onClick, "Conflicting draft has no usable reload action");
        page.reloadButton.onClick();
        check (!page.externalChange && page.draft == page.baseline, "Reload did not recover");
    }
};

struct FilterDesignComponentTestAccess
{
    static void empty (FilterDesignComponent& c)
    {
        check (!c.maximumBoostSlider.isEnabled() && !c.correctionLowSlider.isEnabled()
               && !c.delaySearchSlider.isEnabled() && !c.suggestButton.isEnabled(), "Empty editor accepts phantom adjustments");
        checkNear (c.maximumBoostSlider.getValue(), 3, .01, "Default technical boost");
        checkNear (c.correctionHighSlider.getValue(), 200, .01, "Default technical upper edge");
    }
    static void korean (FilterDesignComponent& c)
    {
        check (c.applyButton.getButtonText().contains (juce::String::fromUTF8 ("적용"))
               && c.statusLabel.getText().contains (juce::String::fromUTF8 ("측정")), "English actions or empty status");
    }
    static void range (FilterDesignComponent& c)
    {
        c.activePreviewGeneration = ++*c.previewGeneration;
        c.delaySearchSlider.setValue (40, juce::sendNotificationSync);
        check (c.activePreviewGeneration != c.previewGeneration->load(), "Old job can publish during debounce");
    }
    static void trim (FilterDesignComponent& c)
    {
        check (c.applyButton.isEnabled(), "Initial valid preview unavailable");
        RoomUiEngineTestAccess::route (c.audioEngine).outputChannels.front().dsp.gainDb = -20;
        c.refreshMetadataFromWorkspace();
        check (!c.applyButton.isEnabled(), "Edit to -20 dB would be overwritten");
    }
    static void feedback (FilterDesignComponent& c)
    {
        c.applyPreviews();
        const auto file = pendingRoomCorrectionRequestFile (c.appStateStore.getSharedFilterDirectory());
        RoomCorrectionApplyRequest request;
        juce::String error;
        check (readRoomCorrectionApplyRequest (file, request, error), "Apply did not queue: " + error.toStdString());
        c.workspace->completeApply ("other");
        c.changeListenerCallback (nullptr);
        check (!c.statusLabel.getText().contains (juce::String::fromUTF8 ("적용했습니다")), "Wrong ID acknowledged");
        // Installing the set writes its delays into the live routing.
        auto& output = RoomUiEngineTestAccess::route (c.audioEngine).outputChannels.front();
        output.dsp.delayMs = 1;
        c.workspace->completeApply (request.requestId);
        c.changeListenerCallback (nullptr);
        check (c.statusLabel.getText().contains (juce::String::fromUTF8 ("적용했습니다")), "Runtime confirmed but page still pending");
        c.refreshMetadataFromWorkspace();
        check (c.applyButton.isEnabled() && ! c.statusLabel.getText().contains (juce::String::fromUTF8 ("바뀌었습니다")),
               "Own installation reported as a foreign change: " + c.statusLabel.getText().toStdString());
        output.dsp.gainDb = -1;
        c.refreshMetadataFromWorkspace();
        check (! c.applyButton.isEnabled(), "Later trim still applicable");
    }
    static void rejected (FilterDesignComponent& c)
    {
        c.routing.adoptSystemPresetRouting();
        c.applyPreviews();
        check (c.feedback.pending() && ! c.applyButton.isEnabled(), "Apply can be repeated while it is pending");
        RoomUiEngineTestAccess::route (c.audioEngine).outputChannels.front().dsp.gainDb = -1;
        passTimeUntil ([&] { return ! c.feedback.pending(); }, 60000, {});
        check (! c.feedback.pending() && c.statusLabel.getText().contains (juce::String::fromUTF8 ("적용 실패")),
               "Rejection never shown: " + c.statusLabel.getText().toStdString());
        c.refreshMetadataFromWorkspace();
        check (c.statusLabel.getText().contains (juce::String::fromUTF8 ("적용 실패")), "Rejection disappeared");
    }
    static void reject (FilterDesignComponent& c)
    {
        check (!c.applyButton.isEnabled(), "Unqualified worn response could be applied");
    }
    static void worn (FilterDesignComponent& c)
    {
        check (c.applyButton.isEnabled(), "Selected SUB ear rejected: " + c.statusLabel.getText().toStdString());
    }
    static void design (FilterDesignComponent& c, bool recommend) { designAll ({ &c }, recommend); }
    // Pages of different desks share nothing, so their workers can compute side by side.
    static void designAll (const std::vector<FilterDesignComponent*>& pages, bool recommend)
    {
        for (auto* c : pages) c->launchSystemDesign (recommend);
        const auto idle = [&] { return std::none_of (pages.begin(), pages.end(), [] (auto* c) { return c->activePreviewGeneration != 0; }); };
        for (int i = 0; i < 60000 && ! idle(); ++i) pump();
        check (idle(), "Design did not finish");
    }
    static void launch (FilterDesignComponent& c, bool recommend) { c.launchSystemDesign (recommend); }
    static bool designing (FilterDesignComponent& c) { return c.activePreviewGeneration != 0; }
    static void apply (FilterDesignComponent& c) { c.applyPreviews(); }
    static bool applying (FilterDesignComponent& c) { return c.feedback.pending(); }
    static juce::String status (FilterDesignComponent& c) { return c.statusLabel.getText(); }
    static bool canApply (FilterDesignComponent& c) { return c.applyButton.isEnabled(); }
    static void preview (FilterDesignComponent& c)
    {
        c.previewRouting = c.audioEngine.getRoutingState();
        c.systemAlignmentRevision = c.workspace->revision();
        c.refreshFromWorkspace();
    }
};
}

namespace
{
using namespace xtc;
using namespace xtc::measurements;
using namespace sparc::test;
using UI = RcDirectPredictionUiTestAccess;
using Individual = FilterDesignComponentTestAccess;
using Stage = RoomCorrectionStage;

struct Desk
{
    ScopedFolder folder;
    juce::ApplicationProperties properties;
    AppStateStore store { properties, folder.path };
    std::unique_ptr<AudioEngine> audio = std::make_unique<AudioEngine>();
    RoutingState& route = RoomUiEngineTestAccess::route (*audio);
    std::shared_ptr<RoomCorrectionWorkspace> workspace = std::make_shared<RoomCorrectionWorkspace>();
    std::unique_ptr<RoutingComponent> routing;
    std::shared_ptr<RoomCorrectionStageSession> session;

    explicit Desk (int n = 2, bool project = true)
    {
        if (project) store.beginProjectSession();
        routing = std::make_unique<RoutingComponent> (store, *audio);
        route.outputChannels.resize ((size_t) n);
        for (int i = 0; i < n; ++i)
        {
            auto& o = route.outputChannels[(size_t)i];
            o.role = i < 2 ? OutputRole::speaker : OutputRole::lfe;
            o.speakerPosition = i == 0 ? "FL" : i == 1 ? "FR" : "SUB1";
            o.source = i < 2 ? OutputSourceSelect::off : outputSourceForInputChannel (3);
        }

        session = std::make_shared<RoomCorrectionStageSession> (store, workspace, *routing, *audio);
    }

    RoomCorrectionTargetSnapshot topology() const
    {
        RoomCorrectionTargetSnapshot t;
        t.outputChannelCount = (int) route.outputChannels.size();
        for (const auto& o : route.outputChannels) t.outputRoles.push_back (o.role);
        t.sampleRate = 48000;
        t.topologyIdentifier = audio->getOutputTopologyIdentifier();
        return t;
    }
    MeasurementPath path (int i) const
    {
        MeasurementPath p;
        p.key = { { MeasurementTargetDomain::hardwareOutput, i }, MeasurementReceiverRole::omnidirectionalMicrophone };
        p.outputRole = route.outputChannels.at ((size_t)i).role;
        p.playbackOutputChannel = p.routingOutputIndex = i;
        p.stableLabel = route.outputChannels[(size_t)i].speakerPosition;
        p.physicalMicChannel = 0;
        p.capturedOutputRoles = topology().outputRoles;
        p.capturedOutputChannelCount = topology().outputChannelCount;
        p.capturedTopologyIdentifier = topology().topologyIdentifier;
        p.measurementPositionId = workspace->measurementPositionId();
        p.sampleRate = 48000;
        p.impulseSamples.resize (2048);
        p.validatedDirectPeakSample = 256;
        p.impulseSamples[256] = .25f;
        p.acousticTiming.status = AcousticTimingStatus::valid;
        p.acousticTiming.referenceOutputIndex = 0;
        p.sweepRangeHz = std::array<double,2>{10, 20000};
        return p;
    }
    void add (MeasurementPath p)
    {
        juce::String e;
        check (workspace->replaceTarget (p.key.target, {p}, e), e.toStdString());
        UI::observe (*session);
    }
    FilterDesignComponent page()
    {
        return FilterDesignComponent (store, workspace, { [this] { return topology(); } }, *routing, *audio);
    }
    void preview (FilterDesignComponent& c)
    {
        for (const auto& d : workspace->designEntriesForUi())
        {
            RoomCorrectionDesignPreview v;
            v.sourceRevision = workspace->measurementResults().findPath (d.key)->analysisRevision;
            v.design.valid = true;
            v.design.sampleRate = 48000;
            v.design.impulseResponse = {1};
            workspace->setDesignPreview (d.stableId, v);
        }
        Individual::preview (c);
    }
};

void applyGainAndExpiry()
{
    Desk d (2, false);
    RoomCorrectionApplyRequest request;
    request.sampleRate = 48000;
    request.expectedOutputChannelCount = 1;
    request.expectedOutputRoles = { OutputRole::speaker };
    request.expectedTopologyIdentifier = "test";
    request.requestId = "malformed";
    request.channels.push_back ({ 0, "filter.wav", 0, "test", OutputRole::speaker, false, false, "fl", "FL", 1, 1, -20 });
    const auto file = d.folder.path.getChildFile ("request.json");
    juce::String error;
    check (writeRoomCorrectionApplyRequest (file, request, error), error.toStdString());
    auto json = juce::JSON::parse (file);
    auto* channel = json["channels"][0].getDynamicObject();
    check (channel != nullptr, "Missing channel in test request");
    RoomCorrectionApplyRequest parsed;
    for (const auto& value : { "-20", "-20.25", "0", "null", "true", "false", "\"-20\"", "[]", "{}", "1e999", "NaN", "Infinity", "" })
    {
        channel->setProperty ("gainDb", "test-value");
        if (! *value) channel->removeProperty ("gainDb");
        const auto text = juce::JSON::toString (json).replace ("\"test-value\"", value);
        check (file.replaceWithText (text), "Cannot write gain fixture");
        const bool valid = readRoomCorrectionApplyRequest (file, parsed, error);
        const juce::String token (value);
        check (valid == (token == "-20" || token == "-20.25" || token == "0"), "Gain accepted incorrectly: " + token.toStdString());
        if (valid) checkNear (parsed.channels.front().gainDb, token.getDoubleValue(), 0, "Numeric gain changed");
        else check (parsed.channels.empty() && error.isNotEmpty(), "Failed request retained channels");
    }
    // The consumer cannot report the ID after a parse failure. Exercise the
    // deadline without relying on an actual timer tick or a long sleep.
    room_ui::ApplyFeedback feedback;
    int completions = 0;
    juce::String outcome;
    d.routing->adoptSystemPresetRouting();
    d.routing->noteRoomCorrectionApplyPending (request);
    d.workspace->stageApply (request.requestId, d.workspace->snapshot());
    const auto phase = [&] { return d.routing->getHardwareOutputFirStatus (0).phase; };
    check (phase() == RoomCorrectionApplyPhase::pending, "Request did not enter pending");
    feedback.watch (request, *d.routing, *d.workspace,
        [&] (juce::String message) { ++completions; outcome = message; }, std::chrono::milliseconds (0));
    feedback.refresh (true);
    feedback.refresh (true);
    check (! feedback.pending() && completions == 1 && outcome.contains (juce::String::fromUTF8 ("초과")),
           "Malformed request left the installer waiting");
    d.workspace->completeApply (request.requestId);
    check (d.workspace->appliedRevision().isEmpty() && phase() == RoomCorrectionApplyPhase::rejected,
           "Expired request still pending or accepted late");
    const auto stateFile = roomCorrectionApplyStateFile (d.store.getSharedFilterDirectory());
    RoomCorrectionApplyState saved;
    check (readRoomCorrectionApplyState (stateFile, saved, error)
           && std::any_of (saved.outputs.begin(), saved.outputs.end(), [&] (const auto& output)
           { return output.outputChannel == 0 && output.latestRequestId == request.requestId
                 && output.latestPhase == RoomCorrectionApplyPhase::rejected && output.latestReason.isNotEmpty(); }),
           "Timeout did not persist rejection: " + error.toStdString());

    request.requestId = "older";
    d.routing->noteRoomCorrectionApplyPending (request);
    d.workspace->stageApply (request.requestId, d.workspace->snapshot());
    feedback.watch (request, *d.routing, *d.workspace, [] (juce::String) {}, std::chrono::milliseconds (0));
    request.requestId = "newer";
    d.routing->noteRoomCorrectionApplyPending (request);
    d.workspace->stageApply (request.requestId, d.workspace->snapshot());
    feedback.refresh (true);
    check (phase() == RoomCorrectionApplyPhase::pending, "Old timeout rejected the next request");
    d.workspace->completeApply (request.requestId);
    check (d.workspace->appliedRevision() == request.requestId, "Old timeout discarded the next snapshot");
}

void weightedSubs()
{
    Desk d (5);
    RoomCorrectionStageSettings settings;
    settings.useLegacyDesignConditioning = true;
    settings.crossover.firLength = settings.correction.firLength = 1024;
    settings.alignment.searchRangeMs = 5;
    std::vector<MeasurementPath> paths;
    for (int i = 0; i < 5; ++i)
    {
        auto& output = d.route.outputChannels[(size_t) i];
        if (i >= 2) output.speakerPosition = "SUB" + juce::String (i - 1);
        output.endpoint.bassWeight = 1;
        paths.push_back (d.path (i));
    }
    // The second SUB has two arrivals. Delay alone cannot undo its phase.
    paths[3].impulseSamples[256 + 170] = .22f;
    paths[4].impulseSamples[256] *= -1;
    const auto solve = [&] (float weight, double gain)
    {
        d.route.outputChannels[3].endpoint.bassWeight = weight;
        d.route.outputChannels[3].dsp.gainDb = gain;
        const auto r = designRoomCorrectionSubIntegration (paths, d.route, settings);
        check (r.valid, r.error.toStdString());
        const auto& third = r.outputs[4];
        return std::pair { third.mixDelayMs - r.outputs[2].mixDelayMs, third.inverted };
    };
    // A 0.1 feed and a -20 dB trim give the same relative acoustic sum.
    const auto equal = solve (1, 0), weighted = solve (.1f, 0), trimmed = solve (1, -20);
    check (std::abs (equal.first - trimmed.first) > .05 || equal.second != trimmed.second,
           "SUB fixture did not distinguish the two phase targets");
    checkNear (weighted.first, trimmed.first, .021, "SUB search ignored the front feed");
    check (weighted.second == trimmed.second && weighted.second, "Wrong weighted SUB polarity");
}

void interBinBoost()
{
    constexpr int count = 4096, size = count * 4;
    constexpr double rate = 48000, bin = 1024.5, peak = 3.1036;
    const auto omega = juce::MathConstants<double>::twoPi * bin / size;
    CorrectionDesignResult design;
    design.valid = true;
    design.sampleRate = rate;
    auto& taps = design.impulseResponse;
    for (int i = 0; i < count; ++i) taps.push_back ((float) std::cos (omega * i));
    // Independent direct sum at the off-grid tone, without the production FFT.
    const auto amplitude = [&]
    {
        std::complex<double> sum {};
        for (int i = 0; i < count; ++i) sum += (double) taps[(size_t) i] * std::polar (1., -omega * i);
        return std::abs (sum);
    };
    const auto scale = std::pow (10., peak / 20.) / amplitude();
    for (auto& x : taps) x = (float) (x * scale);
    std::vector<std::complex<float>> time (size), grid (size);
    std::copy (taps.begin(), taps.end(), time.begin());
    juce::dsp::FFT (14).perform (time.data(), grid.data(), false);
    double oldPeak = 0;
    for (int i = 0; i <= size / 2; ++i)
    {
        design.frequenciesHz.push_back (i * rate / size);
        design.filterComplex.emplace_back (grid[(size_t) i]);
        oldPeak = std::max (oldPeak, std::abs (design.filterComplex.back()));
    }
    checkNear (20 * std::log10 (oldPeak), 2.8804, .0001, "Original grid peak");
    const auto direct = 20 * std::log10 (amplitude());
    checkNear (direct, peak, .0001, "Mid-bin reference");
    checkNear (roomCorrectionPeakDb (design, {}), direct, .001, "Inter-bin peak missed");
    checkNear (roomCorrectionHeadroomGainDb (design, {}, 3), 3 - direct, .001, "Insufficient headroom");
    checkNear (roomCorrectionHeadroomGainDb (design, {}, 3.2), 0, 0, "Unnecessary attenuation");
}

void target()
{
    Desk d;
    d.add (d.path (0));
    checkNear (d.session->settings.targetLevelDb, d.workspace->sharedTargetCurve().targetLevelDb, .001, "First measured level");
    d.session->settings.fullRangeTarget.targetLevelDb = -25;
    d.session->settingsChanged (Stage::correction);
    d.add (d.path (1));
    checkNear (d.session->settings.fullRangeTarget.targetLevelDb, -25, 0, "Manual target");
}
void reset()
{
    Desk d;
    d.session->settings.crossover.crossoverFrequencyHz = 137;
    d.session->settingsChanged (Stage::crossover);
    juce::String error;
    check (d.workspace->replaceSnapshot ({}, error), "Empty project");
    UI::observe (*d.session);
    checkNear (d.session->settings.crossover.crossoverFrequencyHz, 80, 0, "Prior project leaked");
}
void recipe()
{
    Desk d;
    UI::ready (*d.session);
    d.route.outputChannels.front().dsp.gainDb = -5;
    UI::observe (*d.session);
    check (!(bool)d.workspace->getStagedWorkflow()["crossoverReady"], "Stale alignment saved as ready");
}
void redirect()
{
    Desk d (3);
    auto& scene = RoomUiEngineTestAccess::scene (*d.audio);
    scene.scene.redirectBass = false;
    d.session->generate (Stage::crossover);
    check (d.session->status.contains ("SUB1"), "Missing accepted bass preflight: " + d.session->status.toStdString());
    scene.scene.redirectBass = true;
    scene.stereoListening = true;
    scene.directPcmSideSurround = true;
    UI::observe (*d.session);
    const auto f = d.session->settings.feeds;
    check (f.mode == RoomCorrectionFeedSettings::Mode::stereo && f.sideFirst, "Stereo and side order");
    checkNear (resolveRoomCorrectionFeeds (d.route, f).outputs[2].frontAverage(), .5, 1.e-8, "Stereo SUB weight");
    UI::ready (*d.session);
    scene.spatialBypassed = true;
    UI::observe (*d.session);
    check (!d.session->crossoverRecipeReady, "Bypass kept obsolete recipe");
}
void topology()
{
    Desk d;
    auto p = d.path (0);
    p.capturedOutputRoles[1] = OutputRole::tr;
    d.add (p);
    d.add (d.path (1));
    d.session->generate (Stage::crossover);
    check (!d.session->busy && d.session->status.contains (juce::String::fromUTF8 ("역할")), "Incompatible roles reached delay job");
    check (d.session->status.startsWith (juce::String::fromUTF8 ("출력 2")), "Wrong output named: " + d.session->status.toStdString());
}
void live()
{
    Desk d;
    d.add (d.path (0));
    d.add (d.path (1));
    auto& s = *d.session;
    s.settings.useLegacyDesignConditioning = true;
    auto cross = designRoomCorrectionCrossover ({d.path (0), d.path (1)}, d.route, s.settings);
    check (cross.valid, cross.error.toStdString());
    d.route.outputChannels[0].dsp.delayMs = .5 / 48;
    UI::live (s, std::move (cross));
    check (s.busy, "Crossover-only half-sample edit skipped prediction worker");
    s.cancel();
}
void gain()
{
    Desk d;
    d.add (d.path (0));
    d.add (d.path (1));
    auto& s = *d.session;
    s.settings.useLegacyDesignConditioning = true;
    auto cross = designRoomCorrectionCrossover ({d.path (0), d.path (1)}, d.route, s.settings);
    check (cross.valid, cross.error.toStdString());
    for (const auto& o : cross.outputs) d.route.outputChannels[(size_t)o.outputIndex].dsp.delayMs = o.mixDelayMs;
    UI::live (s, std::move (cross));
    const auto settle = [&]
    {
        for (int i = 0; i < 20000 && s.busy; ++i) pump();
        check (! s.busy, "Prediction worker did not finish");
    };
    const auto level = [&]
    {
        const auto& f = s.crossover->frequenciesHz;
        const auto at = std::lower_bound (f.begin(), f.end(), 1000.) - f.begin();
        return 20 * std::log10 (std::abs (s.crossover->mainAverage[(size_t)at]));
    };
    settle();
    check (s.isCurrent (Stage::crossover), "Unchanged crossover is outdated");
    const auto before = level();
    d.route.outputChannels[0].dsp.delayMs += 1.e-12; // JSON text of an installed request
    UI::observe (s);
    check (! s.busy && s.isCurrent (Stage::crossover), "Rounded delay restarted the prediction");
    for (int i : {0,1}) d.route.outputChannels[(size_t)i].dsp.gainDb = -6;
    UI::observe (s);
    check (s.crossover != nullptr, "Output gain edit removed the preview");
    check (! s.isCurrent (Stage::crossover), "Outdated crossover may continue");
    settle();
    checkNear (level() - before, -6, .001, "Group preview at the new gain");
    checkNear (s.crossover->outputs.front().userGainDb, -6, 0, "Plot would add the gain twice");
    check (s.status.contains ("generate the stage again"), "No remedy: " + s.status.toStdString());
    for (int i : {0,1}) d.route.outputChannels[(size_t)i].dsp.gainDb = 0;
    UI::observe (s);
    settle();
    check (s.isCurrent (Stage::crossover), "Undone gain edit still blocks");
    checkNear (level() - before, 0, .001, "Restored group preview");
    d.route.outputChannels[0].dsp.peqBands.front() = { true, PeqBandType::bell, 1000, 6, 1 };
    UI::observe (s);
    check (s.crossover == nullptr, "Curves of another EQ remain");
}
void reopen()
{
    Desk d (3);
    auto& scene = RoomUiEngineTestAccess::scene (*d.audio);
    UI::observe (*d.session);
    UI::ready (*d.session);
    const auto saved = d.workspace->snapshot();
    juce::String error;
    const auto open = [&]
    {
        check (d.workspace->replaceSnapshot (saved, error), error.toStdString());
        UI::observe (*d.session);
    };
    // The previous project's scene is still the accepted one while the project opens.
    scene.scene.redirectBass = ! scene.scene.redirectBass;
    open();
    check (! d.session->crossoverRecipeReady, "Recipe of another scene accepted");
    scene.scene.redirectBass = ! scene.scene.redirectBass;
    UI::observe (*d.session);
    check (d.session->crossoverRecipeReady, "Saved crossover lost while the scene was changing");
    // A new measurement in between must invalidate it for good.
    scene.scene.redirectBass = ! scene.scene.redirectBass;
    open();
    d.add (d.path (0));
    scene.scene.redirectBass = ! scene.scene.redirectBass;
    UI::observe (*d.session);
    check (! d.session->crossoverRecipeReady, "Crossover of older measurements accepted");
}
void suggestion()
{
    Desk d;
    bool comparable = false;
    const auto review = [&] { return room_ui::review (*d.workspace, false, &comparable); };
    auto a = d.path (0), b = d.path (1);
    a.sweepRangeHz = b.sweepRangeHz = std::nullopt;
    d.add (a);
    d.add (b);
    check (review().contains (juce::String::fromUTF8 ("기록이 없는")) && comparable, "Older measurements block the first suggestion");
    b.sweepRangeHz = std::array<double,2>{10, 200};
    a.sweepRangeHz = std::array<double,2>{10, 20000};
    d.add (a);
    d.add (b);
    check (review().contains (juce::String::fromUTF8 ("서로 다릅니다")) && ! comparable, "Different sweeps start a suggestion");
    b.sweepRangeHz = a.sweepRangeHz;
    d.add (b);
    check (! review().contains (juce::String::fromUTF8 ("스윕")) && comparable, "Equal sweeps flagged");
}
void worn()
{
    Desk d (3);
    for (int i : {0,1}) d.route.outputChannels[(size_t)i].role = OutputRole::headphone;
    auto p = d.path (2);
    p.key.receiver = MeasurementReceiverRole::leftEar;
    p.headphoneIdentifier = "A";
    p.captureCondition = "headphones-worn";
    p.sweepRangeHz = std::array<double,2>{10,200};
    d.add (p);
    auto c = d.page();
    d.preview (c);
    Individual::worn (c);
    auto other = p;
    other.key.receiver = MeasurementReceiverRole::rightEar;
    other.acousticTiming.referenceOutputIndex = 1;
    juce::String error;
    check (d.workspace->replaceTarget (p.key.target, {p, other}, error), "Two ears");
    d.preview (c);
    Individual::reject (c);
    d.workspace->setDesignIncluded (measurementPathStableId (other.key), false);
    d.preview (c);
    Individual::worn (c);
    p.captureCondition = {};
    d.add (p);
    d.preview (c);
    Individual::reject (c);
}
/** Runs the design job of the page and reads the result without its own prediction. */
struct Correction
{
    Desk d;
    FilterDesignComponent page;
    explicit Correction (int n = 2) : d (n), page (d.page()) {}

    MeasurementPath room (int i, double levelDb) const
    {
        auto p = d.path (i);
        // A direct sound with a few reflections, different for every output.
        p.impulseSamples[(size_t) (331 + 41 * i)] = .075f;
        p.impulseSamples[577] = -.055f;
        p.impulseSamples[(size_t) (1103 + 97 * i)] = .03f;
        for (auto& x : p.impulseSamples) x *= juce::Decibels::decibelsToGain ((float) levelDb);
        return p;
    }
    ChannelDspConfig& dsp (int i) { return d.route.outputChannels[(size_t) i].dsp; }
    const RoomCorrectionDesignPreview& preview (int i) const
    {
        for (const auto& e : d.workspace->designEntriesForUi())
            if (e.key.target.logicalIndex == i && e.included && e.preview) return *e.preview;
        throw std::runtime_error ("No preview for output " + std::to_string (i + 1));
    }
    double targetDb() const { return d.workspace->sharedTargetCurve().targetLevelDb; }
    void target (double levelDb)
    {
        juce::String error;
        auto curve = TargetCurveModel::makeFlat();
        curve.targetLevelDb = levelDb;
        check (d.workspace->setTargetCurve (curve, error), error.toStdString());
        for (const auto& e : std::vector<RoomCorrectionDesignEntry> (d.workspace->designEntriesForUi()))
        {
            auto s = e.settings;
            s.maximumBoostDb = 3; s.correctionLowHz = 20; s.correctionHighHz = 200; s.crossoverType = CrossoverType::off;
            d.workspace->setDesignSettings (e.stableId, s);
        }
    }
    static double toneDb (const std::vector<float>& h, double hz)
    {
        std::complex<double> sum;
        for (size_t n = 0; n < h.size(); ++n) sum += (double) h[n] * std::polar (1., -juce::MathConstants<double>::twoPi * hz * (double) n / 48000);
        return 20 * std::log10 (std::abs (sum));
    }
    double boostDb (int i, double hz)
    {
        return toneDb (preview (i).design.impulseResponse, hz) + 20 * std::log10 (std::abs (correctionEqResponse (dsp (i), hz, 48000)));
    }
    /** Measured response x output EQ x FIR x the gain that would be installed. */
    double levelDb (int i, double hz)
    {
        const auto& entries = d.workspace->designEntriesForUi();
        const auto e = std::find_if (entries.begin(), entries.end(), [&] (const auto& x) { return x.key.target.logicalIndex == i && x.included; });
        return toneDb (d.workspace->measurementResults().findPath (e->key)->impulseSamples, hz) + boostDb (i, hz) + preview (i).appliedGainDb;
    }
    double meanDb (int i, double lo = 30, double hi = 150)
    {
        double sum = 0;
        for (int k = 0; k < 24; ++k) sum += levelDb (i, lo * std::pow (hi / lo, k / 23.));
        return sum / 24;
    }
    double peakDb (int i)
    {
        double peak = -200;
        for (double hz = 20; hz < 20000; hz *= 1.02) peak = std::max (peak, boostDb (i, hz));
        return peak;
    }
    /** What an accepted request writes. The delays and gains return through JSON text. */
    void install()
    {
        for (int i = 0; i < (int) d.route.outputChannels.size(); ++i)
            if (d.route.outputChannels[(size_t) i].role == OutputRole::speaker || d.route.outputChannels[(size_t) i].role == OutputRole::lfe)
            {
                dsp (i).gainDb = juce::String (preview (i).appliedGainDb).getDoubleValue();
                dsp (i).delayMs = juce::String (preview (i).appliedDelayMs).getDoubleValue();
            }
    }
    bool shortMessage() { return Individual::status (page).contains (juce::String::fromUTF8 ("목표보다")); }
};
void canonicalArrival()
{
    for (double samples : { 24., 24.25 })
    {
        Correction c;
        c.d.add (c.room (0, 0));
        auto later = c.room (1, 0);
        later.acousticTiming.relativeDelaySamples = samples;
        later.acousticTiming.relativeDelayMs = (samples + .49) / 48.;
        c.d.add (later);
        c.target (-14);
        Individual::design (c.page, false);
        const auto delay = c.preview (0).appliedDelayMs * 48.;
        checkNear (delay, samples, 1.e-9, "Rounded ms changed the applied delay");
        checkNear (c.preview (1).appliedDelayMs, 0., 1.e-9, "Latest arrival delayed");
        const auto fraction = delay - std::floor (delay);
        const auto gain = std::abs (1. - fraction + std::polar (fraction, -juce::MathConstants<double>::twoPi * 20000 / 48000));
        checkNear (gain, samples == 24. ? 1. : std::sqrt (1. - .75 * std::pow (std::sin (juce::MathConstants<double>::pi * 5 / 12), 2)),
                   1.e-9, "20 kHz interpolation loss");
    }
}
void trimmedSet()
{
    // The user matched a hotter output with its gain. The same sound must reach the same target.
    Correction reference (3);
    for (int i : {0,1,2}) reference.d.add (reference.room (i, 0));
    const double x = 15;
    Correction c (3);
    c.dsp (1).gainDb = -x / 2;
    c.dsp (2).gainDb = -x;
    c.d.add (c.room (0, 0));
    c.d.add (c.room (1, x / 2));
    c.d.add (c.room (2, x));
    Individual::designAll ({ &reference.page, &c.page }, true);
    checkNear (c.targetDb(), reference.targetDb(), .02, "Suggested level with matched trims");
    for (int i : {0,1,2})
    {
        checkNear (c.preview (i).appliedGainDb, std::min (c.dsp (i).gainDb, reference.preview (i).appliedGainDb), .3, "Kept gain");
        for (double hz : { 30., 45., 60., 80., 110., 150. })
            checkNear (c.levelDb (i, hz), reference.levelDb (i, hz), .15,
                       "Output " + std::to_string (i + 1) + " trimmed for " + std::to_string (x) + " dB at " + std::to_string (hz) + " Hz");
    }
    check (! c.shortMessage(), "Reached target reported as missed");
}
void trimmedTarget()
{
    // A target the user chose, one plain preview per gain.
    for (double gain : { 0., -.4, -1.5, -6., -14., 4. })
    {
        Correction c;
        const double rise = std::max (0., -gain); // Room for the compensation without boost.
        c.dsp (1).gainDb = gain;
        c.d.add (c.room (0, 0));
        c.d.add (c.room (1, rise));
        c.target (-14);
        Individual::design (c.page, false);
        const auto name = " with gain " + std::to_string (gain);
        checkNear (c.meanDb (0), -14, .5, "Untrimmed output" + name);
        checkNear (c.meanDb (1), -14, .5, "Trimmed output" + name);
        check (c.preview (1).appliedGainDb <= std::min (0., gain) + 1.e-9, "Gain raised" + name);
        check (c.preview (1).appliedGainDb > std::min (0., gain) - .3, "Gain lowered without need" + name);
        check (! c.shortMessage(), "Reached target reported as missed" + name);
        checkNear (c.preview (1).design.targetDb[100], -14, 1.e-6, "Shown target" + name);
    }
}
void unreachable()
{
    // The trim asks for more than the 3 dB boost limit.
    Correction c;
    c.dsp (1).gainDb = -8;
    c.d.add (c.room (0, 0));
    c.d.add (c.room (1, 0));
    c.target (-13);
    Individual::design (c.page, false);
    checkNear (c.preview (1).appliedGainDb, -8, 1.e-9, "Kept trim");
    check (c.peakDb (1) < 3.2, "FIR above the boost limit: " + std::to_string (c.peakDb (1)));
    check (c.shortMessage() && Individual::status (c.page).contains (juce::String::fromUTF8 ("출력 2")),
           "Missed target not reported: " + Individual::status (c.page).toStdString());
    check (! Individual::status (c.page).contains (juce::String::fromUTF8 ("출력 1의 예측")), "Reached output reported");
    check (Individual::canApply (c.page), "Limited design cannot be applied");
    c.dsp (1).gainDb = -2;
    Individual::design (c.page, false);
    checkNear (c.meanDb (1), c.meanDb (0), .3, "Trim within the limit");
    check (! c.shortMessage(), "Reached target reported as missed");
}
void muted()
{
    // A muted output is reported and does not pull the level of the others down.
    Correction pair, c;
    c.dsp (1).gainDb = -120;
    for (auto* x : { &pair, &c })
        for (int i : {0,1}) x->d.add (x->room (i, 0));
    Individual::designAll ({ &pair.page, &c.page }, true);
    checkNear (c.meanDb (0), pair.meanDb (0), .05, "Level beside a muted output");
    checkNear (c.preview (1).appliedGainDb, -120, 0, "Muted output");
    check (c.shortMessage(), "Muted output not reported");
}
void trimmedWorn()
{
    for (double gain : { 0., -8., 3. })
    {
        Correction c (3);
        for (int i : {0,1}) c.d.route.outputChannels[(size_t)i].role = OutputRole::headphone;
        auto p = c.room (2, 0);
        p.key.receiver = MeasurementReceiverRole::leftEar;
        p.headphoneIdentifier = "A";
        p.captureCondition = "headphones-worn";
        p.sweepRangeHz = std::array<double,2>{10,200};
        c.dsp (2).gainDb = gain;
        c.dsp (2).delayMs = 4;
        c.d.add (p);
        Individual::design (c.page, true);
        const auto name = " with worn gain " + std::to_string (gain);
        checkNear (c.meanDb (2), c.targetDb(), .5, "Worn SUB" + name);
        check (c.preview (2).appliedGainDb <= std::min (0., gain) + 1.e-9, "Gain raised" + name);
        check (! c.shortMessage(), "Suggested an unreachable level" + name);
        check (Individual::canApply (c.page), "Worn design cannot be applied" + name);
    }
}
void repeated()
{
    // Design and apply again and again, with an output EQ that uses the whole boost limit.
    for (bool recommend : { false, true })
    {
        struct Run { double gain; double firstGain = 0, firstLevel = 0; Correction c {}; };
        std::array<Run, 3> runs { Run { 0. }, Run { -2. }, Run { 4. } };
        for (auto& [gain, firstGain, firstLevel, c] : runs)
        {
            c.dsp (1).gainDb = gain;
            c.dsp (1).peqBands.front() = { true, PeqBandType::bell, 90, 6, 1.5 };
            auto narrow = c.room (1, 0);
            c.d.add (c.room (0, 0));
            c.d.add (narrow);
            if (! recommend) c.target (-9);
        }
        for (int round = 0; round < 3; ++round)
        {
            Individual::designAll ({ &runs[0].c.page, &runs[1].c.page, &runs[2].c.page }, recommend);
            for (auto& [gain, firstGain, firstLevel, c] : runs)
            {
                const auto name = std::string (recommend ? " suggested" : " previewed") + " with gain " + std::to_string (gain);
                const auto applied = c.preview (1).appliedGainDb;
                check (c.peakDb (1) + applied < 3.05, "Boost limit" + name + ": " + std::to_string (c.peakDb (1) + applied));
                check (applied <= std::min (0., gain) + 1.e-9, "Gain raised" + name);
                if (round == 0) { firstGain = applied; firstLevel = c.meanDb (1); }
                checkNear (applied, firstGain, .02, "Installed gain in round " + std::to_string (round + 1) + name);
                checkNear (c.meanDb (1), firstLevel, .05, "Level in round " + std::to_string (round + 1) + name);
                c.install();
            }
        }
    }
}
void linkedTarget()
{
    Desk d;
    d.add (d.path (0));
    d.add (d.path (1));
    auto& s = d.session->settings;
    const auto level = [&] (double db) { s.targetLevelDb = db; d.session->settingsChanged (Stage::crossover); };
    const auto full = [&] { return s.fullRangeTarget.targetLevelDb; };
    level (-18.5);
    checkNear (full(), -18.5, 0, "Untouched correction target after a crossover level edit");
    s.targetLevelDb = -7;
    d.session->settingsChanged (Stage::subIntegration); // Level and band can change in one edit.
    checkNear (full(), -7, 0, "Untouched correction target after a SUB edit");
    s.crossover.crossoverFrequencyHz = 95;
    d.session->settingsChanged (Stage::crossover);
    checkNear (full(), -7, 0, "Cutoff edit moved the target");
    s.fullRangeTarget.targetLevelDb = -11;
    d.session->settingsChanged (Stage::correction);
    checkNear (s.targetLevelDb, -7, 0, "Correction edit moved the crossover level");
    level (-20);
    checkNear (full(), -11, 0, "Edited correction target");
    const auto reopen = [&]
    {
        juce::String error;
        check (d.workspace->replaceSnapshot (d.workspace->snapshot(), error), error.toStdString());
        UI::observe (*d.session);
    };
    reopen();
    level (-21);
    checkNear (full(), -11, 0, "Edited correction target after reopening");
    s.fullRangeTarget.targetLevelDb = -21;
    d.session->settingsChanged (Stage::correction);
    reopen();
    level (-16);
    checkNear (full(), -16, 0, "Equal levels after reopening");
}
void movedAssets()
{
    // Every open extracts the assets of a project to a new folder.
    const auto open = [] (juce::String folder, bool ownFormat, std::function<void (Desk&)> edit, bool measured = true)
    {
        Desk d (3);
        auto& fir = d.route.outputChannels[0].speakerCalibration;
        fir.enabled = true;
        fir.convolution.mode = InputConvolutionMode::customFile;
        fir.convolution.filePath = "/assets/system-aaaa/cal.wav";
        d.route.outputChannels[1].trCalibration.convolution = fir.convolution;
        if (measured) for (int i : {0,1,2}) d.add (d.path (i));
        UI::observe (*d.session);
        UI::ready (*d.session);
        auto saved = d.workspace->snapshot();
        check ((bool) saved.stagedWorkflow["crossoverReady"], "Fixture");
        if (! ownFormat) saved.stagedWorkflow.getDynamicObject()->setProperty ("plant", UI::pathStamp (*d.session));
        fir.convolution.filePath = folder + "/cal.wav";
        d.route.outputChannels[1].trCalibration.convolution.filePath = folder + "/cal.wav";
        if (edit) edit (d);
        juce::String error;
        check (d.workspace->replaceSnapshot (saved, error), error.toStdString());
        UI::observe (*d.session);
        return d.session->crossoverRecipeReady;
    };
    const juce::String same = "/assets/system-aaaa", moved = "/assets/system-bbbb";
    for (bool ownFormat : { true, false })
    {
        const std::string name = ownFormat ? "" : " (stamp with paths)";
        check (open (same, ownFormat, {}), "Unchanged project lost its crossover" + name);
        check (open (moved, ownFormat, {}), "New asset folder lost the crossover" + name);
        check (! open (moved, ownFormat, [] (Desk& d) { RoomUiEngineTestAccess::response (*d.audio) = "other FIR"; }),
               "Crossover of another speaker response accepted" + name);
        check (! open (moved, ownFormat, [] (Desk& d) { d.route.outputChannels[2].role = OutputRole::tr; }),
               "Crossover of another output role accepted" + name);
        check (! open (moved, ownFormat, [] (Desk& d) { RoomUiEngineTestAccess::scene (*d.audio).scene.redirectBass = false; }),
               "Crossover of another scene accepted" + name);
    }
    check (! open (moved, true, [] (Desk& d) { d.route.outputChannels[0].dsp.gainDb = -3; }), "Crossover of another gain accepted");
    check (! open (moved, true, [] (Desk& d) { d.route.outputChannels[0].speakerCalibration.gainDb = -3; }), "Crossover of another calibration gain accepted");
    check (! open (moved, false, {}, false), "Unverifiable stamp accepted without measurements");

    // The response identity can arrive after the outputs, for example when the device opens late.
    Desk d (3);
    for (int i : {0,1,2}) d.add (d.path (i));
    UI::ready (*d.session);
    const auto saved = d.workspace->snapshot();
    auto& response = RoomUiEngineTestAccess::response (*d.audio);
    const auto prepared = std::exchange (response, "not ready");
    juce::String error;
    check (d.workspace->replaceSnapshot (saved, error), error.toStdString());
    UI::observe (*d.session);
    check (! d.session->crossoverRecipeReady, "Crossover accepted without its speaker response");
    response = prepared;
    d.session->generate (Stage::correction);
    check (d.session->crossoverRecipeReady && d.session->busy, "Late speaker response lost the crossover: " + d.session->status.toStdString());
    d.session->cancel();
}
struct SilentDevice final : juce::AudioIODevice
{
    SilentDevice() : AudioIODevice ("Silent", "RoomSilent") {}
    ~SilentDevice() override { close(); }
    static juce::StringArray names (int count) { juce::StringArray a; for (int i = 0; i < count; ++i) a.add ("Port " + juce::String (i + 1)); return a; }
    juce::StringArray getOutputChannelNames() override { return names (3); }
    juce::StringArray getInputChannelNames() override { return names (2); }
    juce::Array<double> getAvailableSampleRates() override { return { 48000.0 }; }
    juce::Array<int> getAvailableBufferSizes() override { return { 512 }; }
    int getDefaultBufferSize() override { return 512; }
    juce::String open (const juce::BigInteger&, const juce::BigInteger&, double, int) override { opened = true; return {}; }
    void close() override { stop(); opened = false; }
    bool isOpen() override { return opened; }
    void start (juce::AudioIODeviceCallback* next) override { if (next) next->audioDeviceAboutToStart (this); callback = next; }
    void stop() override { if (auto* old = std::exchange (callback, nullptr)) old->audioDeviceStopped(); }
    bool isPlaying() override { return callback != nullptr; }
    juce::String getLastError() override { return {}; }
    int getCurrentBufferSizeSamples() override { return 512; }
    double getCurrentSampleRate() override { return 48000.0; }
    int getCurrentBitDepth() override { return 32; }
    juce::BigInteger getActiveOutputChannels() const override { juce::BigInteger b; b.setRange (0, 3, true); return b; }
    juce::BigInteger getActiveInputChannels() const override { juce::BigInteger b; b.setRange (0, 2, true); return b; }
    int getOutputLatencyInSamples() override { return 0; }
    int getInputLatencyInSamples() override { return 0; }
    void block()
    {
        std::vector<float> in (512), out (3 * 512);
        const float* inputs[] { in.data(), in.data() };
        float* outputs[] { out.data(), out.data() + 512, out.data() + 1024 };
        if (callback) callback->audioDeviceIOCallbackWithContext (inputs, 2, outputs, 3, 512, {});
    }
    bool opened = false;
    juce::AudioIODeviceCallback* callback = nullptr;
};
struct SilentType final : juce::AudioIODeviceType
{
    SilentType() : AudioIODeviceType ("RoomSilent") {}
    void scanForDevices() override {}
    juce::StringArray getDeviceNames (bool) const override { return { "Silent" }; }
    int getDefaultDeviceIndex (bool) const override { return 0; }
    int getIndexOfDevice (juce::AudioIODevice* d, bool) const override { return d ? 0 : -1; }
    bool hasSeparateInputsAndOutputs() const override { return false; }
    juce::AudioIODevice* createDevice (const juce::String&, const juce::String&) override { return new SilentDevice(); }
};
/** The desk with a scripted three-channel output, so an installation really runs. */
struct Studio
{
    Desk d;
    Studio()
    {
        auto& manager = d.audio->getDeviceManager();
        manager.addAudioDeviceType (std::make_unique<SilentType>());
        check (manager.getAvailableDeviceTypes().size() == 1, "Refusing a real device");
        juce::String error;
        check (d.audio->initialise (error, {}, {}, 0), error.toStdString());
        d.routing->onRoomCorrectionApplied = [this] (const juce::String& id) { d.workspace->completeApply (id); };
        auto route = d.audio->getRoutingState();
        check (route.outputChannels.size() == 3, "Scripted output did not open");
        for (size_t i = 0; i < 3; ++i)
        {
            auto& o = route.outputChannels[i];
            o.role = i < 2 ? OutputRole::speaker : OutputRole::lfe;
            o.speakerPosition = i == 0 ? "FL" : i == 1 ? "FR" : "SUB1";
            o.source = i == 0 ? OutputSourceSelect::programBusLeft : i == 1 ? OutputSourceSelect::programBusRight : OutputSourceSelect::both;
        }
        install (route);
    }
    ~Studio()
    {
        d.audio->getDeviceManager().removeAudioCallback (d.audio.get());
        d.audio->getDeviceManager().closeAudioDevice();
    }
    void install (const RoutingState& route)
    {
        juce::String error;
        bool done = false;
        for (int i = 0; i < 500 && ! done; ++i) { run(); done = d.audio->setRoutingState (route, error); }
        check (done, error.toStdString());
        d.routing->adoptSystemPresetRouting();
        UI::observe (*d.session);
    }
    void play()
    {
        if (auto* device = dynamic_cast<SilentDevice*> (d.audio->getDeviceManager().getCurrentAudioDevice())) device->block();
    }
    void run()
    {
        play();
        passTime (3);
    }
    template <typename Done> void until (Done done, const std::string& what, double seconds = 20)
    {
        check (passTimeUntil (done, seconds * 1000, [this] { play(); }), what);
    }
    // The engine gives up a device whose callback stops for 2.5 seconds, so it has to play while a design runs.
    void design (FilterDesignComponent& page, bool recommend)
    {
        Individual::launch (page, recommend);
        until ([&] { return ! Individual::designing (page); }, "Design did not finish", 120);
    }
    void apply (FilterDesignComponent& page)
    {
        check (Individual::canApply (page), "Cannot apply: " + Individual::status (page).toStdString());
        Individual::apply (page);
        until ([&] { return ! Individual::applying (page); }, "Installation did not finish");
        check (Individual::status (page).contains (juce::String::fromUTF8 ("적용했습니다")), Individual::status (page).toStdString());
    }
    double gain (int i) const { return d.audio->getRoutingState().outputChannels[(size_t) i].dsp.gainDb; }
    void edit (std::function<void (RoutingState&)> change)
    {
        auto route = d.audio->getRoutingState();
        change (route);
        install (route);
    }
    /** An output EQ above the correction range that needs 9 dB of headroom at 1.5 kHz. */
    void bell (bool on, int i = 0)
    { edit ([=] (RoutingState& r) { r.outputChannels[(size_t) i].dsp.peqBands.front() = { on, PeqBandType::bell, 1500, 9, 1 }; }); }
    /** The same quick settings for every output, without a crossover. */
    void target (double levelDb, double boostDb = 3)
    {
        juce::String error;
        auto curve = TargetCurveModel::makeFlat();
        curve.targetLevelDb = levelDb;
        check (d.workspace->setTargetCurve (curve, error), error.toStdString());
        for (const auto& e : std::vector<RoomCorrectionDesignEntry> (d.workspace->designEntriesForUi()))
        {
            auto set = e.settings;
            set.maximumBoostDb = boostDb; set.correctionLowHz = 20; set.correctionHighHz = 200; set.crossoverType = CrossoverType::off;
            d.workspace->setDesignSettings (e.stableId, set);
        }
    }
    MeasurementPath room (int i, double levelDb) const
    {
        auto p = d.path (i);
        p.impulseSamples[(size_t) (331 + 41 * i)] = .075f;
        p.impulseSamples[577] = -.055f;
        for (auto& x : p.impulseSamples) x *= juce::Decibels::decibelsToGain ((float) levelDb);
        return p;
    }
};
void installed()
{
    // Design, apply and install on both pages. The accepted routing is the reference.
    Studio s;
    auto route = s.d.audio->getRoutingState();
    route.outputChannels[1].dsp.gainDb = -4;
    route.outputChannels[2].dsp.gainDb = -9;
    s.install (route);
    for (int i : {0,1,2}) s.d.add (s.room (i, std::array { 0., 4., 9. }[(size_t) i]));
    auto page = s.d.page();
    std::vector<double> first;
    for (int round = 0; round < 2; ++round)
    {
        s.design (page, round == 0);
        std::vector<double> gains;
        for (const auto& e : s.d.workspace->designEntriesForUi()) gains.push_back (e.preview->appliedGainDb);
        s.apply (page);
        const auto live = s.d.audio->getRoutingState();
        for (size_t i = 0; i < 3; ++i)
        {
            checkNear (live.outputChannels[i].dsp.gainDb, gains[i], 1.e-6, "Installed gain");
            check (live.outputChannels[i].dsp.gainDb <= route.outputChannels[i].dsp.gainDb + 1.e-9, "Installation raised a gain");
            // The installed WAV, output EQ and gain on the measurement, without the page's prediction.
            const auto& entry = s.d.workspace->designEntriesForUi()[i];
            juce::AudioFormatManager formats;
            formats.registerBasicFormats();
            std::unique_ptr<juce::AudioFormatReader> reader (formats.createReaderFor (juce::File (live.outputChannels[i].convolution.filePath)));
            check (reader != nullptr, "No installed FIR");
            juce::AudioBuffer<float> fir (1, (int) reader->lengthInSamples);
            reader->read (&fir, 0, fir.getNumSamples(), 0, true, false);
            const std::vector<float> taps (fir.getReadPointer (0), fir.getReadPointer (0) + fir.getNumSamples());
            const auto& set = entry.settings;
            for (double hz : { 35., 60., 90., 120., 150. })
            {
                const auto wanted = technicalCorrectionTargetDb (hz, s.d.workspace->sharedTargetCurve().targetLevelDb,
                    set.crossoverType, set.crossoverFrequencyHz, set.linkwitzRileyOrder);
                if (wanted < s.d.workspace->sharedTargetCurve().targetLevelDb - 7) continue;
                checkNear (Correction::toneDb (s.d.workspace->measurementResults().findPath (entry.key)->impulseSamples, hz)
                    + Correction::toneDb (taps, hz) + live.outputChannels[i].dsp.gainDb, wanted, 1.5,
                    "Installed level of output " + std::to_string (i + 1) + " at " + std::to_string (hz) + " Hz");
            }
        }
        if (round == 0) first = gains;
        for (size_t i = 0; i < 3; ++i) checkNear (gains[i], first[i], .02, "Second installation");
    }
}
void stagedLevel()
{
    // Crossover at a changed level, then the untouched Correction page: one flat sum.
    Studio s;
    for (int i : {0,1,2}) s.d.add (s.d.path (i));
    auto& session = *s.d.session;
    session.settings.useLegacyDesignConditioning = true;
    session.settings.crossover.firLength = session.settings.correction.firLength = 2048;
    session.settings.targetLevelDb -= 6;
    const auto wanted = session.settings.targetLevelDb;
    session.settingsChanged (Stage::crossover);
    for (auto stage : { Stage::crossover, Stage::correction })
    {
        session.generate (stage);
        s.until ([&] { return ! session.busy; }, "Stage did not finish");
        check (session.result (stage) != nullptr, session.status.toStdString());
    }
    const auto& r = *session.correction;
    for (double hz : { 40., 80., 150., 1000., 5000. })
    {
        const auto at = (size_t) (std::lower_bound (r.frequenciesHz.begin(), r.frequenciesHz.end(), hz) - r.frequenciesHz.begin());
        checkNear (20 * std::log10 (std::abs (r.combined[at])), wanted, .5, "Final sum at " + std::to_string (hz) + " Hz");
    }
}
void cancelledGainRevert()
{
    Studio s;
    for (int i : { 0, 1, 2 }) s.d.add (s.d.path (i));
    auto& session = *s.d.session;
    session.settings.useLegacyDesignConditioning = true;
    session.settings.crossover.firLength = session.settings.correction.firLength = 2048;
    session.settingsChanged (Stage::crossover);
    for (auto stage : { Stage::crossover, Stage::correction })
    {
        session.generate (stage);
        s.until ([&] { return ! session.busy; }, "Stage did not finish");
        check (session.isCurrent (stage), session.status.toStdString());
    }
    check (session.isPredictionCurrent(), "Original prediction cannot be applied");
    s.d.route.outputChannels[0].dsp.gainDb = 12;
    UI::observe (session);
    s.until ([&] { return ! session.busy; }, "Gain preview did not finish");
    checkNear (session.correction->outputs.front().userGainDb, 12, 0, "Edited gain not rendered");
    s.d.route.outputChannels[0].dsp.gainDb = 0;
    UI::observe (session);
    check (session.busy, "Revert did not queue a new prediction");
    session.cancel();
    check (session.isCurrent (Stage::correction) && ! session.isPredictionCurrent(), "Stale +12 dB preview eligible");
    session.apply();
    check (! session.applying() && ! pendingRoomCorrectionRequestFile (s.d.store.getSharedFilterDirectory()).existsAsFile(),
           "Stale gain reached the output queue");
}

void savedProject()
{
    // A complete project file with a real speaker response FIR, saved and opened twice.
    Studio s;
    auto& d = s.d;
    const auto fir = d.folder.path.getChildFile ("cal.wav");
    juce::String error;
    check (exportCorrectionFilter ({ { .8f, .3f, -.1f }, 48000, 0, "calibration" }, fir, error), error.toStdString());
    auto route = d.audio->getRoutingState();
    route.outputChannels[0].speakerCalibration.enabled = true;
    route.outputChannels[0].speakerCalibration.convolution = { InputConvolutionMode::customFile, fir.getFullPathName(), 0 };
    s.install (route);
    const auto identity = d.audio->getPhysicalResponseCalibrationIdentity();
    check (identity != "physical-response-v1-neutral", "Fixture has no speaker response");
    for (int i : {0,1,2})
    {
        auto p = d.path (i);
        p.responseCalibrationIdentity = identity;
        d.add (p);
    }
    UI::ready (*d.session);
    for (int round = 0; round < 2; ++round)
    {
        persistence::SystemPresetSnapshot saved, opened;
        saved.name = "room";
        saved.routing = d.audio->getRoutingState();
        saved.roomCorrection = d.workspace->snapshot();
        const auto file = d.folder.path.getChildFile ("room" + juce::String (round) + ".sparcproject");
        check (persistence::SystemPresetSerializer::save (file, saved, error), error.toStdString());
        check (persistence::SystemPresetSerializer::load (file, d.folder.path.getChildFile ("assets"), opened, error), error.toStdString());
        check (opened.routing.outputChannels[0].speakerCalibration.convolution.filePath
                   != saved.routing.outputChannels[0].speakerCalibration.convolution.filePath, "Fixture kept its asset folder");
        s.install (opened.routing);
        check (d.workspace->replaceSnapshot (opened.roomCorrection, error), error.toStdString());
        UI::observe (*d.session);
        check (d.session->crossoverRecipeReady, "Opened project lost its crossover in round " + std::to_string (round + 1));
    }
}
/** A set whose first output was lowered by the app because of its EQ. */
struct CutSet
{
    Studio s;
    FilterDesignComponent page { s.d.page() };
    double trims[3];
    explicit CutSet (double fl = 0, double fr = -2, double sub = 0) : trims { fl, fr, sub }
    {
        s.edit ([&] (RoutingState& r) { for (size_t i = 0; i < 3; ++i) r.outputChannels[i].dsp.gainDb = trims[i]; });
        for (int i : {0,1,2}) s.d.add (s.room (i, 0));
        s.target (-14);
        s.bell (true);
        round();
        check (s.gain (0) < -5.5, "Fixture needs no headroom: " + std::to_string (s.gain (0)));
        checkNear (s.gain (1), trims[1], .001, "Trim of the user");
    }
    void round (bool recommend = false)
    {
        s.design (page, recommend);
        s.apply (page);
        if (trims[0] <= 0) for (int i : {0,1,2}) check (s.gain (i) <= trims[i] + 1.e-9, "Gain above the user's at output " + std::to_string (i + 1));
    }
};
void releasedCut()
{
    for (double user : { 0., -1.3, 3. })
    {
        const bool recommend = user == 0;
        CutSet c (user);
        const auto name = " from " + std::to_string (user) + (recommend ? " suggested" : "");
        if (user < 0)
        {
            const auto cut = c.s.gain (0);
            c.round();
            checkNear (c.s.gain (0), cut, .02, "Repeated cut" + name);
            c.s.target (-14, 12);
            c.round();
            checkNear (c.s.gain (0), user, .02, "Gain after raising the boost limit" + name);
            c.s.target (-14);
            c.round();
            checkNear (c.s.gain (0), cut, .02, "Cut for the lower limit" + name);
        }
        c.s.bell (false);
        c.s.design (c.page, recommend);
        const auto message = Individual::status (c.page);
        check (message.contains (juce::String::fromUTF8 ("이전 보정이 낮춘 출력 1")), "Returned gain not announced: " + message.toStdString());
        c.s.apply (c.page);
        checkNear (c.s.gain (0), std::min (0., user), .02, "Gain after the EQ was removed" + name);
        checkNear (c.s.gain (1), -2, .001, "Trim of the user" + name);
    }
    // A gain the user sets after the cut is a trim, above as well as below the cut.
    for (double trim : { -3., -7.5 })
    {
        CutSet c;
        c.s.bell (false);
        c.s.edit ([&] (RoutingState& r) { r.outputChannels[0].dsp.gainDb = trim; });
        c.round();
        checkNear (c.s.gain (0), trim, .001, "Trim after a cut");
    }
}
void releasedWorn()
{
    Studio s;
    s.edit ([] (RoutingState& r)
    {
        for (size_t i : {0u,1u}) r.outputChannels[i].role = OutputRole::headphone;
        r.outputChannels[2].dsp.gainDb = -1;
    });
    auto p = s.room (2, 0);
    p.key.receiver = MeasurementReceiverRole::leftEar;
    p.headphoneIdentifier = "A";
    p.captureCondition = "headphones-worn";
    p.sweepRangeHz = std::array<double,2>{10,200};
    s.d.add (p);
    s.target (-14);
    auto page = s.d.page();
    for (bool on : { true, false, false })
    {
        s.bell (on, 2);
        s.design (page, false);
        s.apply (page);
        if (on) check (s.gain (2) < -5.5, "Fixture needs no headroom");
        else checkNear (s.gain (2), -1, .02, "Worn SUB gain after the EQ was removed");
    }
}
/** An edit as the user makes it: the routing page queues it, and the session sees it. */
void userGain (Studio& s, int output, double gainDb)
{
    s.d.routing->editOutputLive (output, false, gainDb);
    s.until ([&] { return ! s.d.routing->hasPendingLiveEdits() && std::abs (s.gain (output) - gainDb) < 1.e-9; }, "Gain cannot be edited");
    for (int i = 0; i < 20; ++i) s.run();
}
void removeFilter (Studio& s, int output)
{
    s.d.routing->clearHardwareOutputConvolution (output);
    s.until ([&] { return s.d.audio->getRoutingState().outputChannels[(size_t) output].convolution.mode == InputConvolutionMode::off
                       && ! s.d.routing->hasPendingLiveEdits(); }, "FIR was not removed");
    for (int i = 0; i < 80; ++i) s.run();
}
void setLayout (Studio& s, const std::vector<juce::String>& names)
{
    juce::String error;
    bool done = false;
    for (int i = 0; i < 500 && ! done; ++i) { s.run(); done = s.d.routing->setSpeakerLayout (names, error); }
    check (done, error.toStdString());
    for (int i = 0; i < 40; ++i) s.run();
}
void applyStaged (Studio& s)
{
    auto& session = *s.d.session;
    session.settings.useLegacyDesignConditioning = true;
    session.settings.crossover.firLength = session.settings.correction.firLength = 2048;
    session.settingsChanged (Stage::crossover);
    for (auto stage : { Stage::crossover, Stage::correction })
    {
        session.generate (stage);
        s.until ([&] { return ! session.busy; }, "Stage did not finish");
        check (session.isCurrent (stage), session.status.toStdString());
    }
    session.apply();
    s.until ([&] { return ! session.applying(); }, "Staged installation did not finish");
}
void touchedZero()
{
    // A positive gain is installed as 0 dB. That is also a number the user or a reset can set.
    for (int round = 0; round < 3; ++round)
    {
        Studio s;
        s.edit ([] (RoutingState& r) { r.outputChannels[2].dsp.gainDb = 6; });
        for (int i : {0,1,2}) s.d.add (s.room (i, 0));
        s.target (-14);
        auto page = s.d.page();
        s.design (page, false);
        s.apply (page);
        checkNear (s.gain (2), 0, 1.e-9, "Fixture did not lower the SUB");
        if (round < 2) { userGain (s, 2, -3); userGain (s, 2, 0); }
        if (round == 0) removeFilter (s, 2);
        if (round == 1) applyStaged (s);
        if (round == 2) setLayout (s, { "FL", "SUB1", "None" });
        for (int i : {0,1,2}) checkNear (s.gain (i), 0, 1.e-9, "Case " + std::to_string (round + 1) + ", gain of output " + std::to_string (i + 1));
    }
}
void touchedCut()
{
    // The user leaves the cut and later sets exactly the same number: from then on it is the user's.
    const auto touch = [] (CutSet& c) { const auto cut = c.s.gain (0); userGain (c.s, 0, -3); userGain (c.s, 0, cut); return cut; };
    {
        CutSet c;
        const auto cut = touch (c);
        const auto applied = c.s.d.workspace->appliedSnapshot();
        c.s.d.workspace->restoreRuntimeSnapshots (applied, {}, "opened");
        for (int i = 0; i < 20; ++i) c.s.run();
        removeFilter (c.s, 0);
        checkNear (c.s.gain (0), cut, 1.e-9, "Gain of the user raised after removing the FIR");
    }
    {
        // A preview from before the edit must not raise it either.
        CutSet c;
        c.s.bell (false);
        c.s.design (c.page, false);
        check (Individual::canApply (c.page), Individual::status (c.page).toStdString());
        const auto cut = touch (c);
        Individual::apply (c.page);
        check (! Individual::applying (c.page), "Outdated preview was applied");
        check (Individual::status (c.page).contains (juce::String::fromUTF8 ("다시 생성")), Individual::status (c.page).toStdString());
        c.round();
        checkNear (c.s.gain (0), cut, .001, "Gain of the user after the next design");
    }
}
void renamedCut()
{
    // The names of FL and FR were exchanged. The cut belongs to the output that has the FIR.
    for (int round = 0; round < 3; ++round)
    {
        CutSet c (0, -2, 0);
        const auto cut = c.s.gain (0);
        setLayout (c.s, { "FR", "FL", "SUB1" });
        checkNear (c.s.gain (0), cut, 1.e-9, "Renaming changed the gain");
        if (round == 0) removeFilter (c.s, 0);
        else
        {
            if (round == 2) { userGain (c.s, 0, -3); userGain (c.s, 0, cut); }
            c.s.bell (false);
            for (int i : {0,1,2}) c.s.d.add (c.s.room (i, 0));
            c.s.target (-14);
            c.round();
        }
        checkNear (c.s.gain (0), round == 2 ? cut : 0, .02, "Renamed output, case " + std::to_string (round + 1));
        checkNear (c.s.gain (1), -2, .001, "Trim of the other output");
    }
}
void unlinkedCut()
{
    // The host copied its cut to the member, then the link was removed.
    for (bool touched : { false, true })
    {
        CutSet c (0, 0, -3);
        const auto cut = c.s.gain (0);
        c.s.edit ([] (RoutingState& r) { r.linkGroups = { { ChannelLayer::hardwareOutput, 0, { 0, 1 }, 0 } }; });
        c.s.d.routing->editOutputLive (0, true, 1);
        c.s.until ([&] { return ! c.s.d.routing->hasPendingLiveEdits() && c.s.gain (1) < -5.5; }, "Fixture did not copy the cut");
        for (int i = 0; i < 20; ++i) c.s.run();
        c.s.edit ([] (RoutingState& r) { r.linkGroups.clear(); });
        // The host still has the same FIR and an entry, but that says nothing about the edited member.
        if (touched) { userGain (c.s, 1, -3); userGain (c.s, 1, cut); }
        c.s.edit ([] (RoutingState& r) { for (size_t i : {0u,1u}) r.outputChannels[i].dsp.peqBands.front().enabled = false; });
        c.round();
        checkNear (c.s.gain (0), 0, .02, "Former host");
        checkNear (c.s.gain (1), touched ? cut : 0, .02, "Former member");
        checkNear (c.s.gain (2), -3, .001, "Output outside the group");
    }
}
void refusedApply()
{
    // An installation that is refused keeps the cut and its entry.
    CutSet c;
    c.s.bell (false);
    c.s.design (c.page, false);
    const auto cut = c.s.gain (0);
    Individual::apply (c.page);
    // Change the plant before routing's timer can claim the file. Studio::edit
    // pumps the message queue first and could install a still-current request.
    check (Individual::applying (c.page), "Fixture did not queue a request");
    auto changed = c.s.d.audio->getRoutingState();
    changed.outputChannels[2].dsp.gainDb = -1;
    juce::String error;
    check (c.s.d.audio->setRoutingState (changed, error), error.toStdString());
    c.s.d.routing->adoptSystemPresetRouting();
    UI::observe (*c.s.d.session);
    c.s.until ([&] { return ! Individual::applying (c.page); }, "Refusal never arrived");
    check (Individual::status (c.page).contains (juce::String::fromUTF8 ("적용 실패")), Individual::status (c.page).toStdString());
    checkNear (c.s.gain (0), cut, 1.e-9, "Refused installation changed the gain");
    c.trims[2] = -1;
    c.round();
    checkNear (c.s.gain (0), 0, .02, "Cut after a refused installation");
}
void releasedStaged()
{
    // The staged pages install the gain the user had set, not the cut of an earlier set.
    for (bool trimmed : { false, true })
    {
        CutSet c (0, 0, -2);
        c.s.bell (false);
        if (trimmed) c.s.edit ([] (RoutingState& r) { r.outputChannels[0].dsp.gainDb = -4; });
        const auto wanted = trimmed ? -4. : 0.;
        auto& session = *c.s.d.session;
        session.settings.useLegacyDesignConditioning = true;
        session.settings.crossover.firLength = session.settings.correction.firLength = 2048;
        session.settingsChanged (Stage::crossover);
        for (auto stage : { Stage::crossover, Stage::correction })
        {
            session.generate (stage);
            c.s.until ([&] { return ! session.busy; }, "Stage did not finish");
            check (session.isCurrent (stage), session.status.toStdString());
        }
        const auto& r = *session.correction;
        double balance = 0;
        int bins = 0;
        for (size_t k = 0; k < r.frequenciesHz.size(); ++k)
            if (r.frequenciesHz[k] > 500 && r.frequenciesHz[k] < 2000 && ++bins)
                balance += 20 * std::log10 (std::abs (r.outputs[0].predicted.correctedComplex[k]) / std::abs (r.outputs[1].predicted.correctedComplex[k]));
        if (! trimmed) checkNear (balance / bins, 0, .3, "Balance of FL and FR from 500 to 2000 Hz");
        StagedRoomCorrectionComponent shown (c.s.d.session, Stage::correction);
        const auto text = UI::label (shown);
        check (text.contains (juce::String::fromUTF8 ("이전 보정이 낮춘 출력 1")) == ! trimmed, "Gain notice: " + text.toStdString());
        session.apply();
        c.s.until ([&] { return ! session.applying(); }, "Staged installation did not finish");
        checkNear (c.s.gain (0), wanted, 1.e-6, "Gain after the staged correction");
        checkNear (c.s.gain (2), -2, 1.e-6, "Trim after the staged correction");
        c.s.until ([&] { return ! session.busy; }, "Prediction did not finish");
        check (session.isCurrent (Stage::correction), "Own installation outdated the stages: " + session.status.toStdString());
        c.s.target (-14);
        c.round();
        checkNear (c.s.gain (0), wanted, .02, "Next set after the staged correction");
        check (! c.s.d.workspace->getStagedWorkflow().hasProperty ("outputGains"), "Installed gains leaked into the live recipe");
    }
}
void removedBeforeFirstNotification()
{
    Studio s;
    s.edit ([] (RoutingState& r) { r.outputChannels[0].dsp.gainDb = -1.; });
    for (int i : { 0, 1, 2 }) s.d.add (s.room (i, 0));
    s.target (-14);
    s.bell (true);
    auto page = s.d.page();
    s.design (page, false);
    // The page may receive its confirmation before the stage session's
    // coalesced notification. Keep pumping audio but defer that listener.
    UI::deferChanges (*s.d.session);
    s.apply (page);
    check (s.gain (0) < -5.5, "Expected an installed headroom cut");
    s.d.routing->clearHardwareOutputConvolution (0);
    s.until ([&] { return s.d.audio->getRoutingState().outputChannels[0].convolution.mode == InputConvolutionMode::off
                          && ! s.d.routing->hasPendingLiveEdits(); }, "FIR was not removed");
    check (s.d.workspace->hasUnobservedFilter (0) && s.gain (0) < -5.5, "Missed the pre-notification interval");
    UI::observe (*s.d.session);
    s.until ([&] { return std::abs (s.gain (0) + 1.) < 1.e-6; }, "First notification lost the original gain", 3);
}
void releasedRemoved()
{
    // Removing the FIR must not leave the cut behind that was made for it.
    for (bool trimmed : { false, true })
    {
        CutSet c (-1);
        if (trimmed) c.s.edit ([] (RoutingState& r) { r.outputChannels[0].dsp.gainDb = -4; });
        const auto live = [&] { return c.s.d.audio->getRoutingState().outputChannels[0]; };
        c.s.d.routing->clearHardwareOutputConvolution (0);
        c.s.until ([&] { return live().convolution.mode == InputConvolutionMode::off && ! c.s.d.routing->hasPendingLiveEdits(); }, "FIR was not removed");
        if (! trimmed) c.s.until ([&] { return std::abs (c.s.gain (0) + 1) < 1.e-6; }, "Cut left behind: " + std::to_string (c.s.gain (0)));
        for (int i = 0; i < 60; ++i) c.s.run();
        checkNear (c.s.gain (0), trimmed ? -4 : -1, 1.e-6, "Gain after removing the correction");
        checkNear (c.s.gain (1), -2, 1.e-6, "Gain of an output that keeps its correction");
        // A later trim is not overwritten, and another set still works.
        c.s.d.routing->editOutputLive (0, false, -5);
        c.s.until ([&] { return ! c.s.d.routing->hasPendingLiveEdits() && std::abs (c.s.gain (0) + 5) < 1.e-6; }, "Gain cannot be edited");
        for (int i = 0; i < 60; ++i) c.s.run();
        checkNear (c.s.gain (0), -5, 1.e-6, "Trim after removing the correction");
    }
}
void releasedLinked()
{
    // An edit of the host copies its gain, and with it the cut, to the member.
    CutSet c (0, 0, -3);
    c.s.edit ([] (RoutingState& r) { r.linkGroups = { { ChannelLayer::hardwareOutput, 0, { 0, 1 }, 0 } }; });
    c.s.bell (false);
    c.s.d.routing->editOutputLive (0, true, 1);
    c.s.until ([&] { return ! c.s.d.routing->hasPendingLiveEdits() && c.s.gain (1) < -5.5; }, "Fixture did not copy the cut");
    c.round();
    checkNear (c.s.gain (0), 0, .02, "Host gain");
    checkNear (c.s.gain (1), 0, .02, "Member gain");
    checkNear (c.s.gain (2), -3, .001, "Output outside the group");
    // Without a link the same number is a trim of the user.
    CutSet d (0, 0, -3);
    d.s.bell (false);
    const auto cut = d.s.gain (0);
    d.s.edit ([&] (RoutingState& r) { r.outputChannels[1].dsp.gainDb = cut; });
    d.round();
    checkNear (d.s.gain (0), 0, .02, "Own cut");
    checkNear (d.s.gain (1), cut, .001, "Equal trim of the user");
}
void releasedProject()
{
    // The project keeps the gain of the user. Files without it, or with nonsense, open as before.
    CutSet c;
    auto& d = c.s.d;
    const auto cut = c.s.gain (0);
    juce::String error;
    persistence::SystemPresetSnapshot saved;
    saved.name = "cut";
    saved.routing = d.audio->getRoutingState();
    saved.roomCorrection = d.workspace->snapshot();
    saved.appliedRoomCorrection = d.workspace->appliedSnapshot();
    // An unrelated FIR can have the same channel name and exact installed gain.
    auto foreign = saved.routing;
    const auto alternate = d.folder.path.getChildFile ("different.wav");
    check (exportCorrectionFilter ({ { .5f, -.125f }, 48000, 0, "other" }, alternate, error), error.toStdString());
    foreign.outputChannels[0].convolution.filePath = alternate.getFullPathName();
    RoomCorrectionWorkspace restored;
    restored.restoreRuntimeSnapshots (saved.appliedRoomCorrection, {}, "foreign");
    const auto gain = [&] { return restored.withUserGains (foreign).outputChannels[0].dsp.gainDb; };
    checkNear (gain(), cut, 1.e-6, "Wrong FIR before the first routing observation");
    restored.followOutputGains (foreign);
    checkNear (gain(), cut, 1.e-6, "Wrong FIR inherited a cut on restore");
    foreign.outputChannels[0].convolution = {};
    checkNear (gain(), cut, 1.e-6, "Removing the foreign FIR raised the gain");
    const auto open = [&] (const juce::String& name, std::function<void (juce::DynamicObject&)> change, bool written = true)
    {
        auto file = saved;
        if (change)
        {
            file.appliedRoomCorrection->stagedWorkflow = file.appliedRoomCorrection->stagedWorkflow.clone();
            if (auto* o = file.appliedRoomCorrection->stagedWorkflow.getDynamicObject()) change (*o);
        }
        const auto path = d.folder.path.getChildFile (name + ".sparcproject");
        auto opened = file;
        if (written)
        {
            check (persistence::SystemPresetSerializer::save (path, file, error), error.toStdString());
            check (persistence::SystemPresetSerializer::load (path, d.folder.path.getChildFile ("assets"), opened, error), error.toStdString());
        }
        c.s.install (opened.routing);
        check (d.workspace->replaceSnapshot (opened.roomCorrection, error), error.toStdString());
        d.workspace->restoreRuntimeSnapshots (opened.appliedRoomCorrection, {}, "x");
        UI::observe (*d.session);
        checkNear (c.s.gain (0), cut, 1.e-6, "Opening changed the gain");
        c.s.bell (false);
        for (int i : {0,1,2}) d.add (c.s.room (i, 0));
        c.s.target (-14);
        c.s.design (c.page, false);
        return d.workspace->designEntriesForUi()[0].preview->appliedGainDb;
    };
    const auto explained = [&] { return Individual::status (c.page).contains (
        juce::String::fromUTF8 ("출력 1 게인 ") + juce::String (c.s.gain (0), 2) + juce::String::fromUTF8 (" dB는 이전 보정이 설정한 값입니다")); };
    check (open ("unidentified", [] (juce::DynamicObject& o)
    {
        for (auto& item : *o.getProperty ("outputGains").getArray())
            item.getDynamicObject()->removeProperty ("firIdentity");
    }) <= cut + .001, "Legacy gains without a FIR identity were released");
    checkNear (open ("new", {}), 0, .02, "Cut after opening the project");
    check (! explained(), "Recorded cut reported as unknown");
    // The opened FIR has another file name. The first look ties the entry to it, also for a later rename.
    checkNear (open ("again", {}, true), 0, .02, "Cut after opening the project again");
    setLayout (c.s, { "FR", "FL", "SUB1" });
    removeFilter (c.s, 0);
    checkNear (c.s.gain (0), 0, 1.e-6, "Cut of a renamed output of an opened project");
    check (open ("old", [] (juce::DynamicObject& o) { o.clear(); }) <= cut + .001, "Unknown cut released");
    check (explained(), "Cut of an older version not explained: " + Individual::status (c.page).toStdString());
    c.s.edit ([] (RoutingState& r) { r.outputChannels[0].dsp.gainDb = -4; });
    c.s.design (c.page, false);
    check (! explained(), "Gain of the user reported as a cut: " + Individual::status (c.page).toStdString());
    const auto record = [&] (juce::var user, juce::var installed)
    {
        return open ("changed", [=] (juce::DynamicObject& o)
        {
            auto* list = o.getProperty ("outputGains").getArray();
            check (list != nullptr && ! list->isEmpty(), "No stored gains");
            for (auto& item : *list)
                if ((int) item["output"] == 0) { item.getDynamicObject()->setProperty ("user", user); item.getDynamicObject()->setProperty ("installed", installed); }
        }, false);
    };
    check (record (cut - 2, cut) >= cut - .001, "Record below the cut lowered the gain");
    check (record ("loud", cut) <= cut + .001, "Text accepted as a gain");
    check (record (90., cut) <= cut + .001, "Impossible gain accepted");
    check (record (0., cut - 1) <= cut + .001, "Record of another gain accepted");
}
void gainMessage()
{
    // The advice must name the setting that can help.
    const auto ko = [] (const char* text) { return juce::String::fromUTF8 (text); };
    const auto message = [&] (double gain, double boost, double level)
    {
        Correction c;
        c.dsp (1).gainDb = gain;
        c.d.add (c.room (0, 0));
        c.d.add (c.room (1, 0));
        c.target (level);
        for (const auto& e : std::vector<RoomCorrectionDesignEntry> (c.d.workspace->designEntriesForUi()))
        { auto s = e.settings; s.maximumBoostDb = boost; c.d.workspace->setDesignSettings (e.stableId, s); }
        Individual::design (c.page, false);
        const auto text = Individual::status (c.page);
        check (text.contains (ko ("출력 2의 예측 레벨이 목표보다")), "Missed target not reported: " + text.toStdString());
        return text.fromLastOccurrenceOf (ko ("출력 2의"), false, false);
    };
    for (double gain : { -120., -30.5 })
        for (double boost : { 3., 18. })
        {
            const auto text = message (gain, boost, -13);
            check (text.contains (ko ("출력 게인이 ") + juce::String (gain, 2) + " dB") && text.contains (ko ("출력 게인을 올리세요"))
                   && ! text.contains (ko ("부스트")), "Advice at gain " + std::to_string (gain) + ": " + text.toStdString());
        }
    // Raising the gain to 0 dB is not enough here.
    const auto both = message (-4, 3, -4);
    check (both.contains (ko ("출력 게인을 올리")) && both.contains (ko ("최대 부스트를 올리거나")), "Advice for both causes: " + both.toStdString());
    const auto boost = message (0, 3, -4);
    check (! boost.contains (ko ("게인")) && boost.contains (ko ("최대 부스트를 올리거나 목표 레벨을 낮추세요")), "Advice at the boost limit: " + boost.toStdString());
    const auto full = message (0, 18, 10);
    check (! full.contains (ko ("부스트를 올리")) && full.contains (ko ("목표 레벨을 낮추세요")), "Advice at the largest boost: " + full.toStdString());
    // The app lowers this gain itself, so a higher setting would change nothing.
    Correction c;
    c.dsp (1).gainDb = -1;
    c.dsp (1).peqBands.front() = { true, PeqBandType::bell, 1500, 12, 1 };
    for (int i : {0,1}) c.d.add (c.room (i, 0));
    c.target (-11);
    Individual::design (c.page, false);
    const auto cut = Individual::status (c.page).fromLastOccurrenceOf (ko ("출력 2의"), false, false);
    check (! cut.contains (ko ("출력 게인을 올리")) && cut.contains (ko ("최대 부스트를 올리거나")), "Advice for a cut by the app: " + cut.toStdString());
}
void originalProject()
{
    // The first released recipes had no stamp. Measurements that still fit vouch for them.
    const auto open = [] (std::function<void (Desk&, RoomCorrectionWorkspace::Snapshot&)> edit, const char* flag = "crossoverReady", bool measured = true)
    {
        auto d = std::make_unique<Desk> (3);
        if (measured) for (int i : {0,1,2}) d->add (d->path (i));
        UI::ready (*d->session);
        auto saved = d->workspace->snapshot();
        auto& o = *saved.stagedWorkflow.getDynamicObject();
        o.removeProperty ("plant");
        o.setProperty ("subReady", juce::String (flag) == "subReady");
        o.setProperty ("crossoverReady", juce::String (flag) == "crossoverReady");
        o.setProperty ("target", -18);
        o.setProperty ("correctionTarget", -12);
        if (edit) edit (*d, saved);
        juce::String error;
        check (d->workspace->replaceSnapshot (saved, error), error.toStdString());
        UI::observe (*d->session);
        return d;
    };
    auto same = open ({});
    check (same->session->crossoverRecipeReady, "Original project lost its crossover");
    checkNear (same->session->settings.fullRangeTarget.targetLevelDb, -12, 0, "Edited correction target of a finished crossover");
    same->session->generate (Stage::correction);
    check (same->session->busy, "Correction refused: " + same->session->status.toStdString());
    same->session->cancel();
    // An edit after opening outdates it for good, also in the next file.
    same->route.outputChannels[0].dsp.gainDb = -2;
    UI::observe (*same->session);
    check (! same->session->crossoverRecipeReady && ! (bool) same->workspace->getStagedWorkflow()["crossoverReady"], "Edited outputs kept the crossover");
    same->route.outputChannels[0].dsp.gainDb = -3;
    UI::observe (*same->session);
    check (! same->session->crossoverRecipeReady, "Second edit revived the crossover");

    check (open ({}, "subReady")->session->subRecipeReady, "Original project lost its SUB integration");
    check (! open ([] (Desk& d, auto&) { d.route.outputChannels[2].role = OutputRole::tr; })->session->crossoverRecipeReady, "Another role accepted");
    check (! open ([] (Desk& d, auto&) { RoomUiEngineTestAccess::response (*d.audio) = "other FIR"; })->session->crossoverRecipeReady, "Another speaker response accepted");
    check (! open ([] (Desk&, auto& s) { s.measurementPositionId = "elsewhere"; })->session->crossoverRecipeReady, "Another microphone position accepted");
    check (! open ([] (Desk& d, auto& s)
    {
        juce::String error;
        auto p = d.path (1);
        p.capturedTopologyIdentifier = "another device";
        check (s.measurements.replaceTarget (p.key.target, { p }, error), error.toStdString());
    })->session->crossoverRecipeReady, "Another device accepted");
    check (! open ([] (Desk& d, auto& s) { s.measurements.clearTarget (d.path (2).key.target); })->session->crossoverRecipeReady, "Missing measurement accepted");
    check (! open ({}, "crossoverReady", false)->session->crossoverRecipeReady, "Recipe without measurements accepted");
    check (! open ([] (Desk& d, auto&) { d.route.outputChannels.clear(); })->session->crossoverRecipeReady, "Recipe without outputs accepted");

    // Generating used to copy the level, so an unfinished file still holds the outdated one.
    auto open2 = open ({}, "");
    auto& s = open2->session->settings;
    check (! open2->session->crossoverRecipeReady, "Unfinished crossover accepted");
    checkNear (s.fullRangeTarget.targetLevelDb, -18, 0, "Correction target of an unfinished original project");
    s.fullRangeTarget.targetLevelDb = -15;
    open2->session->settingsChanged (Stage::correction);
    juce::String error;
    check (open2->workspace->replaceSnapshot (open2->workspace->snapshot(), error), error.toStdString());
    UI::observe (*open2->session);
    checkNear (s.fullRangeTarget.targetLevelDb, -15, 0, "Edit after opening an original project");
}
const Suite suite { "roomui", {
    { "draft", [] { Desk d; SpeakerLayoutComponent c (*d.routing, *d.audio); RcStartupRoleTestAccess::conflict (c); } },
    { "worn", worn }, { "target", target }, { "reset", reset }, { "recipe", recipe },
    { "band", [] { Desk d (3); StagedRoomCorrectionComponent c (d.session, Stage::crossover); UI::band (c); } },
    { "feed", redirect }, { "roles", topology }, { "delay", live },
    { "cancelled-gain-revert", cancelledGainRevert }, { "apply-gain-expiry", applyGainAndExpiry },
    { "weighted-subs", weightedSubs }, { "inter-bin-boost", interBinBoost }, { "canonical-arrival", canonicalArrival },
    { "gain", gain }, { "reopen", reopen }, { "suggestion", suggestion },
    { "trimmed-set", trimmedSet }, { "trimmed-target", trimmedTarget }, { "unreachable", unreachable }, { "muted", muted },
    { "trimmed-worn", trimmedWorn }, { "repeated", repeated },
    { "linked-target", linkedTarget }, { "moved-assets", movedAssets }, { "saved-project", savedProject },
    { "installed", installed }, { "staged-level", stagedLevel },
    { "released-cut", releasedCut }, { "released-worn", releasedWorn }, { "released-staged", releasedStaged },
    { "touched-zero", touchedZero }, { "touched-cut", touchedCut }, { "renamed-cut", renamedCut },
    { "unlinked-cut", unlinkedCut }, { "refused-apply", refusedApply },
    { "removed-before-notification", removedBeforeFirstNotification },
    { "released-removed", releasedRemoved }, { "released-linked", releasedLinked }, { "released-project", releasedProject },
    { "gain-message", gainMessage }, { "original-project", originalProject },
    { "window", [] { Desk d; auto p = d.path (0); p.impulseWindow.type = ImpulseWindowType::tukey025; d.add (p);
        StagedRoomCorrectionComponent c (d.session, Stage::crossover);
        check (UI::label (c).contains (juce::String::fromUTF8 ("IR 창")), "Hidden window"); } },
    { "empty", [] { Desk d; auto c = d.page(); Individual::empty (c); } },
    { "korean", [] { Desk d; auto c = d.page(); Individual::korean (c); } },
    { "debounce", [] { Desk d; d.add (d.path (0)); auto c = d.page(); Individual::range (c); } },
    { "feedback", [] { Desk d; d.add (d.path (0)); d.add (d.path (1)); auto c = d.page(); d.preview (c); Individual::feedback (c); } },
    { "rejected", [] { Desk d; d.add (d.path (0)); d.add (d.path (1)); auto c = d.page(); d.preview (c); Individual::rejected (c); } },
    { "trim", [] { Desk d; d.add (d.path (0)); d.add (d.path (1)); auto c = d.page(); d.preview (c); Individual::trim (c); } }
} };
}
