// SPDX-License-Identifier: AGPL-3.0-only
#include "AppTest.h"
#include "MeasurementComponent.h"
#include "OmnidirectionalMeasurementComponent.h"
#include "LayoutSweepMeasurementComponent.h"
#include "Audio/AudioDeviceRecovery.h"
#include "Brir/BrirConditioning.h"
#include "HeadTracking/PoseStabilityWindow.h"
#include "Persistence/UxLabProfile.h"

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
#include <algorithm>
#include <array>
#include <memory>
#include <utility>

using namespace sparc::test;
namespace xtc
{
namespace
{
using namespace measurements;
using Pass = BrirMeasurementProcessor::MeasurementPassResult;

// Stands in for the system devices. No real device is opened.
struct MockDevice final : juce::AudioIODevice
{
    MockDevice (const juce::String& name, const juce::String& type) : juce::AudioIODevice (name, type) {}
    ~MockDevice() override { stop(); }
    static juce::StringArray names (const char* prefix, int count)
    {
        juce::StringArray result;
        for (int i = 0; i < count; ++i) result.add (prefix + juce::String (i + 1));
        return result;
    }
    juce::StringArray getOutputChannelNames() override { return names ("Out ", 2); }
    juce::StringArray getInputChannelNames() override { return names ("In ", 4); }
    juce::Array<double> getAvailableSampleRates() override { return { 48000.0 }; }
    juce::Array<int> getAvailableBufferSizes() override { return { 480 }; }
    int getDefaultBufferSize() override { return 480; }
    juce::String open (const juce::BigInteger& i, const juce::BigInteger& o, double, int) override
    { inputs = i; outputs = o; opened = true; return {}; }
    void close() override { stop(); opened = false; }
    bool isOpen() override { return opened; }
    void start (juce::AudioIODeviceCallback* c) override { if (c) c->audioDeviceAboutToStart (this); callback = c; }
    void stop() override { if (auto* c = std::exchange (callback, nullptr)) c->audioDeviceStopped(); }
    bool isPlaying() override { return callback != nullptr; }
    juce::String getLastError() override { return {}; }
    int getCurrentBufferSizeSamples() override { return 480; }
    double getCurrentSampleRate() override { return 48000.0; }
    int getCurrentBitDepth() override { return 32; }
    juce::BigInteger getActiveOutputChannels() const override { return outputs; }
    juce::BigInteger getActiveInputChannels() const override { return inputs; }
    int getOutputLatencyInSamples() override { return 0; }
    int getInputLatencyInSamples() override { return 0; }
    juce::BigInteger inputs, outputs;
    bool opened = false;
    juce::AudioIODeviceCallback* callback = nullptr;
};
struct MockDevices final : juce::AudioIODeviceType
{
    explicit MockDevices (const juce::String& type) : juce::AudioIODeviceType (type) {}
    void scanForDevices() override {}
    juce::StringArray getDeviceNames (bool) const override { return present; }
    // The driver reports a new device list.
    void change (juce::StringArray names) { present = std::move (names); callDeviceChangeListeners(); }
    static juce::StringArray all() { return { "Interface", "Speakers", "Microphone", "Other microphone",
                                              "Speakers (USB Audio)", "Microphone (USB Audio)", "Microphone (Webcam)" }; }
    juce::StringArray present = all();
    int getDefaultDeviceIndex (bool) const override { return 0; }
    int getIndexOfDevice (juce::AudioIODevice*, bool) const override { return 0; }
    bool hasSeparateInputsAndOutputs() const override { return true; }
    juce::AudioIODevice* createDevice (const juce::String& output, const juce::String& input) override
    { return new MockDevice (output.isNotEmpty() ? output : input, getTypeName()); }
};
struct MockManager final : juce::AudioDeviceManager
{
    juce::String type = "CoreAudio";
    void createAudioDeviceTypes (juce::OwnedArray<juce::AudioIODeviceType>& types) override { types.add (new MockDevices (type)); }
};

struct Host
{
    ScopedFolder folder;
    juce::ApplicationProperties properties;
    MockManager manager;
    MeasurementAudioEngine engine { MeasurementAudioEngine::ExternalProcessingTag {} };
    std::unique_ptr<AppStateStore> store;
    Host()
    {
        juce::PropertiesFile::Options options;
        options.applicationName = "measureui-" + juce::Uuid().toString();
        options.osxLibrarySubFolder = "Application Support";
        options.filenameSuffix = "settings";
        options.folderName = folder.path.getFullPathName();
        properties.setStorageParameters (options);
        store = std::make_unique<AppStateStore> (properties, folder.path);
        engine.attachToExternalDeviceManager (manager);
        engine.setProcessorOutputChannelCount (1);
    }
    void open (const juce::String& input, const juce::String& output, int firstInput = 0, int inputCount = 2)
    {
        if (manager.getCurrentAudioDevice() == nullptr) manager.initialise (4, 2, nullptr, false);
        auto setup = manager.getAudioDeviceSetup();
        setup.inputDeviceName = input;
        setup.outputDeviceName = output;
        setup.sampleRate = 48000;
        setup.bufferSize = 480;
        setup.useDefaultInputChannels = setup.useDefaultOutputChannels = false;
        setup.inputChannels.clear();
        setup.inputChannels.setRange (firstInput, inputCount, true);
        setup.outputChannels.setRange (0, 2, true);
        const auto error = manager.setAudioDeviceSetup (setup, true);
        check (error.isEmpty() && manager.getCurrentAudioDevice() != nullptr, "mock device: " + error.toStdString());
    }
    void change (const juce::String& input, int inputCount = 4)
    {
        open (input, "Interface", 0, inputCount);
        manager.dispatchPendingMessages();
    }
    juce::String openInput() { return manager.getCurrentAudioDevice() ? manager.getAudioDeviceSetup().inputDeviceName : juce::String(); }
    // A real unplug: JUCE opens a default device until AudioDeviceRecovery closes it, as in the app.
    std::unique_ptr<AudioDeviceRecovery> recovery;
    double serviceTime = 0;
    void list (juce::StringArray names)
    {
        dynamic_cast<MockDevices&> (*manager.getAvailableDeviceTypes()[0]).change (std::move (names));
        manager.dispatchPendingMessages();
    }
    void unplug()
    {
        if (recovery == nullptr)
        {
            recovery = std::make_unique<AudioDeviceRecovery> (manager);
            recovery->start();
            serviceTime = juce::Time::getMillisecondCounterHiRes();
        }
        auto names = MockDevices::all();
        names.removeString ("Interface");
        list (names);
        check (openInput() == "Speakers", "no default device was opened: " + openInput().toStdString());
    }
    void recover (const juce::String& expected)
    {
        for (int i = 0; i < 100 && openInput() != expected; ++i)
        {
            recovery->audioCallback();
            recovery->service (serviceTime += 500, true);
            manager.dispatchPendingMessages();
        }
        check (openInput() == expected, "recovery left " + openInput().toStdString());
    }
    void replug()
    {
        list (MockDevices::all());
        recover ("Interface");
    }
};

// Runs the messages that were already waiting.
void settle()
{
   #if JUCE_MAC || JUCE_WINDOWS
    auto done = std::make_shared<bool> (false);
    check (juce::MessageManager::callAsync ([done] { *done = true; }), "could not post message-loop barrier");
    const auto end = juce::Time::getMillisecondCounterHiRes() + 60000;
    while (! *done && juce::Time::getMillisecondCounterHiRes() < end)
    {
       #if JUCE_MAC
        CFRunLoopRunInMode (kCFRunLoopDefaultMode, 0.005, false);
       #else
        MSG message {};
        if (PeekMessageW (&message, nullptr, 0, 0, PM_REMOVE))
        {
            if (message.message == WM_QUIT)
            {
                PostQuitMessage ((int) message.wParam);
                break;
            }
            TranslateMessage (&message);
            DispatchMessageW (&message);
        }
        else
            MsgWaitForMultipleObjects (0, nullptr, FALSE, 5, QS_ALLINPUT);
       #endif
    }
    check (*done, "JUCE message-loop barrier did not run");
   #endif
}

std::string inputText (std::array<int, 2> inputs)
{
    return std::to_string (inputs[0] + 1) + "," + std::to_string (inputs[1] + 1);
}

// A visible text of the page that is not cut off.
bool shows (juce::Component& page, const juce::String& text)
{
    for (auto* child : page.getChildren())
    {
        if (! child->isVisible()) continue;
        if (auto* label = dynamic_cast<juce::Label*> (child); label != nullptr && label->getText().contains (text))
        {
            const auto area = label->getBorderSize().subtractedFrom (label->getLocalBounds());
            juce::AttributedString full (label->getText());
            full.setFont (label->getFont());
            juce::TextLayout layout;
            layout.createLayout (full, (float) juce::jmax (1, area.getWidth()));
            check (layout.getHeight() <= (float) area.getHeight() + 1.0f, "text cut off: " + label->getText().toStdString());
            return true;
        }
        if (shows (*child, text)) return true;
    }
    return false;
}

struct ExportOutcome
{
    int calls = 0;
    bool succeeded = false;
    juce::String message;
    juce::File folder;
    std::function<void (bool, juce::String, juce::File)> report()
    {
        return [this] (bool ok, juce::String text, juce::File directory)
        { ++calls; succeeded = ok; message = text; folder = directory; };
    }
    // The save itself runs on a worker and answers through the message loop.
    void wait()
    {
       #if JUCE_MAC
        // A watchdog. Earlier cases leave messages that are handled first.
        const auto end = juce::Time::getMillisecondCounterHiRes() + 60000;
        while (calls == 0 && juce::Time::getMillisecondCounterHiRes() < end)
            CFRunLoopRunInMode (kCFRunLoopDefaultMode, 0.005, false);
       #endif
    }
};

Pass captured (int side, int offset, float amplitude = 0.5f)
{
    Pass p;
    p.available = true;
    p.directChannel = side;
    p.sampleRate = 48000;
    p.directPeakSample = 700 + offset;
    p.sweepOriginSample = 500;
    p.sweepRangeHz = std::array { 5., 21600. };
    for (int ear = 0; ear < 2; ++ear)
    {
        auto& x = p.deconvolvedResponses[(size_t) ear];
        x.resize (9000);
        x[(size_t) (p.directPeakSample + (side == ear ? 0 : 13))] = amplitude * (side == ear ? 1.f : 0.5f);
    }
    return BrirMeasurementProcessor::rebuildPassFinalStage (p, {});
}

void package()
{
    ScopedFolder folder;
    auto layout = spatial::makeLayout (spatial::LayoutKind::stereo);
    LayoutSweepSettings settings;
    settings.durationSeconds = 3 * 0.1;
    const auto q = prepareLayoutSweepSequence (layout, { { "FL", 0, -2 }, { "FR", 1, 2 } }, settings);
    const auto dir = folder.path.getChildFile ("sweep");
    juce::String error;
    check (q && exportLayoutSweepPackage (q, dir, error), "package export");
    const auto loaded = loadLayoutSweepPackage (dir, error);
    check (loaded && loaded.eventSignals == q.eventSignals, "package reload: " + error.toStdString());
    check (dir.getChildFile ("reference-marker.wav").appendText ("changed"), "change marker");
    check (! loadLayoutSweepPackage (dir, error), "altered marker accepted");
}

void groupedCalibration()
{
    ScopedFolder folder;
    const auto file = folder.path.getChildFile ("grouped.cal");
    const auto parse = [&] (const juce::String& line)
    {
        check (file.replaceWithText (line + "\n20000 2.5 0\n"), "write calibration");
        return loadMicrophoneCalibrationFile (file);
    };
    for (auto line : { "1 125  -2.0", "12 125.5\t-1", "123 099 +3", "1 000 0", "2 121 -0.2 -20",
                       "+1 125 -2.0", "+123 099 +3", "-1 125 -2.0" })
    {
        const auto result = parse (line);
        check (! result && result.error.contains (juce::String::fromUTF8 ("천 단위")), "grouped frequency accepted: " + std::string (line));
    }
    for (auto space : { 0x00a0, 0x202f })
        check (! parse (juce::String ("1 125 -2.0").replaceSection (1, 1, juce::String::charToString ((juce::juce_wchar) space))),
               "nonbreaking space split frequency");
    for (auto line : { "1\t125\t-2.0", "+1\t125\t-2.0" })
    {
        const auto columns = parse (line);
        check (columns && columns.profile->points.front().levelDb == 125, "unambiguous calibration columns rejected");
    }
    const auto normal = parse ("1125 -2.0 0");
    check (normal && normal.profile->points.front().frequencyHz == 1125, "plain frequency rejected");
}

void visibleLevel (juce::Component& page, juce::Component& button)
{
    auto* label = dynamic_cast<juce::Label*> (button.getParentComponent()->findChildWithID ("measurement.playedLevel"));
    check (label && label->isVisible() && label->getHeight() >= 36 && label->getBottom() <= button.getY(),
           "no visible warning above start");
    const auto text = label->getText();
    check (text.contains ("-18") && text.contains ("dBFS") && text.contains (juce::String::fromUTF8 ("청취")),
           "missing measurement gain or volume warning");
    check (page.getWidth() > 0, "empty page");
}
}

struct MeasurementStereoWorkflowTestAccess
{
    using Page = MeasurementComponent;
    struct Fixture : Host
    {
        Page page { *store, engine, Page::PageMode::binauralOnly };
    };
    static void stage (Page& p, int side, Pass pass)
    {
        p.activeWorkflow = Page::CaptureWorkflow::brirMeasurement;
        p.handleMeasurementAnalysisFinished ({ side, { 0, 1 }, std::move (pass) },
                                               p.activeWorkflow, p.measurementCallbackGeneration);
    }
    static void pair (Page& p)
    {
        p.stagedMeasurementPasses.begin (true, true);
        check (p.stagedMeasurementPasses.stage (0, captured (0, 0)), "left stage");
        stage (p, 1, captured (1, 7));
    }
    static void timing()
    {
        Fixture f;
        auto& p = f.page;
        f.open ("Interface", "Interface");
        measure (f, { captured (0, 0), captured (1, 7) });
        check (p.assembledResult.ready, "missing assembled response");
        checkNear (findPeakIndex (p.assembledResult.finalChannels[3]), 263, 0, "right arrival");
        for (const auto& path : p.resultSet.pathsInDisplayOrder())
        {
            check (path.sweepRangeHz.has_value(), "missing range");
            checkNear (path.validatedDirectPeakSample, findPeakIndex (path.impulseSamples), 0, "ear anchor");
        }
    }
    // One press of the measure button. The passes stand in for the analysed captures.
    static void measure (Fixture& f, std::vector<Pass> passes)
    {
        auto& p = f.page;
        p.changeListenerCallback (&f.manager);
        p.terminalLines.clear(); // Every new line lays out the whole log again. No check reads the older ones.
        p.measurementSourceBox.setSelectedId (passes.size() == 2 ? 1 : 2 + passes[0].directChannel, juce::dontSendNotification);
        p.beginMeasureSequence();
        for (auto& pass : passes)
        {
            check (f.engine.isMeasurementCaptureActive(), "sweep did not start: " + p.statusLabel.getText().toStdString());
            check (f.engine.cancelMeasurementCapture (&p), "end sweep");
            stage (p, pass.directChannel, std::move (pass));
        }
        check (p.assembledResult.ready && ! p.measureSequenceActive, "run not finished");
    }
    static void checkArrival (Page& p, bool measured, int difference, const std::string& what)
    {
        const auto& result = p.assembledResult;
        check (result.speakerArrivalDifferenceMeasured == measured, what + ": claimed " + std::to_string (! measured));
        checkNear (findPeakIndex (result.finalChannels[3]) - findPeakIndex (result.finalChannels[0]), difference, 0, what + ": R-L arrival");
        const auto notice = juce::String::fromUTF8 ("도착 시간 차이는 측정하지 못했습니다");
        p.updateItdGuide (result.finalChannels, Page::PreviewStage::finalBrir);
        check (p.arrivalPreviewSummary.contains (notice) != measured, what + ": notice");
        check (p.latestSanityReport.severity != BrirSanitySeverity::failure, what + ": sanity");
    }
    static void retake()
    {
        Fixture f;
        auto& p = f.page;
        f.open ("Interface", "Interface");
        const auto both = [&] (int latency, const std::string& what)
        {
            measure (f, { captured (0, latency), captured (1, latency + 7) });
            checkArrival (p, true, 7, what);
        };
        both (0, "one run");
        // Whatever moved both outputs between two runs is not a speaker distance.
        for (int latency : { 960, 48, 1, 0 })
            for (int side : { 1, 0 })
            {
                measure (f, { captured (side, latency + 7 * side) });
                checkArrival (p, false, 0, "side " + std::to_string (side) + " again after " + std::to_string (latency));
                both (0, "both again");
            }
        both (960, "one run with more latency");
        measure (f, { captured (0, 0) });
        measure (f, { captured (1, 7) });
        checkArrival (p, false, 0, "two separate runs");
        // The log of a long session keeps its last 400 lines.
        while (p.terminalLines.size() < 400) p.terminalLines.add ({});
        p.appendLog ("last");
        check (p.terminalLines.size() == 400 && p.terminalLines[399].endsWith ("last"), "log not limited");
    }
    static void retakeXtc()
    {
        // XTC can be switched while a run holds the routing.
        Fixture f;
        f.open ("Interface", "Interface");
        for (int during : { 0, 1 })
        {
            int sweeps = 0;
            f.page.xtcBypassSettled = [&] { return sweeps != during; };
            auto& p = f.page;
            p.changeListenerCallback (&f.manager);
            p.measurementSourceBox.setSelectedId (1, juce::dontSendNotification);
            p.beginMeasureSequence();
            for (int side : { 0, 1 })
            {
                check (f.engine.cancelMeasurementCapture (&p), "end sweep");
                sweeps = side;
                stage (p, side, captured (side, side * 7 + (side == during ? 512 : 0)));
            }
            checkArrival (p, false, 0, "XTC during sweep " + std::to_string (during));
        }
    }
    static void windowsPair()
    {
        struct Case { const char* input; const char* output; bool oneClock; };
        for (const auto& c : { Case { "Microphone (Webcam)", "Speakers (USB Audio)", false },
                               Case { "Microphone (USB Audio)", "Speakers (USB Audio)", false },
                               Case { "Microphone", "Speakers", false }, Case { "Interface", "Interface", false } })
        {
            Fixture f;
            f.manager.type = "Windows Audio";
            f.open (c.input, c.output);
            check (! f.engine.measurementUsesSeparateClocks() && f.engine.separateClockNotice().isEmpty(), "Windows sweep or notice changed");
            measure (f, { captured (0, 0), captured (1, 45) });
            check (! f.page.activeIndependentTimingSequence.valid, "Windows sweep gained markers");
            checkArrival (f.page, c.oneClock, c.oneClock ? 45 : 0, std::string (c.input) + " with " + c.output);
        }
    }
    static void oneClock()
    {
        const auto shared = [] (const char* type, const char* input, const char* output)
        { return MeasurementAudioEngine::inputSharesOutputClock (type, juce::String::fromUTF8 (input), juce::String::fromUTF8 (output)); };
        for (const auto* type : { "Windows Audio", "Windows Audio (Exclusive Mode)", "Windows Audio (Low Latency Mode)", "DirectSound" })
        {
            for (const auto& pair : std::vector<std::array<const char*, 2>> {
                    { "마이크(USB Audio)", "스피커(USB Audio)" }, { "Line (Realtek(R) Audio)", "Speakers (Realtek(R) Audio)" },
                    { "Mic (2- USB Audio)", "Speakers (2- USB Audio)" }, { "Interface", "Interface" }, { "", "Speakers (USB)" },
                    { "Microphone", "Speakers" }, { "Mic (Webcam)", "Speakers (USB DAC)" }, { "Mic ()", "Speakers ()" },
                    { "Mic (  )", "Speakers (  )" }, { "Mic (USB Audio)", "Speakers" }, { "Mic (USB Audio)", "Speakers (2- USB Audio)" },
                    { "Mic (NVIDIA(R) Audio)", "Speakers (Realtek(R) Audio)" }, { "Mic (USB) rear", "Speakers (USB) rear" },
                    { "Mic USB)", "Speakers USB)" }, { "Mic (USB", "Speakers (USB" },
                    // JUCE adds this number to repeated names. It says nothing about the interface.
                    { "Mic (Webcam) (2)", "Speakers (USB DAC) (2)" }, { "Mic (2)", "Speakers (2)" },
                    { "Primary Sound Capture Driver", "Primary Sound Driver" } })
                check (! shared (type, pair[0], pair[1]), std::string ("claimed one clock: ") + pair[0] + " | " + pair[1]);
        }
        check (shared ("ASIO", "Studio", "Studio") && shared ("ASIO", "In", "Out"), "ASIO");
        check (! shared ("CoreAudio", "Microphone (USB)", "Speakers (USB)") && shared ("CoreAudio", "Interface", "Interface"), "Core Audio pair");
    }
    static void reject()
    {
        Fixture f;
        auto& p = f.page;
        pair (p);
        const auto before = p.leftPass.finalResponses;
        p.stagedMeasurementPasses.begin (true, false);
        stage (p, 0, captured (0, 0, 0.001f));
        check (p.leftPass.finalResponses == before, "failed sanity replaced good result");
    }
    static void retry()
    {
        Fixture f;
        auto& p = f.page;
        p.headTrackedCaptureStage = Page::HeadTrackedCaptureStage::capturingAnchor;
        p.headTrackedCaptureOrderIndex = 3;
        p.headTrackedAnchors.resize (9);
        Pass bad;
        bad.missingDirectArrival = true;
        bad.error = "no signal";
        stage (p, 0, bad);
        check (p.headTrackedCaptureStage == Page::HeadTrackedCaptureStage::awaitingAnchor
               && p.headTrackedCaptureOrderIndex == 3 && p.headTrackedAnchors.size() == 9, "lost earlier anchors");
        check (p.headTrackedRetryAt > juce::Time::getMillisecondCounterHiRes() && p.statusLabel.getText().contains ("no signal"),
               "retry starts without a pause or reason");
        const auto finish = [&p] (float leftLevel)
        {
            p.headTrackedCaptureStage = Page::HeadTrackedCaptureStage::capturingAnchor;
            p.headTrackedCapturingAnchorIndex = 2;
            p.stagedMeasurementPassRuntimeSnapshots.add ("earlier position");
            p.headTrackedSnapshotCount = p.stagedMeasurementPassRuntimeSnapshots.size();
            p.stagedMeasurementPassRuntimeSnapshots.add ("this position");
            p.stagedMeasurementPasses.begin (true, true);
            check (p.stagedMeasurementPasses.stage (0, captured (0, 0, leftLevel)), "stage");
            stage (p, 1, captured (1, 7));
        };
        finish (0.001f);
        check (p.headTrackedCaptureStage == Page::HeadTrackedCaptureStage::awaitingAnchor && p.headTrackedCaptureOrderIndex == 3
               && p.headTrackedAnchors[2].brir == nullptr && p.stagedMeasurementPassRuntimeSnapshots.size() == p.headTrackedSnapshotCount,
               "unusable position accepted");
        finish (0.5f);
        check (p.headTrackedCaptureOrderIndex == 4 && p.headTrackedAnchors[2].brir != nullptr, "good retake refused");
    }
    static void correction()
    {
        Fixture f;
        auto& p = f.page;
        p.activeWorkflow = Page::CaptureWorkflow::micCalibration;
        p.setDeviceConfigurationLocked (true);
        p.handleMeasurementAnalysisFinished ({ 0, { 0, 1 }, captured (0, 0) }, p.activeWorkflow, 0);
        check (p.applyMicCalibrationToggle.getToggleState(), "new correction remained off");
        const auto old = p.loadedMicCalibration;
        p.activeWorkflow = Page::CaptureWorkflow::micCalibration;
        auto bad = captured (0, 0);
        bad.finalResponses[1].assign (8192, 0);
        p.handleMeasurementAnalysisFinished ({ 0, { 0, 1 }, bad }, p.activeWorkflow, 0);
        check (p.loadedMicCalibration == old && p.applyMicCalibrationToggle.getToggleState(), "dead pair replaced correction");
    }
    static void xtc()
    {
        Fixture f;
        auto& p = f.page;
        p.xtcBypassSettled = [] { return false; };
        pair (p);
        p.xtcBypassSettled = [] { return true; };
        check (p.rightPass.warnings.joinIntoString (" ").contains ("XTC"), "processed pass eligible for handoff");
        p.stagedMeasurementPasses.begin (false, true);
        stage (p, 1, captured (1, 7));
        check (p.rightPass.warnings.isEmpty(), "clean retake blocked");
    }
    static void bundle()
    {
        Fixture f;
        auto& p = f.page;
        pair (p);
        p.completedHeadTrackedBundle = std::make_shared<HeadTrackedBrirBundle>();
        const auto format = measurement_ui::MeasurementExportFormat::headTrackedBrirBundle;
        check (p.canExportMeasurementResult (format), "unchanged bundle refused");
        correctionOn (p);
        check (! p.canExportMeasurementResult (format), "old bundle exported as corrected");
    }
    static void correctionOn (Page& p)
    {
        auto valid = captured (0, 0);
        p.loadedMicCalibration = MicCalibrationData::createFromChannels ("mic", 48000, valid.finalResponses);
        p.loadedMicCalibrationCompensation = deriveMicCalibrationCompensation (*p.loadedMicCalibration);
        p.refreshMicCalibrationApplyToggle();
        p.applyMicCalibrationToggle.setToggleState (true, juce::dontSendNotification);
    }
    static void guide()
    {
        Fixture f;
        auto& p = f.page;
        pair (p);
        auto channels = p.assembledResult.finalChannels;
        for (int side : { 1, 2 })
        {
            auto& cross = channels[(size_t) side];
            cross.assign (8192, 0);
            cross[(size_t) (findPeakIndex (channels[side == 1 ? 0 : 3]) + 24)] = 0.25f;
            p.updateItdGuide (channels, Page::PreviewStage::finalBrir);
            check (p.arrivalPreviewSummary.contains (juce::String::fromUTF8 (side == 1 ? "왼쪽" : "오른쪽")),
                   "guide increases head angle error");
            cross = p.assembledResult.finalChannels[(size_t) side];
        }
    }
    static void notice()
    {
        Fixture f;
        auto& p = f.page;
        p.setSize (900, p.getPreferredContentHeight (900));
        p.sweepStartSlider.setValue (1000, juce::sendNotificationSync);
        visibleLevel (p, p.measureButton);
        auto& label = dynamic_cast<juce::Label&> (*p.findChildWithID ("measurement.playedLevel"));
        check (label.getText().contains ("500") && label.getText().contains ("21600")
               && ! p.channelLevelsButton.isVisible(), "actual band or input route incorrect");
    }
    static void device()
    {
        Fixture f;
        auto& p = f.page;
        f.open ("Interface", "Interface", 2);
        p.changeListenerCallback (&f.manager);
        check (p.selectedBinauralInputChannels() == std::array { 2, 3 }, "mock inputs 3 and 4");
        correctionOn (p);
        f.manager.closeAudioDevice();
        p.changeListenerCallback (&f.manager);
        check (! p.microphoneCorrectionNeedsReload && p.applyMicCalibrationToggle.getToggleState(), "short disconnect dropped the correction");
        f.open ("Interface", "Interface", 0);
        p.changeListenerCallback (&f.manager);
        check (p.microphoneCorrectionNeedsReload && ! p.applyMicCalibrationToggle.getToggleState(), "old correction still active");
        check (p.micCalibrationStatusLabel.getText().contains (juce::String::fromUTF8 ("바뀌었습니다")), "card still reports the old correction");
    }
    static void clock()
    {
        using Engine = MeasurementAudioEngine;
        check (Engine::usesSeparateDeviceClocks ("CoreAudio", "Microphone", "Speakers")
               && ! Engine::usesSeparateDeviceClocks ("CoreAudio", "Interface", "Interface")
               && ! Engine::usesSeparateDeviceClocks ("CoreAudio", "", "Speakers")
               && ! Engine::usesSeparateDeviceClocks ("Windows Audio", "Microphone", "Speakers"), "clock rule");
        Fixture f;
        auto& p = f.page;
        const auto label = [&p] { return p.playedLevelLabel.getText(); };
        const auto notice = juce::String::fromUTF8 ("서로 다른 장치");
        for (bool separate : { false, true, false })
        {
            f.open (separate ? "Microphone" : "Interface", separate ? "Speakers" : "Interface");
            p.changeListenerCallback (&f.manager);
            check (f.engine.measurementUsesSeparateClocks() == separate && label().contains (notice) == separate, "clock notice");
            LayoutSweepMeasurementComponent layout (f.engine, {});
            auto* note = layout.findChildWithID ("measurement.playedLevel");
            for (auto* child : layout.getChildren())
                if (auto* view = dynamic_cast<juce::Viewport*> (child))
                    note = view->getViewedComponent()->findChildWithID ("measurement.playedLevel");
            check (note != nullptr && dynamic_cast<juce::Label&> (*note).getText().contains (notice) == separate, "layout page clock notice");
            OmnidirectionalMeasurementComponent omni (*f.store, f.engine);
            check (dynamic_cast<juce::Label&> (*omni.findChildWithID ("measurement.playedLevel")).getText().contains (notice) == separate,
                   "omni page clock notice");
            p.beginMeasureSequence();
            check (f.engine.isMeasurementCaptureActive(), "sweep did not start: " + p.statusLabel.getText().toStdString());
            check (p.activeIndependentTimingSequence.valid == separate, "marker recovery choice");
            p.stopActiveAction();
        }
    }
    static void flag()
    {
        Host f;
        for (bool separate : { false, true })
        {
            f.open (separate ? "Microphone" : "Interface", separate ? "Speakers" : "Interface");
            bool finished = false, independent = false;
            juce::String error;
            check (f.engine.startMeasurementCapture (std::vector<float> (960, 0.1f), 0, 0, 0, 0.5f,
                [&] (MeasurementCaptureResult r) { finished = true; independent = r.independentMicrophoneClock; }, error,
                { 0, -1 }, MeasurementSignalRoute::processorOutput), "start: " + error.toStdString());
            std::array<std::vector<float>, 2> in, out;
            for (auto* buffers : { &in, &out }) for (auto& b : *buffers) b.assign (480, 0.0f);
            const float* ip[] { in[0].data(), in[1].data() };
            float* op[] { out[0].data(), out[1].data() };
            for (int i = 0; i < 8 && ! finished; ++i)
            {
                f.engine.processExternalAudioBlock (ip, 2, op, 2, 480);
                f.engine.dispatchPendingMeasurementCompletion();
            }
            check (finished && independent == separate, "capture lost its clock state");
        }
    }
    static void swapped()
    {
        Fixture f;
        auto& p = f.page;
        f.open ("Interface", "Interface");
        p.changeListenerCallback (&f.manager);
        dynamic_cast<juce::TextButton&> (*findBelow (p, "measurement-swap-ear-inputs")).onClick();
        check (p.selectedBinauralInputChannels() == std::array { 1, 0 }, "swap");
        f.manager.closeAudioDevice();
        p.changeListenerCallback (&f.manager);
        f.open ("Interface", "Interface");
        p.changeListenerCallback (&f.manager);
        check (p.selectedBinauralInputChannels() == std::array { 1, 0 }, "reconnect lost the ear order");
        f.open ("Other microphone", "Interface");
        p.changeListenerCallback (&f.manager);
        check (p.selectedBinauralInputChannels() == std::array { 0, 1 }, "swap carried to another device");
    }
    static void reconnect()
    {
        for (const auto& chosen : { std::array { 2, 3 }, std::array { 3, 2 }, std::array { 1, 3 }, std::array { 0, 1 } })
        {
            Fixture f;
            auto& p = f.page;
            f.open ("Interface", "Interface", 0, 4);
            p.changeListenerCallback (&f.manager);
            auto& left = dynamic_cast<juce::ComboBox&> (*findBelow (p, "measurement-input-left"));
            auto& right = dynamic_cast<juce::ComboBox&> (*findBelow (p, "measurement-input-right"));
            for (int i = 0; i < 2; ++i)
            {
                left.setSelectedId (chosen[0] + 1, juce::sendNotificationSync);
                right.setSelectedId (chosen[1] + 1, juce::sendNotificationSync);
            }
            check (p.selectedBinauralInputChannels() == chosen, "choose inputs");
            correctionOn (p);
            for (int again = 0; again < 2; ++again)
            {
                f.manager.closeAudioDevice();
                p.changeListenerCallback (&f.manager);
                p.changeListenerCallback (&f.manager);
                check (p.selectedBinauralInputChannels() == std::array { -1, -1 }, "input offered without a device");
                f.open ("Interface", "Interface", 0, 4);
                p.changeListenerCallback (&f.manager);
                const auto now = p.selectedBinauralInputChannels();
                check (now == chosen, "reconnect moved the ears to " + std::to_string (now[0] + 1) + "," + std::to_string (now[1] + 1));
                check (left.getSelectedId() == chosen[0] + 1 && right.getSelectedId() == chosen[1] + 1, "boxes show other inputs");
                check (p.applyMicCalibrationToggle.getToggleState(), "same inputs dropped the correction");
            }
            f.manager.closeAudioDevice();
            p.changeListenerCallback (&f.manager);
            f.open ("Other microphone", "Interface", 0, 4);
            p.changeListenerCallback (&f.manager);
            check (p.selectedBinauralInputChannels() == std::array { 0, 1 }, "inputs carried to another device");
        }
    }
    static void choose (Page& p, std::array<int, 2> inputs)
    {
        for (int i = 0; i < 2; ++i)
            for (int ear = 0; ear < 2; ++ear)
                pick (p, ear, inputs[(size_t) ear]);
        check (p.selectedBinauralInputChannels() == inputs, "could not choose " + inputText (inputs));
    }
    static void pick (Page& p, int ear, int input)
    {
        dynamic_cast<juce::ComboBox&> (*findBelow (p, ear == 0 ? "measurement-input-left" : "measurement-input-right"))
            .setSelectedId (input + 1, juce::sendNotificationSync);
    }
    static void expect (Page& p, std::array<int, 2> inputs, const std::string& when)
    {
        const auto now = p.selectedBinauralInputChannels();
        check (now == inputs, when + ": ears " + inputText (now) + " instead of " + inputText (inputs));
        for (int ear = 0; ear < 2; ++ear)
            check (dynamic_cast<juce::ComboBox&> (*findBelow (p, ear == 0 ? "measurement-input-left" : "measurement-input-right"))
                       .getSelectedId() == inputs[(size_t) ear] + 1, when + ": box shows another input");
    }
    static void unplug()
    {
        struct Case { int inputs; std::array<int, 2> chosen; };
        for (const auto& c : { Case { 2, { 1, 0 } }, Case { 4, { 2, 3 } }, Case { 4, { 3, 2 } }, Case { 4, { 1, 3 } }, Case { 2, { 0, 1 } } })
        {
            Fixture f;
            auto& p = f.page;
            f.change ("Interface", c.inputs);
            choose (p, c.chosen);
            correctionOn (p);
            for (int again = 0; again < 2; ++again)
            {
                f.unplug();
                expect (p, { 0, 1 }, "default device");
                f.recover ({});
                expect (p, { -1, -1 }, "no device");
                f.replug();
                expect (p, c.chosen, "plugged in again");
                // The channel choices can be restored by name, but this mock
                // has no endpoint ID to prove the microphone is the same one.
                check (! p.applyMicCalibrationToggle.getToggleState() && p.microphoneCorrectionNeedsReload,
                       "reconnected device inherited an unverified correction");
            }
        }
    }
    static void devices()
    {
        Fixture f;
        auto& p = f.page;
        f.change ("Interface");
        choose (p, { 3, 2 });
        f.change ("Other microphone");
        expect (p, { 0, 1 }, "new device");
        choose (p, { 2, 0 });
        for (int again = 0; again < 2; ++again)
        {
            f.change ("Interface");
            expect (p, { 3, 2 }, "first device");
            f.change ("Other microphone");
            expect (p, { 2, 0 }, "second device");
        }
        f.change ("Microphone", 1);
        expect (p, { 0, -1 }, "one input");
        f.change ("Microphone", 2);
        expect (p, { 0, 1 }, "second input added");
    }
    static void fewer()
    {
        Fixture f;
        auto& p = f.page;
        p.setSize (900, 2400);
        f.change ("Interface");
        choose (p, { 2, 3 });
        const auto lost = juce::String::fromUTF8 ("입력 3, 4번");
        f.change ("Interface", 2);
        expect (p, { -1, -1 }, "both inputs missing");
        check (shows (p, lost), "missing inputs not named");
        p.beginMeasureSequence();
        check (! f.engine.isMeasurementCaptureActive() && p.statusLabel.getText().contains (lost),
               "measured without the chosen inputs: " + p.statusLabel.getText().toStdString());
        p.beginLevelCheck();
        check (! f.engine.isMeasurementSessionBusy(), "level check without the chosen inputs");
        f.change ("Interface");
        expect (p, { 2, 3 }, "all inputs back");
        check (! shows (p, lost), "old message kept");

        f.change ("Interface", 2);
        pick (p, 0, 1);
        expect (p, { 1, -1 }, "first new choice");
        check (shows (p, juce::String::fromUTF8 ("입력 4번")), "remaining input not named");
        pick (p, 1, 1); // The input the other ear has: that ear is open again.
        expect (p, { -1, 1 }, "same input for the other ear");
        pick (p, 0, 0);
        expect (p, { 0, 1 }, "new choice");
        p.beginMeasureSequence();
        check (f.engine.isMeasurementCaptureActive(), "new choice cannot measure: " + p.statusLabel.getText().toStdString());
        p.stopActiveAction();
        f.change ("Interface");
        expect (p, { 0, 1 }, "last choice");

        choose (p, { 1, 3 });
        f.change ("Interface", 2);
        expect (p, { 1, -1 }, "one input missing");
        pick (p, 1, 0);
        expect (p, { 1, 0 }, "replaced input");
    }
    // Inputs nobody chose follow the inputs that are switched on.
    static void automatic()
    {
        Fixture f;
        auto& p = f.page;
        p.setSize (900, 2400);
        f.change ("Interface", 2);
        expect (p, { 0, 1 }, "first active inputs");
        f.open ("Interface", "Interface", 2, 2);
        f.manager.dispatchPendingMessages();
        expect (p, { 2, 3 }, "other inputs switched on");
        check (! shows (p, juce::String::fromUTF8 ("이 장치에서 쓰던")), "inputs nobody chose are reported as missing");
        p.beginMeasureSequence();
        check (f.engine.isMeasurementCaptureActive(), "cannot measure: " + p.statusLabel.getText().toStdString());
        p.stopActiveAction();
        dynamic_cast<juce::TextButton&> (*findBelow (p, "measurement-swap-ear-inputs")).onClick();
        f.change ("Interface", 2);
        expect (p, { -1, -1 }, "swapped inputs switched off"); // The swap is a choice, so nothing replaces it.
        f.change ("Interface");
        expect (p, { 3, 2 }, "swapped inputs back");
    }
    static void disconnected()
    {
        struct Review { Review() { ux_lab::setReviewMode (true); } ~Review() { ux_lab::setReviewMode (false); } } review;
        Fixture f;
        f.page.setSize (900, 2400);
        check (shows (f.page, juce::String::fromUTF8 ("오디오 장치가 연결되지 않았습니다")), "missing device not reported");
        check (! shows (f.page, "disconnected"), "English device status");
        for (const auto& text : { f.engine.setMeasurementMicrophone ("microphone"), f.engine.measurementMicrophoneStatus() })
            check (text.isNotEmpty() && ! text.contains ("disconnected"), "microphone status: " + text.toStdString());
        MeasurementAudioEngine own;
        juce::String error;
        check (! own.initialise (error) && error.isNotEmpty() && ! error.contains ("disconnected"), "start status: " + error.toStdString());
    }
    static void modeSwitch()
    {
        Host f;
        Page p { *f.store, f.engine, Page::PageMode::selectable };
        f.change ("Interface");
        choose (p, { 3, 2 });
        correctionOn (p);
        for (int mode : { 2, 1, 2, 1 })
        {
            p.measurementModeBox.setSelectedId (mode, juce::sendNotificationSync);
            f.change ("Interface", mode == 2 ? 3 : 4); // The device also changes while the other mode is open.
        }
        expect (p, { 3, 2 }, "back from the omnidirectional mode");
        check (p.applyMicCalibrationToggle.getToggleState(), "mode change dropped the correction");
    }
    static void calibrationProvenance()
    {
        enum class Change { channels, otherDevice, sameNameReplacement };
        for (auto change : { Change::channels, Change::otherDevice, Change::sameNameReplacement })
        {
            Fixture f;
            auto& p = f.page;
            f.change ("Interface");
            measure (f, { captured (0, 0), captured (1, 0) });
            const auto raw = p.assembledResult.finalChannels;
            const auto calibrate = [&] (float right)
            {
                std::array<std::vector<float>, 2> data { std::vector<float> (8192), std::vector<float> (8192) };
                data[0][256] = 0.2f;
                data[1][258] = right;
                auto mic = MicCalibrationData::createFromChannels ("mic", 48000, std::move (data));
                auto correction = deriveMicCalibrationCompensation (*mic);
                check (correction.valid, "invalid calibration fixture");
                p.useMicCalibration (std::move (mic), std::move (correction));
            };
            calibrate (0.18f);
            const auto corrected = p.assembledResult.finalChannels;
            check (corrected != raw, "matching device did not receive calibration");
            if (change == Change::channels) choose (p, { 2, 3 });
            else if (change == Change::otherDevice) f.change ("Other microphone");
            else
            {
                // The OS can coalesce A disappearing and B appearing.
                f.list (MockDevices::all());
                check (f.openInput() == "Interface" && p.selectedBinauralInputChannels() == std::array { 0, 1 },
                       "replacement fixture changed names or channels");
                check (! p.applyMicCalibrationToggle.getToggleState() && p.microphoneCorrectionNeedsReload,
                       "same-name replacement inherited A's correction");
            }
            const auto revision = p.resultSelectionRevision;
            calibrate (0.24f);
            check (p.assembledResult.finalChannels == corrected && p.resultSelectionRevision == revision,
                   "unrelated calibration rebuilt old BRIRs");
            p.setMicCalibrationToggle (false);
            p.applyMicCalibrationToggleChanged();
            check (p.assembledResult.finalChannels == corrected, "toggle stripped original calibration");
            p.setMicCalibrationToggle (true);
            p.applyMicCalibrationToggleChanged();
            const auto exported = p.buildCorrectedPair (p.leftPass, p.rightPass, p.buildProcessingOptions(), p.passMicrophones);
            check (exported.result.finalChannels == corrected, "export used another microphone's calibration");
            if (change != Change::channels)
            {
                measure (f, { captured (1, 0) });
                check (p.leftPass.finalResponses == exported.passes[0].finalResponses
                       && p.rightPass.finalResponses != exported.passes[1].finalResponses, "retake lost per-pass corrections");
                p.clearMicCalibration();
                check (p.leftPass.finalResponses == exported.passes[0].finalResponses
                       && p.rightPass.finalResponses[1] == raw[3], "clearing B changed A");
            }
        }
    }
    static void staleCalibration()
    {
        for (bool sameName : { false, true })
        {
            Fixture f;
            auto& p = f.page;
            f.change ("Interface");
            correctionOn (p);
            const auto before = p.loadedMicCalibration;
            juce::String error;
            check (p.acquireMeasurementWorkflow (error), "calibration lease");
            p.activeWorkflow = Page::CaptureWorkflow::micCalibration;
            const auto generation = p.measurementCallbackGeneration;
            if (sameName)
                // Complete analysis before the manager's queued settings callback.
                dynamic_cast<MockDevices&> (*f.manager.getAvailableDeviceTypes()[0]).change (MockDevices::all());
            else
                f.change ("Other microphone");
            p.handleMeasurementAnalysisFinished ({ 0, { 0, 1 }, captured (0, 0) }, Page::CaptureWorkflow::micCalibration, generation);
            check (p.loadedMicCalibration == before && ! p.measurementWorkflowLeaseHeld, "calibration rebound during analysis");
        }
    }
    static void correctionInputs()
    {
        for (bool on : { true, false })
            for (bool changed : { false, true })
            {
                Fixture f;
                auto& p = f.page;
                f.change ("Interface");
                pair (p);
                correctionOn (p);
                p.setMicCalibrationToggle (on);
                auto& swap = dynamic_cast<juce::TextButton&> (*findBelow (p, "measurement-swap-ear-inputs"));
                swap.onClick();
                check (p.microphoneCorrectionNeedsReload && ! p.applyMicCalibrationToggle.getToggleState(), "correction used for swapped ears");
                if (changed) p.rebuildProcessedMeasurement(); // For example a new sweep: the results lost the correction.
                swap.onClick();
                check (p.microphoneCorrectionNeedsReload == changed && p.applyMicCalibrationToggle.getToggleState() == (on && ! changed),
                       "correction after the original order returned: on " + std::to_string (on) + " changed " + std::to_string (changed));
                check (p.applyMicCalibrationToggle.isEnabled() != changed, "correction cannot be switched");
            }
    }
    static void firstFailure()
    {
        Fixture f;
        auto& p = f.page;
        p.stagedMeasurementPasses.begin (true, true);
        check (p.stagedMeasurementPasses.stage (0, captured (0, 0, 0.001f)), "stage");
        stage (p, 1, captured (1, 7));
        check (p.assembledResult.ready && p.latestSanityReport.severity == BrirSanitySeverity::failure, "first result hidden");
        pair (p);
        check (p.latestSanityReport.severity != BrirSanitySeverity::failure, "good pair did not replace a failed one");
    }
    static juce::Component* findBelow (juce::Component& parent, const juce::String& id)
    {
        if (auto* found = parent.findChildWithID (id)) return found;
        for (auto* child : parent.getChildren())
            if (auto* found = findBelow (*child, id)) return found;
        return nullptr;
    }
    static void report()
    {
        Fixture f;
        auto& p = f.page;
        ExportOutcome refused;
        p.exportMeasurementResult (measurement_ui::MeasurementExportFormat::brir4Channel, refused.report());
        check (refused.calls == 1 && ! refused.succeeded && refused.message.isNotEmpty(), "refused export says nothing");
        check (p.exportReport == nullptr, "answered request kept");
        pair (p);
        check (p.resultSet.hasSelectedPaths(), "no path to export");
       #if JUCE_MAC
        ExportOutcome saved;
        p.exportReport = saved.report();
        const auto target = f.folder.path.getChildFile ("set.wav");
        check (p.startSelectedMeasurementExport (std::make_shared<MeasurementResultSet> (p.resultSet), target), "export start");
        saved.wait();
        check (saved.calls == 1 && saved.succeeded && saved.folder == f.folder.path, "saved export not reported: " + std::to_string (saved.calls) + " " + saved.message.toStdString() + " " + saved.folder.getFullPathName().toStdString());
        ExportOutcome failed;
        p.exportReport = failed.report();
        const auto blocker = f.folder.path.getChildFile ("file");
        check (blocker.replaceWithText ("x"), "blocker");
        check (p.startSelectedMeasurementExport (std::make_shared<MeasurementResultSet> (p.resultSet), blocker.getChildFile ("set.wav")), "second start");
        failed.wait();
        check (failed.calls == 1 && ! failed.succeeded && failed.folder == juce::File() && failed.message.isNotEmpty(), "failed export not reported");
        ExportOutcome overtaken;
        p.exportReport = overtaken.report();
        check (p.startSelectedMeasurementExport (std::make_shared<MeasurementResultSet> (p.resultSet), f.folder.path.getChildFile ("late.wav")), "third start");
        ++p.measurementCallbackGeneration;
        overtaken.wait();
        check (overtaken.calls == 1 && overtaken.succeeded, "file saved during newer work not reported");
       #endif
    }
};

struct MeasurementOmniWorkflowTestAccess
{
    using Page = OmnidirectionalMeasurementComponent;
    struct Fixture : Host
    {
        Page page { *store, engine };
        Fixture() { page.outputRoutingReady = [] { return true; }; }
    };
    static Page::CaptureAnalysisResult measurement (Page& p)
    {
        p.pendingMeasurementPositionId = p.roomCorrectionWorkspace->measurementPositionId();
        p.pendingMeasurementInputIdentity = p.roomCorrectionWorkspace->measurementInputIdentity();
        p.pendingTimingReferenceOutputIndex = 0;
        Page::CaptureAnalysisResult a;
        a.routingOutputIndex = a.playbackOutputChannel = a.measurementInputChannel = 0;
        a.capturedOutputRoles = { OutputRole::speaker };
        a.capturedOutputChannelCount = 1;
        a.pass = captured (0, 0);
        a.targetSliceAvailable = true;
        a.initialTargetLevel = -20;
        a.timing.status = AcousticTimingStatus::valid;
        return a;
    }
    static void target()
    {
        Fixture f;
        auto a = measurement (f.page);
        a.timing.status = AcousticTimingStatus::invalid;
        check (f.page.installCaptureAnalysisResult (a), "inspection result unavailable");
        check (! f.page.roomCorrectionWorkspace->hasInitialisedTargetCurve(), "invalid marker seeded room target");
        auto b = measurement (f.page);
        check (f.page.installCaptureAnalysisResult (b) && f.page.roomCorrectionWorkspace->hasInitialisedTargetCurve(),
               "valid retry did not set target");
    }
    static void stored()
    {
        Fixture f;
        auto a = measurement (f.page);
        check (f.page.installCaptureAnalysisResult (a), "valid capture");
        const auto& path = f.page.resultSet().pathsInDisplayOrder().front();
        check (path.sweepRangeHz && path.sweepRangeHz->at (1) == 21600, "lost sweep provenance");
        check (path.sweepRangeHz && f.page.captures.front().pass.rawInputs[0].empty()
               && f.page.captures.front().pass.deconvolvedResponses[0].empty(), "unneeded capture data retained");
    }
    static void scroll()
    {
        Fixture f;
        f.page.setSize (900, f.page.getPreferredContentHeight (900));
        const auto& summary = static_cast<juce::Component&> (f.page.summaryLabel);
        check (dynamic_cast<const juce::TextEditor*> (&summary) != nullptr
               || summary.findParentComponentOfClass<juce::Viewport>() != nullptr, "no scrolling for long summary");
    }
    static void reload()
    {
        Fixture f;
        auto a = measurement (f.page);
        check (f.page.installCaptureAnalysisResult (a), "valid capture");
        juce::String error;
        check (f.page.roomCorrectionWorkspace->replaceSnapshot (f.page.roomCorrectionWorkspace->snapshot(), error), "reload project");
        f.page.rebuildCapturesFromWorkspace();
        const auto& capture = f.page.captures.front();
        check (capture.pass.sweepRangeHz && (*capture.pass.sweepRangeHz)[1] == 21600, "saved sweep range not restored");
        f.page.updateSummary();
        check (f.page.summaryLabel.getText().contains ("5~21600 Hz"), "sweep range not shown");
        f.page.roomCorrectionWorkspace->beginNewMeasurementPosition();
        f.page.refreshChannelChoices();
        check (f.page.summaryLabel.getText().contains (juce::String::fromUTF8 ("마이크 위치나 입력 변경")), "old position not shown");
    }
    static void identity()
    {
        Fixture f;
        auto& p = f.page;
        f.open ("Microphone", "Speakers");
        p.refreshChannelChoices();
        check (p.currentMicrophoneIdentity() == "CoreAudio|Microphone|microphone-input:0", p.currentMicrophoneIdentity().toStdString());
        auto& workspace = *p.roomCorrectionWorkspace;
        workspace.setMeasurementInputIdentity ("CoreAudio|Speakers|input:0"); // As stored by older versions.
        const auto position = workspace.measurementPositionId();
        p.updateMeasurementInputIdentity (p.currentMicrophoneIdentity(), false);
        check (workspace.measurementPositionId() == position, "old project forced to measure again");
        f.open ("Other microphone", "Speakers");
        p.refreshChannelChoices();
        p.updateMeasurementInputIdentity (p.currentMicrophoneIdentity(), false);
        check (workspace.measurementPositionId() != position, "changed microphone not noticed");
    }
    // The page as the app hosts it.
    struct Hosted : Host
    {
        MeasurementComponent host { *store, engine, MeasurementComponent::PageMode::omnidirectionalOnly };
        Page& page = *host.getOmnidirectionalMeasurementComponent();
        Hosted() { page.outputRoutingReady = [] { return true; }; }
        void expect (int input, const std::string& when)
        {
            check (page.getSelectedDiagnosticInputChannel() == input, when + ": input "
                   + std::to_string (page.getSelectedDiagnosticInputChannel() + 1) + " instead of " + std::to_string (input + 1));
        }
        void pick (int item)
        {
            page.measurementInputBox.setSelectedId (item, juce::sendNotificationSync);
        }
    };
    static void reconnect()
    {
        for (int chosen : { 2, 1, 3, 0 })
        {
            Hosted f;
            f.change ("Interface");
            f.pick (chosen + 1);
            f.expect (chosen, "choice");
            for (int again = 0; again < 2; ++again)
            {
                f.manager.closeAudioDevice();
                f.manager.sendChangeMessage();
                f.manager.dispatchPendingMessages();
                f.expect (-1, "no device");
                f.change ("Interface");
                f.expect (chosen, "reconnected");
            }
        }
    }
    static void unplug()
    {
        for (int chosen : { 2, 0 })
        {
            Hosted f;
            f.change ("Interface");
            f.pick (chosen + 1);
            auto& workspace = *f.page.roomCorrectionWorkspace;
            f.page.updateMeasurementInputIdentity (f.page.currentMicrophoneIdentity(), false);
            settle();
            const auto position = workspace.measurementPositionId(), identity = workspace.measurementInputIdentity();
            check (identity.endsWith (":" + juce::String (chosen)), "identity " + identity.toStdString());
            for (int again = 0; again < 2; ++again)
            {
                f.unplug();
                f.expect (0, "default device");
                settle();
                f.recover ({});
                settle();
                f.replug();
                f.expect (chosen, "plugged in again");
                settle();
                check (workspace.measurementInputIdentity() == identity && workspace.measurementPositionId() == position,
                       "a replug made the stored measurements old: " + workspace.measurementInputIdentity().toStdString());
            }
            f.pick (2);
            check (workspace.measurementPositionId() != position, "chosen input not recorded");
        }
    }
    static void devices()
    {
        Hosted f;
        f.change ("Interface");
        f.pick (3);
        f.change ("Other microphone"); // Same channel count and names.
        f.expect (0, "new device");
        f.pick (2);
        f.change ("Interface");
        f.expect (2, "first device");
        f.change ("Other microphone");
        f.expect (1, "second device");
    }
    static void fewer()
    {
        Hosted f;
        auto& p = f.page;
        p.setSize (900, p.getPreferredContentHeight (900));
        f.change ("Interface");
        f.pick (3);
        const auto lost = juce::String::fromUTF8 ("입력 3번");
        f.change ("Interface", 2);
        f.expect (-1, "input missing");
        const auto told = [&] { return p.captureActionStatus.getText().contains (lost); };
        check (told(), "missing input not named: " + p.captureActionStatus.getText().toStdString());
        p.beginCapture();
        check (! f.engine.isMeasurementCaptureActive() && told(), "measured without the chosen input");
        p.beginLevelCheck();
        check (! f.engine.isMeasurementSessionBusy() && told(), "level check without the chosen input");
        settle();
        f.expect (-1, "input chosen without the user");
        f.change ("Interface");
        f.expect (2, "input back");
        check (! told(), "old message kept");
        f.change ("Interface", 2);
        f.pick (2);
        f.expect (1, "new choice");
        check (! told(), "old message kept after a new choice");
        f.change ("Interface");
        f.expect (1, "last choice");
    }
    static void automatic()
    {
        Hosted f;
        auto& p = f.page;
        f.change ("Interface", 2);
        f.expect (0, "first active input");
        f.open ("Interface", "Interface", 2, 2);
        f.manager.dispatchPendingMessages();
        f.expect (2, "other inputs switched on");
        check (! p.captureActionStatus.getText().contains (juce::String::fromUTF8 ("이 장치에서 쓰던")), "input nobody chose is reported as missing");
        f.pick (2);
        f.change ("Interface", 2);
        f.expect (-1, "chosen input switched off");
    }
    static bool warned (Page& p)
    {
        p.updateSummary();
        return p.captureActionStatus.getText().contains (juce::String::fromUTF8 ("마이크 입력이 저장된 측정과 다릅니다"));
    }
    static void reopen (Page& p)
    {
        juce::String error;
        check (p.roomCorrectionWorkspace->replaceSnapshot (p.roomCorrectionWorkspace->snapshot(), error), "reopen: " + error.toStdString());
        settle();
    }
    // A project reload or another output type must not make another microphone the measured one.
    static void reopened()
    {
        Hosted f;
        auto& p = f.page;
        auto& w = *p.roomCorrectionWorkspace;
        f.change ("Interface");
        p.updateMeasurementInputIdentity (p.currentMicrophoneIdentity(), false);
        auto a = measurement (p);
        check (p.installCaptureAnalysisResult (a), "valid capture");
        const auto position = w.measurementPositionId();
        reopen (p);
        check (! warned (p), "warning for the same microphone");
        f.open ("Microphone", "Interface", 0, 4);
        f.manager.dispatchPendingMessages();
        for (int again = 0; again < 2; ++again)
        {
            check (warned (p), "other microphone accepted, reopened " + std::to_string (again));
            reopen (p);
        }
        check (w.measurementPositionId() == position, "results of the same seat lost");
        p.updateMeasurementInputIdentity (p.currentMicrophoneIdentity(), false);
        check (w.measurementPositionId() != position, "results of two microphones stay valid together");
    }
    // Files of older versions name the input or the output device of a pair. They open with their results.
    static void olderFile()
    {
        for (const char* stored : { "CoreAudio|Speakers|input:0", "CoreAudio|Microphone|input:0" })
        {
            Hosted f;
            auto& p = f.page;
            auto& w = *p.roomCorrectionWorkspace;
            f.open ("Microphone", "Speakers");
            f.manager.dispatchPendingMessages();
            w.setMeasurementInputIdentity (stored);
            auto a = measurement (p);
            check (p.installCaptureAnalysisResult (a), "valid capture");
            const auto position = w.measurementPositionId();
            reopen (p);
            check (! warned (p), std::string ("old project is reported as another microphone: ") + stored);
            p.updateMeasurementInputIdentity (p.currentMicrophoneIdentity(), false);
            check (w.measurementPositionId() == position, std::string ("old project must be measured again: ") + stored);
            f.pick (2);
            check (w.measurementPositionId() != position, std::string ("other input of an old project not noticed: ") + stored);
        }
    }
    static void otherInput()
    {
        Hosted f;
        auto& p = f.page;
        f.change ("Interface");
        auto a = measurement (p);
        p.roomCorrectionWorkspace->setMeasurementInputIdentity (p.currentMicrophoneIdentity());
        a = measurement (p);
        check (p.installCaptureAnalysisResult (a), "valid capture");
        const auto position = p.roomCorrectionWorkspace->measurementPositionId();
        const auto warned = [&] { return p.captureActionStatus.getText().contains (juce::String::fromUTF8 ("마이크 입력이 저장된 측정과 다릅니다")); };
        p.updateSummary();
        check (! warned(), "warning for the same input");
        f.change ("Other microphone");
        settle();
        check (warned() && p.roomCorrectionWorkspace->measurementPositionId() == position, "other microphone not reported");
        f.change ("Interface");
        settle();
        check (! warned() && p.roomCorrectionWorkspace->measurementPositionId() == position, "warning kept");
    }
    static void convention()
    {
        Fixture f;
        goodCurve (f.page);
        auto& box = f.page.microphoneCurveConventionBox;
        check (box.isVisible() && box.isEnabled(), "curve meaning cannot be corrected");
        box.setSelectedId (2, juce::sendNotificationSync);
        const auto& calibration = f.page.roomCorrectionWorkspace->microphoneCalibration();
        check (calibration.applyFrequencyResponse && calibration.profile->convention == MicrophoneCalibrationCurveConvention::correctionToAdd,
               "curve meaning not applied");
        box.setSelectedId (3, juce::sendNotificationSync);
        check (box.getSelectedId() == 2, "unconfirmed entry shown for a confirmed curve");
        MicrophoneCalibrationLoadResult broken;
        broken.error = "broken";
        f.page.installMicrophoneCalibrationLoad (0, broken);
        check (f.page.microphoneCalibrationStatusLabel.getText().contains (juce::String::fromUTF8 ("기존 보정은 그대로")), "kept curve not reported");
    }
    static void unconfirmedPorts()
    {
        Hosted f;
        auto& p = f.page;
        f.change ("Interface");
        const auto port = juce::String::fromUTF8 ("출력 포트");
        for (bool missing : { true, false })
        {
            p.outputRoutingReady = {};
            if (! missing) p.outputRoutingReady = [] { return false; };
            p.beginCapture();
            check (! f.engine.isMeasurementSessionBusy() && ! p.captureActive && p.workflowProblem.contains (port),
                   "unconfirmed room capture was not blocked");
            p.workflowProblem.clear();
            p.beginLevelCheck();
            check (! f.engine.isMeasurementSessionBusy() && ! p.levelCheckActive && p.workflowProblem.contains (port),
                   "unconfirmed room level check was not blocked");
        }
    }
    static void refusal()
    {
        Fixture f;
        f.page.beginCapture();
        const auto message = f.page.summaryLabel.getText();
        f.page.updateSummary();
        check (f.page.captureActionStatus.getText().contains (message), "refusal disappeared");
    }
    static void notice()
    {
        Fixture f;
        f.page.setSize (900, f.page.getPreferredContentHeight (900));
        visibleLevel (f.page, f.page.measureButton);
    }
    static void stale()
    {
        Fixture f;
        auto a = measurement (f.page);
        check (f.page.installCaptureAnalysisResult (a), "valid capture");
        f.engine.processorOutputTopologyProvider = [] { return juce::String ("changed"); };
        f.page.refreshChannelChoices();
        check (f.page.captures.front().topologyStale, "old topology still presented as current");
    }
    static void goodCurve (Page& p)
    {
        MicrophoneCalibrationState calibration;
        calibration.profile.emplace();
        calibration.profile->sourceName = "mic";
        calibration.profile->points = { { 100, 1, {} }, { 1000, 0, {} } };
        calibration.applyFrequencyResponse = true;
        p.publishMicrophoneCalibration (calibration);
        check (p.applyMicrophoneFrequencyResponseToggle.getToggleState(), "good curve");
    }
    static void emptyCurve()
    {
        Fixture f;
        goodCurve (f.page);
        MicrophoneCalibrationLoadResult invalid;
        invalid.profile.emplace();
        invalid.profile->sensitivityDbfsAt94DbSpl = -20;
        invalid.profile->sensitivityKind = MicrophoneSensitivityKind::rewSensitivityDbfsAt94;
        f.page.installMicrophoneCalibrationLoad (0, invalid);
        check (f.page.roomCorrectionWorkspace->microphoneCalibration().applyFrequencyResponse, "empty curve replaced FR");
    }
    static void toggle()
    {
        Fixture f;
        goodCurve (f.page);
        f.page.clearMicrophoneCalibration();
        check (! f.page.applyMicrophoneFrequencyResponseToggle.getToggleState()
               && ! f.page.applyMicrophoneFrequencyResponseToggle.isEnabled(), "FR switch stuck on");
    }
    static void report()
    {
        Fixture f;
        auto& p = f.page;
        ExportOutcome refused;
        p.exportSelectedPaths (refused.report());
        check (refused.calls == 1 && ! refused.succeeded && refused.message.isNotEmpty(), "refused export says nothing");
        auto analysis = measurement (p);
        check (p.installCaptureAnalysisResult (analysis) && p.resultSet().hasSelectedPaths(), "no path to export");
       #if JUCE_MAC
        ExportOutcome saved;
        p.exportReport = saved.report();
        check (p.startSelectedCaptureExport (std::make_shared<MeasurementResultSet> (p.resultSet()),
                                             f.folder.path.getChildFile ("omni.wav"), {}), "export start");
        saved.wait();
        check (saved.calls == 1 && saved.succeeded && saved.folder == f.folder.path, "saved export not reported: " + std::to_string (saved.calls) + " " + saved.message.toStdString() + " " + saved.folder.getFullPathName().toStdString());
       #endif
    }
};

struct LayoutSweepMeasurementTestAccess
{
    using Page = LayoutSweepMeasurementComponent;
    static void left()
    {
        Host f;
        Page p (f.engine, {}, true);
        p.pendingHeadphoneLeft.recovery = std::make_shared<Page::Recovery>();
        p.resultStatus.setText ("waiting", juce::dontSendNotification);
        p.invalidateSequence();
        check (p.resultStatus.getText() != "waiting", "discarded left still shown as pending");
    }
    static void silentEar()
    {
        LayoutSweepSettings settings;
        settings.durationSeconds = 0.15;
        settings.responseSamples = 1024;
        settings.responsePreSamples = 128;
        const auto sequence = std::make_shared<Page::Sequence> (prepareLayoutSweepSequence (
            spatial::makeLayout (spatial::LayoutKind::stereo), { { "FL", 0, 0 }, { "FR", 1, 0 } }, settings));
        check ((bool) *sequence, "silent-ear sequence");
        LayoutSweepRecoveryOptions options;
        options.knownClock = LayoutSweepClockMap {};
        const std::vector<float> silence ((size_t) sequence->totalSamples);
        std::vector<std::vector<float>> recording (2, silence);
        for (const auto& event : sequence->events)
        {
            const auto& signal = layoutSweepEventSignal (*sequence, event);
            for (auto& channel : recording)
                std::copy (signal.begin(), signal.end(), channel.begin() + event.startSample);
        }
        check ((bool) recoverLayoutSweepRecording (*sequence, recording, options), "valid stereo rejected");
        for (auto ear : { 0u, 1u })
        {
            auto broken = recording;
            broken[ear] = silence;
            const auto result = recoverLayoutSweepRecording (*sequence, broken, options);
            check (! result && result.responses.empty() && result.error.contains ("Silent"), "silent input accepted");
        }
        // A headphone coupler need not hear the opposite earpiece.
        for (const auto& event : sequence->events)
            if (event.kind == LayoutSweepEventKind::target)
                std::fill_n (recording[(size_t) (1 - event.targetIndex)].begin() + event.startSample,
                             layoutSweepEventSignal (*sequence, event).size(), 0.0f);
        check (! recoverLayoutSweepRecording (*sequence, recording, options), "silent target hidden by another sweep");
        options.headphoneDiagonalOnly = true;
        auto good = std::make_shared<Page::Recovery> (recoverLayoutSweepRecording (*sequence, recording, options));
        Host f;
        f.engine.setProcessorOutputChannelCount (2);
        Page p (f.engine, {}, true);
        check (p.acceptHeadphoneResult (sequence, good), "isolated headphone pair refused");
        for (auto ear : { 0u, 1u })
        {
            auto broken = std::make_shared<Page::Recovery> (*good);
            broken->responses[ear].ears[ear].assign ((size_t) settings.responseSamples, 0.0f);
            check (! p.acceptHeadphoneResult (sequence, broken)
                   && p.headphonePair[0].recovery == good && p.headphonePair[1].recovery == good,
                   "silent ear replaced a completed headphone pair");
        }
        p.headphoneCaptureMode = 2;
        check (p.acceptHeadphoneResult (sequence, good), "left coupler stage");
        p.headphoneCaptureMode = 3;
        check (! p.acceptHeadphoneResult (sequence, good) && p.pendingHeadphoneLeft.recovery == good
               && p.headphonePair[1].recovery == good, "silent right coupler replaced a staged or completed result");
    }
    static void duplicate()
    {
        Host f;
        Page p (f.engine, {}, true);
        p.mode.setSelectedId (2, juce::sendNotificationSync);
        p.outputChannels[1]->setValue (1, juce::sendNotificationSync);
        check (! p.measureDirect.isEnabled(), "duplicate headphone pair can start");
    }
    static void player()
    {
        Host f;
        Page p (f.engine, {});
        auto seq = std::make_shared<Page::Sequence>();
        seq->totalSamples = 480000;
        p.sequence = seq;
        p.atmosPlayer.current.state = AtmosFilePlayer::State::ready;
        p.atmosPlayer.current.bitstreamVerified = true;
        p.playAndRecord.onClick();
        check (! p.atmosCapture, "refusal left player armed");
    }
    static void notice()
    {
        Host f;
        for (bool hp : { true, false })
        {
            Page p (f.engine, {}, hp);
            p.setSize (850, 900);
            visibleLevel (p, p.measureDirect);
        }
    }
    static void epoch()
    {
        Host f;
        Page p (f.engine, {}, true);
        p.captureDeviceGeneration = f.engine.getAudioDeviceLifecycleGeneration();
        p.captureOutputTopology = f.engine.getProcessorOutputTopologyIdentifier();
        check (p.canInstallRecording (true), "current recording refused");
        ++p.captureDeviceGeneration;
        check (! p.canInstallRecording (true) && p.canInstallRecording (false), "stale recording accepted");
        --p.captureDeviceGeneration;
        p.captureOutputTopology += "changed";
        check (! p.canInstallRecording (true), "changed headphone topology accepted");
    }
    static std::array<int, 2> inputs (Page& p)
    {
        p.refreshMicrophoneChoices();
        return { p.leftInput.getSelectedId() - 1, p.rightInput.getSelectedId() - 1 };
    }
    static void choose (Page& p, std::array<int, 2> chosen)
    {
        p.leftInput.setSelectedId (chosen[0] + 1, juce::sendNotificationSync);
        p.rightInput.setSelectedId (chosen[1] + 1, juce::sendNotificationSync);
    }
    static void expect (Page& p, std::array<int, 2> wanted, const std::string& when)
    {
        const auto now = inputs (p);
        check (now == wanted, when + ": inputs " + inputText (now) + " instead of " + inputText (wanted));
    }
    static void unplug()
    {
        for (bool hp : { false, true })
            for (const auto& chosen : { std::array { 2, 3 }, std::array { 3, 1 }, std::array { 1, 0 } })
            {
                Host f;
                f.change ("Interface");
                Page p (f.engine, {}, hp);
                expect (p, { 0, 1 }, "new device");
                choose (p, chosen);
                for (int again = 0; again < 2; ++again)
                {
                    f.unplug();
                    expect (p, { 0, 1 }, "default device");
                    f.recover ({});
                    inputs (p);
                    f.replug();
                    expect (p, chosen, "plugged in again");
                }
            }
    }
    static void devices()
    {
        Host f;
        f.change ("Interface");
        Page p (f.engine, {});
        expect (p, { 0, 1 }, "new device");
        choose (p, { 2, 3 });
        f.change ("Other microphone");
        expect (p, { 0, 1 }, "second device");
        p.swapInputs.onClick();
        f.change ("Interface");
        expect (p, { 2, 3 }, "first device");
        f.change ("Other microphone");
        expect (p, { 1, 0 }, "second device again");
        f.open ("Microphone", "Interface", 2, 2);
        expect (p, { 2, 3 }, "first active inputs");
    }
    static void fewer()
    {
        Host f;
        f.change ("Interface");
        Page p (f.engine, {});
        inputs (p);
        choose (p, { 2, 3 });
        f.change ("Interface", 2);
        expect (p, { 2, 3 }, "missing inputs replaced");
        check (p.leftInput.getText().contains (juce::String::fromUTF8 ("사용할 수 없음"))
               && p.connectionReadiness (true).contains (juce::String::fromUTF8 ("마이크 입력 3")), "missing input not reported");
        choose (p, { 1, 0 });
        check (p.connectionReadiness (true).isEmpty(), "new choice refused: " + p.connectionReadiness (true).toStdString());
        f.change ("Interface");
        expect (p, { 1, 0 }, "last choice");
        f.change ("Microphone", 1);
        expect (p, { 0, 1 }, "one input");
        check (p.rightInput.getText().contains (juce::String::fromUTF8 ("사용할 수 없음")), "missing second input not shown");
    }
    static std::array<int, 2> shown (Page& p) { return { p.leftInput.getSelectedId() - 1, p.rightInput.getSelectedId() - 1 }; }
    static void finish (Page& p)
    {
        if (p.busy) p.cancel();
        for (int i = 0; i < 2000 && p.busy; ++i) { settle(); p.timerCallback(); juce::Thread::sleep (2); }
        check (! p.busy, "measurement not cancelled");
    }
    // The device changes and nothing refreshes the page before the user acts.
    static void latestChoice()
    {
        const auto swap = [] (Page& p) { p.swapInputs.onClick(); };
        const auto left = [] (Page& p) { p.leftInput.setSelectedId (4, juce::sendNotificationSync); };
        for (bool hp : { true, false })
        {
            Host f;
            f.engine.setProcessorOutputChannelCount (2);
            f.change ("Interface");
            Page p (f.engine, {}, hp);
            p.setSize (850, 900);
            const auto start = [&] (std::array<int, 2> wanted, const std::string& when)
            {
                check (shown (p) == wanted, when + ": shown " + inputText (shown (p)) + " instead of " + inputText (wanted));
                p.startCapture (false);
                check (p.busy && p.captureInputs == wanted, when + ": measured " + inputText (p.captureInputs) + " instead of "
                       + inputText (wanted) + ", " + p.status.getText().toStdString());
                finish (p);
            };
            expect (p, { 0, 1 }, "first device");
            f.change ("Other microphone");
            swap (p);
            start ({ 1, 0 }, "swap");
            f.change ("Interface");
            expect (p, { 0, 1 }, "choice stored for the first device");
            f.change ("Microphone");
            left (p);
            start ({ 3, 1 }, "left input");
            f.change ("Other microphone"); // It has its own order, the screen still shows 4,2.
            swap (p);
            start ({ 1, 3 }, "swap of the shown order");

            f.change ("Interface");
            p.startCapture (false);
            check (! p.busy && shown (p) == std::array { 0, 1 } && p.status.getText().contains (juce::String::fromUTF8 ("입력 1"))
                   && p.status.getText().contains (juce::String::fromUTF8 ("입력 2")), "started with inputs that were not shown: "
                   + inputText (p.captureInputs) + ", " + p.status.getText().toStdString());
            check (shows (p, juce::String::fromUTF8 ("Interface · 왼쪽 귀: 입력 1; 오른쪽 귀: 입력 2")), "change not visible");
            start ({ 0, 1 }, "second press");
            f.open ("Interface", "Interface", 2, 2);
            p.startCapture (false);
            check (! p.busy, "started with other inputs of the same device");
            start ({ 2, 3 }, "second press, other inputs");
        }
        Host f;
        f.change ("Interface");
        Page p (f.engine, {}); // Never refreshed: the first two inputs are the ones on the screen.
        p.startCapture (false);
        check (! p.status.getText().contains (juce::String::fromUTF8 ("바뀌어")), "change reported at the first start");
        finish (p);
    }
    static void automatic()
    {
        Host f;
        f.change ("Interface", 2);
        Page p (f.engine, {});
        expect (p, { 0, 1 }, "first active inputs");
        f.open ("Interface", "Interface", 2, 2);
        expect (p, { 2, 3 }, "other inputs switched on");
        p.swapInputs.onClick();
        f.change ("Interface", 2);
        expect (p, { 3, 2 }, "chosen order replaced");
    }
    static void unconnected()
    {
        Host f;
        Page p (f.engine, {});
        p.swapInputs.onClick();
        expect (p, { 1, 0 }, "no device");
        f.change ("Interface");
        expect (p, { 1, 0 }, "order chosen before the first device");
    }
    static void input()
    {
        check (MeasurementAudioEngine::primaryInputName ("microphone", "speakers") == "microphone"
               && MeasurementAudioEngine::primaryInputName ("", "duplex") == "duplex", "output used for input");
    }
    static void platform()
    {
        Host f;
        Page p (f.engine, {});
        p.setSize (850, 900);
        p.receiverTools.setToggleState (true, juce::dontSendNotification);
        p.layoutContent();
        check (p.importWav.isVisible() && p.recordExternal.isVisible(), "external import lost");
       #if JUCE_WINDOWS
        check (p.choosePlayer.isVisible() && p.chooseMedia.isVisible() && p.playAndRecord.isVisible()
               && p.atmosDevice.isVisible() && ! p.choosePlayer.getBounds().isEmpty(), "Windows player controls unavailable");
        p.receiverTools.setToggleState (false, juce::dontSendNotification);
        p.layoutContent();
        check (! p.choosePlayer.isVisible() && ! p.playAndRecord.isVisible(), "Windows player controls stayed expanded");
       #else
        check (! p.choosePlayer.isVisible(), "Windows player offered");
        check (p.atmosNote.isVisible() && p.atmosNote.getText().contains ("Windows")
               && p.guideStatus.getText().contains (juce::String::fromUTF8 ("음성 안내는 Windows에서만")), "no reason for hidden controls");
        const auto gap = p.resultTitle.getY() - p.atmosNote.getBottom();
        check (gap > 0 && gap < 200,
               "gap left by hidden controls " + std::to_string (gap));
       #endif
    }
    static void report()
    {
        Host f;
        Page p (f.engine, {});
        ExportOutcome refused;
        check (! p.exportImpulseResponses (refused.report()) && refused.calls == 1 && refused.message.isNotEmpty(),
               "refused export says nothing");
       #if JUCE_MAC
        LayoutSweepSettings settings;
        settings.durationSeconds = 0.3;
        auto sequence = std::make_shared<Page::Sequence> (prepareLayoutSweepSequence (
            spatial::makeLayout (spatial::LayoutKind::stereo), { { "FL", 0, 0 }, { "FR", 1, 0 } }, settings));
        check ((bool) *sequence, "sequence");
        auto recovery = std::make_shared<Page::Recovery>();
        recovery->referenceOriginSample = sequence->settings.responsePreSamples;
        recovery->clock.rateRatio = 1;
        for (const auto& route : sequence->mapping)
            recovery->responses.push_back ({ route.channelId, route.outputChannel, false,
                { std::vector<float> ((size_t) sequence->settings.responseSamples, 0.1f) } });
        p.capturedSequence = sequence;
        p.recovery = recovery;
        p.resultInputs = { 0, -1 };
        ExportOutcome saved;
        p.exportReport = saved.report();
        p.launch (Page::Action::exportResponse, f.folder.path);
        saved.wait();
        check (saved.calls == 1 && saved.succeeded && saved.folder.getChildFile ("layout-response.json").existsAsFile(),
               "saved export not reported: " + std::to_string (saved.calls) + " " + saved.message.toStdString() + " " + saved.folder.getFullPathName().toStdString());
        ExportOutcome failed;
        p.exportReport = failed.report();
        p.launch (Page::Action::exportResponse, f.folder.path.getChildFile ("missing"));
        failed.wait();
        check (failed.calls == 1 && ! failed.succeeded && failed.folder == juce::File(), "failed export not reported");
       #endif
    }
};
namespace
{
using Stereo = MeasurementStereoWorkflowTestAccess;
using Omni = MeasurementOmniWorkflowTestAccess;
using Layout = LayoutSweepMeasurementTestAccess;
const Suite suite { "measureui", {
    { "grouped-calibration", groupedCalibration },
    { "package", package }, { "timing", Stereo::timing }, { "reject", Stereo::reject }, { "retry", Stereo::retry },
    { "correction", Stereo::correction }, { "device", Stereo::device }, { "guide", Stereo::guide },
    { "binaural-level", Stereo::notice }, { "target", Omni::target }, { "stored", Omni::stored },
    { "unconfirmed-ports", Omni::unconfirmedPorts },
    { "refusal", Omni::refusal }, { "stale", Omni::stale }, { "empty-curve", Omni::emptyCurve },
    { "toggle", Omni::toggle }, { "omni-level", Omni::notice }, { "pending-ear", Layout::left },
    { "silent-ear", Layout::silentEar },
    { "headphone-ports", Layout::duplicate }, { "player", Layout::player }, { "layout-level", Layout::notice },
    { "platform", Layout::platform }, { "bundle", Stereo::bundle }, { "xtc", Stereo::xtc },
    { "scroll", Omni::scroll }, { "epoch", Layout::epoch }, { "input", Layout::input },
    { "clock", Stereo::clock }, { "clock-flag", Stereo::flag }, { "ear-swap", Stereo::swapped },
    { "first-failure", Stereo::firstFailure }, { "reload", Omni::reload }, { "identity", Omni::identity },
    { "convention", Omni::convention }, { "report", Stereo::report }, { "omni-report", Omni::report },
    { "layout-report", Layout::report }, { "retake", Stereo::retake }, { "retake-xtc", Stereo::retakeXtc },
    { "windows-pair", Stereo::windowsPair }, { "one-clock", Stereo::oneClock }, { "reconnect", Stereo::reconnect },
    { "unplug", Stereo::unplug }, { "ear-devices", Stereo::devices }, { "ear-missing", Stereo::fewer },
    { "calibration-provenance", Stereo::calibrationProvenance }, { "stale-calibration", Stereo::staleCalibration },
    { "correction-inputs", Stereo::correctionInputs }, { "mode-switch", Stereo::modeSwitch }, { "omni-reconnect", Omni::reconnect }, { "omni-unplug", Omni::unplug },
    { "omni-devices", Omni::devices }, { "omni-missing", Omni::fewer }, { "omni-other-input", Omni::otherInput },
    { "layout-unplug", Layout::unplug }, { "layout-devices", Layout::devices }, { "layout-missing", Layout::fewer },
    { "layout-unconnected", Layout::unconnected }, { "layout-latest", Layout::latestChoice }, { "layout-automatic", Layout::automatic },
    { "ear-automatic", Stereo::automatic }, { "omni-automatic", Omni::automatic }, { "omni-reopened", Omni::reopened },
    { "omni-older-file", Omni::olderFile }, { "disconnected", Stereo::disconnected }
} };
}
}

