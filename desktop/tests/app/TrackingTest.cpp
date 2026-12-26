// SPDX-License-Identifier: AGPL-3.0-only
#include "AppTest.h"
#include "BrirPoseGuide.h"
#include "HeadTracking/HeadTrackingService.h"
#include "HeadTracking/HeadTrackingStartup.h"
#include "HeadTracking/ManagedOpenSeeFaceProcess.h"
#include "HeadTracking/ManagedOpenSeeFaceSource.h"
#include "HeadTracking/PackagedTrackingRuntime.h"
#include "HeadTracking/PoseStabilityWindow.h"
#include "HeadTracking/SceneListenerAdapter.h"
#include "HeadTracking/TrackingMessageText.h"
#include "Persistence/AppStateStore.h"
#include "Ui/Settings/HeadTrackingPreferencesComponent.h"
#include "Ui/Xtc/HeadTrackingMonitorComponent.h"
#include "UiTheme.h"

#include <array>
#include <atomic>
#include <cstring>
#include <functional>
#include <limits>
#include <memory>
#include <mutex>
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
using namespace xtc::head_tracking;

namespace xtc::head_tracking
{
struct HeadTrackingServiceTestAccess
{
    static auto& backend (HeadTrackingService& service) { return service.webcamBackend; }
};

struct HeadTrackingStartupChecks
{
    // Runs on the start-up worker just before it applies the saved input.
    static void beforeApply (HeadTrackingStartup& startup, std::function<void()> action)
    {
        startup.checkpoint = [action] (HeadTrackingStartup::Checkpoint point)
        { if (point == HeadTrackingStartup::Checkpoint::beforeApply) action(); };
    }
};
}

namespace xtc
{
struct HeadTrackingMonitorTestAccess
{
    static void show (HeadTrackingMonitorComponent& page, const HeadTrackingRuntimeSnapshot& snapshot,
                      const HeadTrackingMonitorProcessingState& processing)
    { page.applySnapshot (snapshot, processing, 1.0); }
};

struct HeadTrackingPreferencesTestAccess
{
    static void finishApply (HeadTrackingPreferencesComponent& card, const HeadTrackingConfig& resolved)
    {
        card.configApplyBusy = true;
        card.finishConfigApplyFromWorker ({ ++card.configApplyGeneration, true, resolved, {} });
        card.handleAsyncUpdate();
    }
    static void trackerInstalled (HeadTrackingPreferencesComponent& card)
    { card.trackerMissing = false; card.updateHelperStatus(); }
    // The card shows no message while its page is hidden, as it always is here.
    static juce::String message (HeadTrackingPreferencesComponent& card)
    { return card.deferredApplyStatus.isNotEmpty() ? card.deferredApplyStatus : card.status.getText(); }
};
}

namespace
{
using State = HeadTrackingRuntimeState;
constexpr auto webcam = HeadTrackingInputSource::managedWebcam;
constexpr auto openTrack = HeadTrackingInputSource::openTrackUdp;

juce::String ko (const char* text) { return juce::String::fromUTF8 (text); }

void contains (const juce::String& text, const char* wanted, const std::string& what)
{
    check (text.contains (ko (wanted)), what + ": \"" + wanted + "\" is missing in \"" + text.toStdString() + "\"");
}

void lacks (const juce::String& text, const char* unwanted, const std::string& what)
{
    check (! text.contains (ko (unwanted)), what + ": \"" + unwanted + "\" must not appear in \"" + text.toStdString() + "\"");
}

void pump()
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

// The limit only bounds a failure on a busy machine. It is not a timing check.
bool waitFor (const std::function<bool()>& done)
{
    const auto end = juce::Time::getMillisecondCounterHiRes() + 20000.0;
    while (! done())
    {
        if (juce::Time::getMillisecondCounterHiRes() > end) return false;
        pump();
    }
    return true;
}

struct Settings
{
    Settings()
    {
        juce::PropertiesFile::Options options;
        options.applicationName = "tracking-test";
        options.filenameSuffix = ".settings";
        options.folderName = folder.path.getChildFile ("settings").getFullPathName();
        options.osxLibrarySubFolder = "Application Support";
        properties.setStorageParameters (options);
    }
    ScopedFolder folder;
    juce::ApplicationProperties properties;
    AppStateStore store { properties, folder.path.getChildFile ("data") };
};

#if ! JUCE_WINDOWS
int freeUdpPort()
{
    juce::DatagramSocket socket;
    check (socket.bindToPort (0, "127.0.0.1"), "No free UDP port");
    return socket.getBoundPort();
}

void sendOpenTrackPose (int port, double yaw)
{
    juce::DatagramSocket socket;
    const double pose[6] { 1.0, 2.0, 3.0, yaw, 0.0, 0.0 };
    check (socket.write ("127.0.0.1", port, pose, sizeof pose) == (int) sizeof pose, "Pose was not sent");
}
#endif

// One OpenSeeFace face record with a neutral head. All other values are zero.
void sendFace (int port)
{
    std::array<char, OpenSeeFacePacketParser::bytesPerFace> packet {};
    const auto put = [&packet] (std::size_t offset, float value) { std::memcpy (packet.data() + offset, &value, sizeof value); };
    put (12, 640.0f); put (16, 360.0f);      // Camera size
    packet[28] = 1;                          // The face has a 3D fit
    put (49, -180.0f); put (57, 90.0f);      // Neutral head angles
    put (69, -3.0f);                         // Distance
    juce::DatagramSocket socket;
    check (socket.write ("127.0.0.1", port, packet.data(), (int) packet.size()) == (int) packet.size(), "Face was not sent");
}

// Stands in for facetracker.exe. No camera, no process.
struct FakeCamera
{
    std::atomic<int> starts { 0 }, stops { 0 }, port { 0 }, model { -1 };
    std::atomic<bool> running { false };
    std::atomic<bool> closesAtOnce { false }, seesFace { false };
    std::mutex lock;
    juce::String failure;

    void exitWith (const juce::String& reason)
    {
        { const std::lock_guard guard (lock); failure = reason; }
        running = false;
    }
};

struct FakeHelper final : ManagedOpenSeeFaceProcess
{
    explicit FakeHelper (FakeCamera& c) : camera (c) {}
    bool start (const ManagedOpenSeeFaceProcessConfig& config, juce::String&) override
    {
        ++camera.starts; camera.port = config.targetPort; camera.model = config.model;
        started = true;
        camera.running = ! camera.closesAtOnce;
        if (camera.seesFace) sendFace (config.targetPort);
        if (afterStart) afterStart();
        return true;
    }
    bool stop (int, juce::String&) noexcept override
    {
        if (started) { ++camera.stops; camera.running = false; }
        started = false;
        return true;
    }
    ManagedOpenSeeFaceProcessSnapshot snapshot() const override
    {
        ManagedOpenSeeFaceProcessSnapshot result;
        result.running = started && camera.running;
        if (result.running && exitAfterSnapshot)
            camera.exitWith ("OpenSeeFace exited with code 1.");
        if (started && ! result.running)
        {
            const std::lock_guard guard (camera.lock);
            result.exitCode = 1u;
            result.lastError = camera.failure;
        }
        return result;
    }
    FakeCamera& camera;
    std::function<void()> afterStart;
    bool exitAfterSnapshot = false;
    bool started = false;
};

HeadTrackingConfig webcamConfig()
{
    HeadTrackingConfig config;
    config.enabled = true;
    config.inputSource = webcam;
    config.managedWebcam.cameraIndex = 0;
    config.managedWebcam.cameraName = "Integrated Camera";
    // Any path outside the package skips the check of the real tracker files.
    config.managedWebcam.helperExecutableOverride = juce::File::getSpecialLocation (juce::File::tempDirectory)
        .getChildFile ("fake/Binary/facetracker.exe").getFullPathName();
    return config;
}

void useFakeCamera (HeadTrackingService& service, FakeCamera& camera)
{
    auto& backend = HeadTrackingServiceTestAccess::backend (service);
    backend.listCameras = [] (const juce::String&)
    {
        HeadTrackingCameraListResult list;
        list.devices = { { 0, "Integrated Camera" }, { 1, "Desk Camera" } };
        return list;
    };
    backend.createSource = [&camera]
    {
        return std::make_unique<ManagedOpenSeeFaceSource> (std::make_unique<FakeHelper> (camera));
    };
    backend.startupTimeoutMs = 150;
}

template <typename Type>
Type& child (juce::Component& parent, const char* id)
{
    auto* found = dynamic_cast<Type*> (parent.findChildWithID (id));
    check (found != nullptr, std::string ("Missing control ") + id);
    return *found;
}

juce::String label (juce::Component& parent, const char* id) { return child<juce::Label> (parent, id).getText(); }

void visibleTexts (juce::Component& parent, juce::StringArray& texts)
{
    for (auto* c : parent.getChildren())
    {
        if (! c->isVisible()) continue;
        if (auto* l = dynamic_cast<juce::Label*> (c)) texts.add (l->getText());
        else if (auto* b = dynamic_cast<juce::Button*> (c)) texts.add (b->getButtonText());
        else visibleTexts (*c, texts);
    }
}

// An untranslated sentence: a longer Latin word that is no product name, without any Korean.
bool isEnglishLine (juce::String line)
{
    for (const char* name : { "OpenTrack", "OpenSeeFace", "BRIR", "Integrated Camera" })
        line = line.replace (name, {});
    int letters = 0;
    bool word = false;
    for (auto p = line.getCharPointer(); ! p.isEmpty(); ++p)
    {
        if (*p >= 0xac00 && *p <= 0xd7a3) return false;
        letters = *p < 128 && juce::CharacterFunctions::isLetter (*p) ? letters + 1 : 0;
        word = word || letters >= 4;
    }
    return word;
}

void expectKorean (juce::Component& page, const std::string& what)
{
    juce::StringArray texts;
    visibleTexts (page, texts);
    check (texts.size() > 10, "The page shows no text");
    for (const auto& text : texts)
        for (const auto& line : juce::StringArray::fromLines (text))
            check (! isEnglishLine (line), what + " shows \"" + line.toStdString() + "\"");
}

std::unique_ptr<HeadTrackingMonitorComponent> monitorPage (HeadTrackingService& service, int width = 1000)
{
    auto page = std::make_unique<HeadTrackingMonitorComponent> (
        service, [] { return HeadTrackingMonitorProcessingState {}; }, [] {});
    page->setSize (width, page->getPreferredHeight (width));
    page->refreshFromService();
    return page;
}

HeadTrackingRuntimeSnapshot openTrackSnapshot (double rightCm, double upCm = 0.0, double towardCameraCm = 0.0)
{
    HeadTrackingRuntimeSnapshot s;
    s.config.enabled = true;
    s.config.inputSource = s.source.source = openTrack;
    s.state = State::tracking;
    s.freshness = { Freshness::fresh, FreshnessError::none };
    PoseSample pose;
    pose.sequence = 2; pose.receivedAtSeconds = 1.0;
    pose.pose = { rightCm, upCm, towardCameraCm, 0.0, 0.0, 0.0 };
    s.source.latestPose = pose;
    s.referenceSample = PoseSample {};
    s.hasReferencePose = true;
    s.relativePose = pose.pose;
    return s;
}

// ---- F1, I1 --------------------------------------------------------------------------------

void installWithoutWindows()
{
   #if ! JUCE_WINDOWS
    ScopedFolder folder;
    int progress = 0;
    const auto target = folder.path.getChildFile ("tracker");
    const auto result = installer::install (target, [] { return false; }, [&progress] (int) { ++progress; });
    check (result.failed() && progress == 0 && ! target.exists(), "The install must be refused before any work");
    lacks (result.getErrorMessage(), "인터넷", "install message");
    contains (result.getErrorMessage(), "Windows에서만", "install message");
    contains (result.getErrorMessage(), "OpenTrack", "install message");
   #endif
    // A supplied download still reports its own failure.
    ScopedFolder other;
    int downloads = 0;
    const auto offline = installer::install (other.path.getChildFile ("tracker"), [] { return false; }, [] (int) {},
        [&downloads] (const juce::String&, const juce::File&, juce::int64, const installer::Stop&, const installer::Progress&)
        { ++downloads; return false; });
    check (downloads == 1, "The supplied download was not used");
    contains (offline.getErrorMessage(), "인터넷", "failed download");
}

#if ! JUCE_WINDOWS
void settingsOfferAWorkingInput()
{
    Settings settings;
    auto saved = settings.store.loadMainViewState();
    saved.headTrackingWebcamCameraName = "Office Camera";
    saved.headTrackingWebcamCameraIndex = 3;
    settings.store.saveMainViewState (saved);
    const auto port = freeUdpPort();
    HeadTrackingService service;
    HeadTrackingPreferencesComponent card (settings.store, service);
    card.setSize (620, card.getPreferredHeight (620));

    auto& portBox = child<juce::TextEditor> (card, "head-tracking-port");
    check (portBox.isVisible() && ! portBox.getBounds().isEmpty(), "The port field is not shown");
    check (! child<juce::Button> (card, "head-tracking-webcam-refresh").isVisible(), "The tracker install is still offered");
    juce::StringArray texts;
    visibleTexts (card, texts);
    lacks (texts.joinIntoString ("|"), "다운로드", "settings card");
    contains (texts.joinIntoString ("|"), "UDP over network", "settings card");

    portBox.setText (juce::String (port), false);
    auto& use = child<juce::Button> (card, "head-tracking-enabled");
    use.setToggleState (true, juce::sendNotificationSync);
    auto& apply = child<juce::Button> (card, "head-tracking-apply");
    check (apply.isEnabled(), "The input cannot be applied");
    apply.onClick();
    check (waitFor ([&] { return settings.store.loadMainViewState().headTrackingEnabled; }), "The input was not saved");

    const auto stored = settings.store.loadMainViewState();
    checkText (stored.headTrackingInputSourceId, "opentrack-udp", "saved input");
    check (stored.headTrackingOpenTrackPort == port, "The port was not saved");
    checkText (stored.headTrackingWebcamCameraName, "Office Camera", "camera of the other system");
    check (stored.headTrackingWebcamCameraIndex == 3, "The camera number of the other system was lost");
    check (service.snapshot().state == State::listening, "The input does not listen");
    check (waitFor ([&] { sendOpenTrackPose (port, 12.0); return service.snapshot().state == State::tracking; }),
           "No pose arrived");
    checkNear (service.snapshot().source.latestPose->pose.yawDegrees, 12.0, 0.001, "received yaw");
}
#endif

void openTrackCardAtEveryWidth()
{
    Settings settings;
    HeadTrackingService service;
    HeadTrackingPreferencesComponent card (settings.store, service, openTrack);
    for (int width : { 300, 419, 420, 620, 900 })
    {
        card.setSize (width, card.getPreferredHeight (width));
        juce::Array<juce::Component*> shown;
        for (auto* c : card.getChildren())
            if (c->isVisible()) shown.add (c);
        for (int i = 0; i < shown.size(); ++i)
        {
            check (card.getLocalBounds().contains (shown[i]->getBounds()) && ! shown[i]->getBounds().isEmpty(),
                   "A control is outside the card at width " + std::to_string (width));
            for (int j = i + 1; j < shown.size(); ++j)
                check (! shown[i]->getBounds().intersects (shown[j]->getBounds()),
                       "Controls overlap at width " + std::to_string (width));
        }
    }
}

void windowsChoicesStay()
{
    const auto root = trackingRuntimeRoot();
    const auto home = juce::SystemStats::getEnvironmentVariable ("CFFIXED_USER_HOME", {});
    const auto sandbox = juce::File::isAbsolutePath (home) ? juce::File (home)
        : juce::File::getSpecialLocation (juce::File::tempDirectory);
    check (root.isAChildOf (sandbox), "Tracker lookup escaped the test home");
    const auto executable = ManagedOpenSeeFaceSource::resolveInstallation().executable;
    check (executable.isAChildOf (root) && ! executable.exists(),
           "The missing-tracker case must use a private, empty installation");
    Settings settings;
    HeadTrackingService service;
    HeadTrackingPreferencesComponent card (settings.store, service, webcam);
    card.setSize (620, card.getPreferredHeight (620));
    check (! child<juce::TextEditor> (card, "head-tracking-port").isVisible(), "The hidden input must stay hidden");
    check (! child<juce::ComboBox> (card, "head-tracking-source").isVisible(), "The source choice must stay hidden");
    auto& source = child<juce::ComboBox> (card, "head-tracking-source");
    check (source.getNumItems() == 1, "Only the webcam may be offered");
    for (const char* id : { "head-tracking-webcam-camera", "head-tracking-webcam-refresh", "head-tracking-webcam-quality", "head-tracking-webcam-fps" })
        check (child<juce::Component> (card, id).isVisible(), std::string ("Missing ") + id);
    checkText (child<juce::Button> (card, "head-tracking-webcam-refresh").getButtonText(), ko ("트래커 설치"), "install button");
    contains (label (card, "head-tracking-webcam-helper-status"), "다운로드", "webcam card");
   #if JUCE_WINDOWS
    check (platformHeadTrackingInputSource() == webcam, "Windows must keep the webcam");
   #endif
}

// ---- F3 ------------------------------------------------------------------------------------

void webcamWaitsForAFace()
{
    FakeCamera camera;
    HeadTrackingService service;
    useFakeCamera (service, camera);
    juce::String error;
    const auto started = service.applyConfig (webcamConfig(), error);
    check (started, "Nobody in front of the camera must not be a failure: " + error.toStdString());
    auto now = service.snapshot();
    check (now.state == State::listening && now.source.helperRunning && camera.stops == 0,
           "The helper must keep running and wait");
    const auto page = monitorPage (service);
    contains (label (*page, "head-tracking-monitor-input-message"), "카메라 앞에 앉으면", "waiting text");

    check (waitFor ([&] { sendFace (camera.port); return service.snapshot().state == State::tracking; }),
           "The first face does not start tracking");
    check (camera.starts == 1, "The helper was restarted");

    camera.exitWith ("OpenSeeFace exited with code 1.");
    now = service.snapshot();
    check (now.state == State::error, "An ended helper must show an error");
    page->refreshFromService();
    contains (label (*page, "head-tracking-monitor-input-message"), "멈췄습니다", "ended helper");
}

void webcamThatCannotOpenFails()
{
    FakeCamera camera;
    camera.closesAtOnce = true;
    camera.failure = "OpenSeeFace could not open the selected camera. It may be unavailable or in use by another application.";
    HeadTrackingService service;
    useFakeCamera (service, camera);
    juce::String error;
    check (! service.applyConfig (webcamConfig(), error), "A camera that cannot be opened must fail");
    checkText (error, camera.failure, "reason");
    check (service.snapshot().state == State::error, "The failure is not shown");
}

void webcamExitAfterFirstFaceKeepsOldSource()
{
    FakeCamera active, replacement;
    HeadTrackingService service;
    useFakeCamera (service, active);
    juce::String error;
    auto config = webcamConfig();
    check (service.applyConfig (config, error), "The first camera failed to start");
    const auto before = service.snapshot();

    config.managedWebcam.cameraIndex = 1;
    config.managedWebcam.cameraName = "Desk Camera";
    replacement.seesFace = true;
    for (bool exitAtCutover : { false, true })
    {
        HeadTrackingServiceTestAccess::backend (service).createSource = [&replacement, exitAtCutover]
        {
            auto helper = std::make_unique<FakeHelper> (replacement);
            auto* process = helper.get();
            auto source = std::make_unique<ManagedOpenSeeFaceSource> (std::move (helper));
            process->afterStart = [input = source.get(), process, &replacement, exitAtCutover]
            {
                // Deliver exactly one pose before start() can inspect readiness.
                check (waitFor ([&] { return input->snapshot().receiver.latestPose.has_value(); }),
                       "The candidate did not receive its first pose");
                if (exitAtCutover)
                    process->exitAfterSnapshot = true; // Alive at readiness, gone at handoff.
                else
                    replacement.exitWith ("OpenSeeFace exited with code 1.");
            };
            return source;
        };
        check (! service.applyConfig (config, error), "An exited helper replaced the live camera");
        contains (error, "OpenSeeFace exited", "candidate exit");
        const auto after = service.snapshot();
        check (active.running && active.stops == 0 && after.source.active
               && after.source.boundLoopbackPort == before.source.boundLoopbackPort
               && after.config.managedWebcam.cameraIndex == 0
               && after.referenceGeneration == before.referenceGeneration,
               "A failed camera replacement disturbed the original session");
        check (replacement.stops == replacement.starts.load(), "Failed candidate was not cleaned up");
    }
}

void qualityChangeWithoutAFace()
{
    FakeCamera camera;
    HeadTrackingService service;
    useFakeCamera (service, camera);
    auto config = webcamConfig();
    juce::String error;
    check (service.applyConfig (config, error), "start: " + error.toStdString());
    config.managedWebcam.quality = WebcamTrackingQuality::accuracy;
    check (service.applyConfig (config, error), "quality change: " + error.toStdString());
    check (camera.starts == 2 && camera.stops == 1 && camera.model == 3, "The new quality is not in use");
    check (service.config().managedWebcam.quality == WebcamTrackingQuality::accuracy
           && service.snapshot().state == State::listening, "The new quality must stay and wait for a face");
    // A camera that fails after the change still leaves a clear error.
    camera.closesAtOnce = true;
    config.managedWebcam.quality = WebcamTrackingQuality::performance;
    check (! service.applyConfig (config, error) && service.snapshot().state == State::error, "The failed change is not shown");
    // Switching off still works.
    config.enabled = false;
    check (service.applyConfig (config, error) && service.snapshot().state == State::disabled, "Tracking cannot be switched off");
}

// ---- F4 ------------------------------------------------------------------------------------

void cameraPlaceIsExplained()
{
    HeadTrackingService service;
    const auto page = monitorPage (service);
    HeadTrackingRuntimeSnapshot s;
    s.config = webcamConfig();
    s.state = State::listening;
    HeadTrackingMonitorTestAccess::show (*page, s, {});
    juce::StringArray texts;
    visibleTexts (*page, texts);
    contains (texts.joinIntoString ("|"), "카메라를 얼굴 정면에", "centre card");
    Settings settings;
    HeadTrackingPreferencesComponent card (settings.store, service, webcam);
    HeadTrackingPreferencesTestAccess::trackerInstalled (card);
    contains (label (card, "head-tracking-webcam-helper-status"), "카메라를 얼굴 정면에", "settings card");
    // OpenTrack has its own axes, so the hint would be wrong there.
    HeadTrackingService other;
    texts.clear();
    visibleTexts (*monitorPage (other), texts);
    lacks (texts.joinIntoString ("|"), "카메라를 얼굴 정면에", "centre card with OpenTrack");
}

// ---- F6 ------------------------------------------------------------------------------------

void startupShowsTheSavedInput()
{
    FakeCamera camera;
    HeadTrackingService service;
    useFakeCamera (service, camera);
    juce::WaitableEvent reached, go;
    HeadTrackingStartup startup (service);
    HeadTrackingStartupChecks::beforeApply (startup, [&] { reached.signal(); go.wait (20000); });
    startup.start (webcamConfig());
    const auto workerReached = reached.wait (20000);
    const auto pending = service.snapshot();
    const auto page = monitorPage (service);
    const auto state = label (*page, "head-tracking-monitor-input-state");
    const auto source = label (*page, "head-tracking-monitor-source");
    const auto message = label (*page, "head-tracking-monitor-input-message");
    const auto restart = child<juce::Button> (*page, "head-tracking-monitor-restart").isEnabled();
    go.signal();
    check (workerReached, "The start-up worker did not run");
    check (pending.state == State::listening && pending.config.enabled && pending.config.inputSource == webcam,
           "The start-up is not shown");
    lacks (state, "꺼짐", "state");
    contains (source, "Integrated Camera", "source");
    contains (message, "시작하는 중", "message");
    check (restart, "Restart must be possible");
    check (waitFor ([&] { return service.snapshot().source.helperRunning; }), "The start-up did not finish");
    contains (service.snapshot().statusMessage, "Waiting for a face", "after the start-up");
}

void refusedStartupKeepsTheReason()
{
    HeadTrackingService service;
    {
        HeadTrackingStartup startup (service);
        auto config = webcamConfig();
        config.managedWebcam.cameraIndex = -1;
        config.managedWebcam.cameraName = {};
        startup.start (config);
        waitFor ([&] { return service.snapshot().state == State::error; });
    }
    const auto now = service.snapshot();
    check (now.state == State::error && now.config.enabled && now.config.inputSource == webcam,
           "A refused start looks like a switched off input");
    const auto page = monitorPage (service);
    contains (label (*page, "head-tracking-monitor-input-message"), "선택한 카메라가 없습니다", "reason");
    check (child<juce::Button> (*page, "head-tracking-monitor-restart").isEnabled(), "Restart must be possible");
}

void refusedChangeKeepsTheRunningInput()
{
    HeadTrackingService service;
    HeadTrackingConfig config;
    config.enabled = true;
    config.openTrackPort = 0;
    juce::String error;
    check (service.applyConfig (config, error), error.toStdString());
    auto bad = config;
    bad.openTrackPort = 70000;
    check (! service.applyConfig (bad, error), "Port 70000 must be refused");
    const auto now = service.snapshot();
    check (now.state == State::listening && now.config.openTrackPort == 0, "A refused change stopped the running input");
    // A saved input that is off shows as off.
    HeadTrackingService off;
    config.enabled = false;
    check (off.applyConfig (config, error) && off.snapshot().state == State::disabled, "Off must stay off");
}

void newerRequestsWinOverStartup()
{
    FakeCamera camera;
    HeadTrackingService service;
    useFakeCamera (service, camera);
    juce::WaitableEvent go;
    HeadTrackingStartup startup (service);
    HeadTrackingStartupChecks::beforeApply (startup, [&] { go.wait (20000); });
    startup.start (webcamConfig());

    // Restart pressed while the start-up is still queued: it means the saved webcam.
    const auto restarted = service.restartInputRequest (service.reserveConfigRequest());
    const auto afterRestart = service.snapshot();
    // Then the user switches tracking off.
    auto off = webcamConfig();
    off.enabled = false;
    juce::String error;
    const auto switchedOff = service.applyConfig (off, error);
    go.signal();
    startup.shutdown();
    check (restarted.succeeded() && afterRestart.config.inputSource == webcam && afterRestart.source.helperRunning,
           "The restart lost the saved webcam: " + restarted.error.toStdString());
    check (switchedOff && service.snapshot().state == State::disabled && ! camera.running && camera.starts == 1,
           "The old start-up came back after switching off");
}

// ---- F7 ------------------------------------------------------------------------------------

void errorsAreKorean()
{
    // Every message the service, its receivers and the helper can produce.
    const char* const errors[] {
        "Built-in camera tracking files are incomplete or changed.",
        "OpenSeeFace executable does not exist: C:\\Program Files\\facetracker.exe",
        "Select the packaged OpenSeeFace Binary/facetracker.exe.",
        "OpenSeeFace model directory does not exist: C:\\models",
        "OpenSeeFace model file is missing: C:\\models\\lm_model2_opt.onnx",
        "Managed OpenSeeFace is currently supported only on Windows.",
        "No camera is selected for the built-in webcam.",
        "Head tracking requires a UDP port from 0 to 65535, a stale timeout from 50 to 5000 ms, a webcam frame rate from 1 to 240 FPS, and a selected camera for managed webcam input.",
        "OpenSeeFace numeric configuration is outside the supported range.",
        "A newer head tracking configuration request superseded this request.",
        "OpenSeeFace could not open the selected camera. It may be unavailable or in use by another application.",
        "OpenSeeFace exited with code 1.",
        "OpenSeeFace exited before producing a valid pose.",
        "OpenSeeFace camera listing timed out.",
        "OpenSeeFace camera listing exited with code 3.",
        "OpenSeeFace did not report any cameras.",
        "Could not enumerate managed-webcam cameras.",
        "Select a camera from the current camera list before applying.",
        "The selected camera index and name no longer match the current camera list. Refresh and select it again.",
        "The saved camera named ''Integrated Camera'' is not currently available. Select a camera again.",
        "More than one camera has the saved name ''Integrated Camera''. Select the intended camera explicitly.",
        "Managed webcam helper or loopback receiver is not running.",
        "OpenTrack receiver is not listening.",
        "Could not bind OpenTrack UDP receiver to 127.0.0.1:4242.",
        "OpenTrack UDP receiver is still stopping.",
        "Could not bind an ephemeral OpenSeeFace UDP port on 127.0.0.1.",
        "Pose timing or values are invalid",
        "Managed webcam reconfiguration failed; the previous configuration was restored: OpenSeeFace exited with code 1.",
        "Managed webcam reconfiguration failed: OpenSeeFace exited with code 1. Rollback also failed: OpenSeeFace exited with code 1.",
        "Could not replace the previous OpenSeeFace source: OpenSeeFace did not stop within the requested timeout; ",
        "Could not start the OpenSeeFace process: Access is denied. (5)",
        "A sentence that nobody has translated yet"
    };
    HeadTrackingService service;
    const auto page = monitorPage (service);
    for (const auto* error : errors)
    {
        HeadTrackingRuntimeSnapshot s;
        s.config.enabled = true;
        s.config.inputSource = webcam;
        s.config.managedWebcam.cameraName = "Integrated Camera";
        s.state = State::error;
        s.statusMessage = s.source.lastError = error;
        HeadTrackingMonitorTestAccess::show (*page, s, {});
        expectKorean (*page, error);
        auto& message = child<juce::Label> (*page, "head-tracking-monitor-input-message");
        check (message.getText().isNotEmpty(), std::string ("No text for ") + error);
        checkText (message.getTooltip(), error, "original in the tooltip");
    }
    contains (trackingErrorText (errors[10]), "다른 앱을 닫", "camera in use");
    contains (trackingErrorText (errors[19]), "Integrated Camera", "missing camera");
    contains (trackingErrorText (errors[23]), "4242", "busy port");
    contains (trackingErrorText (errors[27]), "되돌렸습니다", "rollback");
    // Korean text from other parts of the app passes unchanged.
    checkText (trackingErrorText (ko ("설치 취소됨")), ko ("설치 취소됨"), "Korean text");
    check (trackingErrorText ({}).isEmpty() && trackingStatusText ({}).isEmpty(), "Empty text must stay empty");
}

void processingTextsAreKorean()
{
    // Texts of MainComponent, AudioEngine and SharedTrackingPosePolicy for the processing card.
    const char* const details[] {
        "This processing mode does not follow head movement.",
        "Renderer is selected. This Stereo XTC bank is retained but does not process playback; pose monitoring remains available.",
        "The five-position tracking filter bank is not generated.",
        "The five-position lateral bank is not ready; the current audio state is held.",
        "Generating the replacement Head Tracking bank; audio remains protected until Centre is ready.",
        "Load a measured lateral BRIR bundle to enable audible tracking.",
        "Saved five-position FIR bank restored; active L-C.",
        "Filter bank generation failed; XTC filters were cleared and output remains safely bypassed.",
        "Filter bank generation failed; the last audible filter is held.",
        "Holding the current filter until the pending FIR transition finishes.",
        "Holding the current filter; warmed transition to the regenerated C filter is in progress.",
        "C filter ready; sit at centre, face forward, and press Recenter.",
        "Holding the current FIR until clean bypass is reached.",
        "Holding C; enable XTC bypass for the latency-changing L-C FIR.",
        "Holding C; preparing L-C filter.",
        "Prepared filter unavailable; holding the current FIR.",
        "Holding C; finishing the current FIR transition before L-C.",
        "Holding C; audio geometry changed, re-preparing L-C.",
        "Holding C; warmed old-to-new transition to L-C is in progress.",
        "Holding C; the requested FIR transition was cancelled.",
        "Active filter L-C (XTC bypassed).",
        "Active filter L-C; warmed old-to-new FIR transition requested.",
        "Active filter L-C; old-to-new FIR transition complete.",
        "Waiting for clean bypass before installing the prepared Head Tracking FIR.",
        "Waiting for the active FIR to finish fading into clean bypass.",
        "Holding the previous FIR; enable XTC bypass to install the prepared Head Tracking FIR.",
        "Holding the previous bank while the regenerated centre filter is prepared or transitioned.",
        "Head tracking is disabled; centre (C) filter is active.",
        "Head tracking is disabled; returning to centre (C) through the normal FIR transition.",
        "Holding C; sit at centre, face forward, and press Recenter.",
        "Holding C; pose is missing or stale.",
        "Holding C; a fresh pose and Recenter reference are required.",
        "Holding C; valid yaw in degrees is required.",
        "Holding C; A valid lateral range is required.",
        "Holding C; calibrate a known rightward displacement in Head Tracking > Geometry & calibration; the tracker or coordinate version changed.",
        "Holding C; valid calibrated lateral coordinates are required.",
        "Holding C; non-finite pose was rejected.",
        "Holding C; lateral selector rejected the pose sequence or configuration.",
        "Holding C; lateral position 1.32 is outside the configured tracking range.",
        "Holding C; waiting for a confirmed lateral anchor.",
        "Target L-C | normalized lateral -0.52 | holding current filter until preparation/transition.",
        "Active L-C | normalized yaw -0.52",
        "Unified Renderer holds its compiled XTC position. Live XTC bank switching is not connected to the compiled Scene plan; use static XTC for this renderer.",
        "Pose-adaptive Stereo XTC: rotation + estimated head-centre translation; current H and current C are published together.",
        "Pose-adaptive Stereo XTC holds the last valid filters: fresh pose, Recenter, webcam estimated-width scale and stable negative-depth PnP are required; range +/-15 cm.",
        "Pose-adaptive Stereo XTC: current BRIR + current XTC, atomic H*C | lateral/fore-aft +/-15 cm (camera scale estimated) | requests 31; prepared 30; applied 29; rejected 1; worker failures 0 | effective acoustic size 17.50 cm (BRIR-donor estimate/manual prior, not anatomy) | ",
        "Modelled BRIR: 2702 HRTF directions / 24 emission + 8 late ports | pose requests 31; prepared 30; applied 29; rejected 1; worker failures 0",
        "Spatial bypass: named PCM -> output RC; headphone FL/FR only, with independently enabled headphone EQ. BRIR/XTC/makeup off.",
        "Downmix OFF: named FL/FR PCM or decoded BED only; other BED channels and dynamic objects are excluded. No identified FL/FR means silence.",
        "Tracking off; returning the Scene C bank to centre. World-locked field rotation is independent of C availability.",
        "C held; face forward and Recenter. World-locked field rotation is independent of C availability.",
        "C held; tracking pose is missing, stale or unsequenced. World-locked field rotation is independent of C availability.",
        "C held; pose is outside the calibrated bank coverage or selector rejected it. World-locked field rotation is independent of C availability.",
        "Scene C target L-C | normalized lateral -0.52 World-locked field rotation is independent of C availability.",
        "Physical C is held; bank tracking is off, stale, bypassed or preparing. World-locked field rotation is independent of C availability.",
        "Physical C is held; this Scene seed does not match the current five-cell bank. World-locked field rotation is independent of C availability.",
        "Head tracking is off; the model stays facing forward.",
        "Face forward and press Recenter to start aligned head tracking.",
        "Tracking input is missing or stale; the last head direction is held.",
        "Sound sources and the virtual room stay in place while your head turns.\nActive L-C | normalized yaw -0.52\nModelled BRIR: 5 HRTF directions / 24 emission + 8 late ports | pose requests 1; prepared 1; applied 1; rejected 0; worker failures 0"
    };
    const char* const alignments[] {
        "Waiting for fresh tracking input.",
        "Sit at the listening center and press Recenter.",
        "Outside the calibrated range; the current filter is held.",
        "Referenced yaw motion.",
        "Estimated head-centre lateral motion; ears are not measured.",
        "Calibrated lateral motion.",
        "Pose matches the measured lateral bundle.",
        "Fixed listening centre. Recenter defines forward; moving your head sideways is not modelled.",
        "Field rotation keeps its listening centre. Physical C follows only the measured lateral axis or the selected Shared axis; unsupported translation is not synthesized.",
        "Face forward at the reference seat, Recenter, then move gently within +/-15 cm. Camera head-centre scale is estimated from the BRIR donor/manual prior, not measured ear anatomy. Virtual speaker range is assumed."
    };
    const char* const headrooms[] {
        "Fixed RMS: inactive (legacy policy)",
        "Fixed RMS / input ceiling unavailable: No active filters.",
        "Fixed makeup: preparing changed filters; all programme outputs wait",
        "Fixed makeup: prepared with headphone EQ; playback continues through the filter transition.",
        "Fixed makeup: retained previous headphone EQ calibration after candidate failure.",
        "Fixed makeup: 3.25 dB (common gain including TR; TR excluded from reference estimate)\nInput gain recommendation: Playback > Input source volume.",
        "Preamp -6.0 dB | Worst-case estimate -4.25 dB\nInformational only. Check Runtime Peak on the Process tab."
    };
    HeadTrackingService service;
    const auto page = monitorPage (service);
    const auto show = [&] (const char* detail, const char* alignment, const char* headroom)
    {
        HeadTrackingMonitorProcessingState p;
        p.trackingMode = p.filtersReady = true;
        p.modeName = "World-locked field / physical speaker XTC bank";
        p.detail = detail; p.alignmentDetail = alignment; p.headroomDetail = headroom;
        HeadTrackingMonitorTestAccess::show (*page, openTrackSnapshot (1.0), p);
        expectKorean (*page, std::string (detail) + " / " + alignment + " / " + headroom);
        for (const auto* id : { "head-tracking-monitor-processing-detail", "head-tracking-monitor-headroom-detail" })
            for (const auto& line : juce::StringArray::fromLines (child<juce::Label> (*page, id).getTooltip()))
                check (! isEnglishLine (line), std::string ("Tooltip of ") + id + " shows \"" + line.toStdString() + "\"");
    };
    for (const auto* text : details) show (text, "", "");
    for (const auto* text : alignments) show ("", text, "");
    for (const auto* text : headrooms) show ("", "", text);

    // The numbers of the original sentence survive.
    contains (trackingStatusText (details[40]), "L-C", "target cell");
    contains (trackingStatusText (details[40]), "좌우 위치 -0.52", "target position");
    contains (trackingStatusText (details[45]), "31", "requests");
    contains (trackingStatusText (details[45]), "적용 29", "applied");
    contains (trackingStatusText (headrooms[5]), "3.25 dB", "makeup gain");
    contains (trackingStatusText (headrooms[6]), "-6.0 dB", "preamp");
    contains (trackingStatusText (headrooms[6]), "-4.25 dB", "estimate");
}

void oldAnglesAreMarkedInKorean()
{
    HeadTrackingService service;
    const auto page = monitorPage (service);
    auto s = openTrackSnapshot (1.0);
    s.state = State::stale;
    s.freshness = { Freshness::stale, FreshnessError::none };
    s.statusMessage = "Pose data is stale";
    HeadTrackingMonitorTestAccess::show (*page, s, {});
    juce::StringArray texts;
    visibleTexts (*page, texts);
    contains (texts.joinIntoString ("|"), "마지막 원본 절대 각도", "stale angles");
    lacks (texts.joinIntoString ("|"), "Last ", "stale angles");
    expectKorean (*page, "stale input");
}

// ---- F10 -----------------------------------------------------------------------------------

void missingPositionLeavesTheAxesReadable()
{
    HeadTrackingService service;
    // Axis lines are lighter than any text on the card.
    const auto isText = [] (const juce::Image& image, int x, int y)
    { return image.getBounds().contains (x, y) && image.getPixelAt (x, y).getPerceivedBrightness() < 0.45f; };
    for (int width : { 500, 680, 1000, 1053, 1400 })
    {
        const auto page = monitorPage (service, width);
        auto& card = child<juce::Component> (*page, "head-tracking-monitor-position");
        const auto missing = card.createComponentSnapshot (card.getLocalBounds(), true, 1.0f);
        // A head far outside both plots leaves only the axes and their labels.
        HeadTrackingMonitorTestAccess::show (*page, openTrackSnapshot (150.0, 150.0, 150.0), {});
        const auto axes = card.createComponentSnapshot (card.getLocalBounds(), true, 1.0f);

        // The numbers above and the notes below the plots change as well.
        const auto canvas = card.getLocalBounds().withTrimmedTop (70).withTrimmedBottom (136);
        // The left or upper half, then the other one, each has to carry the text.
        const auto stacked = card.getWidth() < 500;
        int text[2] {}, covered = 0;
        for (int y = 0; y < missing.getHeight(); ++y)
            for (int x = 0; x < missing.getWidth(); ++x)
            {
                if (! canvas.contains (x, y) || ! isText (missing, x, y) || isText (axes, x, y)) continue;
                ++text[stacked ? (y > missing.getHeight() / 2) : (x > missing.getWidth() / 2)];
                for (int dy = -2; dy <= 2; ++dy)
                    for (int dx = -2; dx <= 2; ++dx)
                        if (isText (axes, x + dx, y + dy)) { ++covered; dx = dy = 3; }
            }
        check (covered == 0, "The text covers an axis label at width " + std::to_string (width) + " ("
               + std::to_string (covered) + " pixels)");
        check (text[0] > 20 && text[1] > 20, "The text is missing in a plot at width " + std::to_string (width) + " ("
               + std::to_string (text[0]) + ", " + std::to_string (text[1]) + " pixels)");
    }
}

// ---- F8, F9, I8 ----------------------------------------------------------------------------

void guidePoseBeyondFifteenCentimetres()
{
    const shared_dummy_head::TrackingSettings settings;
    const measurement_ui::BrirPoseGoal goal { 15.0, 0.0, 0.0 };
    const auto reading = [&] (double cm)
    {
        const auto pose = trackedListenerPose (openTrackSnapshot (cm), settings);
        check (pose.has_value(), "No guide pose at " + std::to_string (cm) + " cm");
        return measurement_ui::BrirPose::fromListener (*pose);
    };
    for (double cm : { 12.5, 14.9, 15.5, 16.0, 17.9 })
    {
        checkNear (reading (cm).x, cm, 0.001, "guide position");
        check (goal.correction (reading (cm)).isEmpty(), "Within 3 cm of the target must be accepted");
    }
    contains (goal.correction (reading (19.0)), "왼쪽으로 4", "too far right");
    contains (goal.correction (reading (11.0)), "오른쪽으로 4", "too far left");
    // The headphone filter model keeps its own limit.
    check (sceneListenerPose (openTrackSnapshot (14.9), settings).has_value(), "14.9 cm is inside the filter range");
    check (! sceneListenerPose (openTrackSnapshot (15.5), settings).has_value(), "15.5 cm is outside the filter range");
    // Without a pose or a centre there is still nothing to guide.
    auto lost = openTrackSnapshot (1.0);
    lost.state = State::stale; lost.freshness = { Freshness::stale, FreshnessError::none };
    check (! trackedListenerPose (lost, settings).has_value(), "A lost pose must not guide");
    lost = openTrackSnapshot (std::numeric_limits<double>::quiet_NaN());
    check (! trackedListenerPose (lost, settings).has_value(), "An invalid pose must not guide");
}

void stillPoseAtAnyRate()
{
    constexpr double hold = 0.5;
    for (double rate : { 2.5, 5.0, 7.0, 7.5, 9.0, 10.0, 15.0, 24.0, 30.0, 60.0 })
        for (double phase : { 0.0, 0.013, 0.031 })
        {
            // The page looks 15 times per second at the newest pose.
            std::vector<PoseSample> samples;
            double acceptedAt = -1.0;
            for (int tick = 0; tick < 60 && acceptedAt < 0.0; ++tick)
            {
                const auto now = phase + tick / 15.0;
                PoseSample pose;
                pose.sequence = (std::uint64_t) std::floor (now * rate) + 1;
                pose.receivedAtSeconds = (double) (pose.sequence - 1) / rate;
                if (samples.empty() || samples.back().sequence != pose.sequence) samples.push_back (pose);
                if (coversStabilityWindow (samples, hold)) acceptedAt = now;
            }
            check (acceptedAt >= hold && acceptedAt <= 1.0, "Still pose at " + std::to_string (rate)
                   + " per second accepted after " + std::to_string (acceptedAt) + " s");
            check (samples.back().receivedAtSeconds - samples.front().receivedAtSeconds >= hold, "Window too short");
            check (samples.size() < 3 || samples.back().receivedAtSeconds - samples[1].receivedAtSeconds < hold,
                   "Older poses than needed were kept");
        }
    // A movement inside the period stays in the list, so the page can refuse it.
    std::vector<PoseSample> samples;
    for (int i = 0; i <= 15; ++i)
    {
        PoseSample pose;
        pose.receivedAtSeconds = i / 15.0;
        pose.pose.yawDegrees = i == 9 ? 20.0 : 0.0;
        samples.push_back (pose);
        coversStabilityWindow (samples, hold);
    }
    bool moved = false;
    for (const auto& s : samples) moved = moved || s.pose.yawDegrees > 10.0;
    check (moved, "The movement 0.4 s ago was forgotten");
    samples.clear();
    check (! coversStabilityWindow (samples, hold), "No pose is not a still pose");
}

void slowCameraKeepsItsPose()
{
    FakeCamera camera;
    HeadTrackingService service;
    useFakeCamera (service, camera);
    camera.seesFace = true;
    juce::String error;
    for (const auto& [fps, timeout, expected] : { std::array { 1, 250, 2500 }, std::array { 2, 250, 1250 }, std::array { 3, 250, 834 },
                                                  std::array { 10, 250, 250 }, std::array { 30, 250, 250 }, std::array { 30, 50, 84 },
                                                  std::array { 2, 4000, 4000 } })
    {
        auto config = webcamConfig();
        config.managedWebcam.requestedFramesPerSecond = fps;
        config.staleTimeoutSeconds = timeout * 0.001;
        check (service.applyConfig (config, error), error.toStdString());
        checkNear (service.config().staleTimeoutSeconds * 1000.0, expected, 0.01, std::to_string (fps) + " FPS");
    }
    // OpenTrack has no target rate, so its timeout stays.
    HeadTrackingService other;
    HeadTrackingConfig udp;
    udp.enabled = true; udp.openTrackPort = 0; udp.staleTimeoutSeconds = 0.05;
    udp.managedWebcam.requestedFramesPerSecond = 1;
    check (other.applyConfig (udp, error), error.toStdString());
    checkNear (other.config().staleTimeoutSeconds, 0.05, 1.0e-9, "OpenTrack timeout");

    // The card says so and stores the longer time.
    Settings settings;
    HeadTrackingPreferencesComponent card (settings.store, service, webcam);
    auto resolved = webcamConfig();
    resolved.staleTimeoutSeconds = 1.25;
    HeadTrackingPreferencesTestAccess::finishApply (card, resolved);
    contains (HeadTrackingPreferencesTestAccess::message (card), "1250 ms로 늘렸습니다", "longer timeout");
    checkNear (settings.store.loadMainViewState().headTrackingStaleTimeoutMs, 1250.0, 0.01, "saved timeout");
    checkNear (child<juce::TextEditor> (card, "head-tracking-stale-timeout").getText().getDoubleValue(), 1250.0, 0.01, "shown timeout");
    HeadTrackingPreferencesTestAccess::finishApply (card, resolved);
    lacks (HeadTrackingPreferencesTestAccess::message (card), "늘렸습니다", "unchanged timeout");
}

const Suite suite { "tracking", {
    { "install_without_windows", installWithoutWindows },
   #if ! JUCE_WINDOWS
    { "settings_offer_a_working_input", settingsOfferAWorkingInput },
   #endif
    { "opentrack_card_at_every_width", openTrackCardAtEveryWidth },
    { "windows_choices_stay", windowsChoicesStay },
    { "webcam_waits_for_a_face", webcamWaitsForAFace },
    { "webcam_that_cannot_open_fails", webcamThatCannotOpenFails },
    { "webcam_exit_after_first_face_keeps_old_source", webcamExitAfterFirstFaceKeepsOldSource },
    { "quality_change_without_a_face", qualityChangeWithoutAFace },
    { "camera_place_is_explained", cameraPlaceIsExplained },
    { "startup_shows_the_saved_input", startupShowsTheSavedInput },
    { "refused_startup_keeps_the_reason", refusedStartupKeepsTheReason },
    { "refused_change_keeps_the_running_input", refusedChangeKeepsTheRunningInput },
    { "newer_requests_win_over_startup", newerRequestsWinOverStartup },
    { "errors_are_korean", errorsAreKorean },
    { "processing_texts_are_korean", processingTextsAreKorean },
    { "old_angles_are_marked_in_korean", oldAnglesAreMarkedInKorean },
    { "missing_position_leaves_the_axes_readable", missingPositionLeavesTheAxesReadable },
    { "guide_pose_beyond_fifteen_centimetres", guidePoseBeyondFifteenCentimetres },
    { "still_pose_at_any_rate", stillPoseAtAnyRate },
    { "slow_camera_keeps_its_pose", slowCameraKeepsItsPose }
} };
}
