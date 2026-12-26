// SPDX-License-Identifier: AGPL-3.0-only
#include "AppTest.h"
#include "Audio/Engine/AudioEngine.h"
#include "Audio/Spatial/SpatialGraph.h"
#include "Persistence/AppStateStore.h"
#include "Routing/InputConvolutionOperations.h"
#include "Routing/LinkGroupOperations.h"
#include "Routing/RewEqImport.h"
#include "Routing/TrOutputProcessing.h"
#include "Persistence/PlaybackOutputStateSerializer.h"
#include "Persistence/SystemPresetSerializer.h"
#include "InlineFeatureHost.h"
#include "Ui/RoomCorrection/SpeakerLayoutComponent.h"
#include "Ui/RoomCorrection/HardwareOutputProcessingComponent.h"
#include "Ui/RoomCorrection/DeviceResponsePage.h"
#include "Ui/Routing/BusMatrixSnapshot.h"
#include "Ui/Routing/ChannelPanelComponent.h"
#include "Ui/Routing/PeqEditorComponent.h"
#include "Ui/Routing/PlaybackOutputController.h"
#include "Ui/Routing/PlaybackOutputControls.h"
#include "Ui/Routing/RoutingComponent.h"
#include "Ui/Routing/RoutingInteractionController.h"
#include "Ui/Spatial/SpatialSession.h"

#if JUCE_MAC
 #include <CoreFoundation/CFRunLoop.h>
#elif JUCE_WINDOWS
 #ifndef NOMINMAX
  #define NOMINMAX
 #endif
 #include <windows.h>
#endif

namespace xtc
{
struct PeqTextTestAccess
{
    static auto& rows (PeqEditorComponent& e) { return e.rows; }
    static juce::String status (PeqEditorComponent& e) { return e.importStatusLabel.getText(); }
    static juce::String headroom (PeqEditorComponent& e) { return e.headroomLabel.getText(); }
    static bool key (PeqEditorComponent& e, const juce::KeyPress& k) { return e.handleClipboardKey (k, nullptr); }
    static juce::String copyTip (PeqEditorComponent& e) { return e.copyEqButton.getTooltip(); }
    static void clipboard (PeqEditorComponent& e, juce::String& text)
    { e.writeClipboard = [&text] (const juce::String& t) { text = t; }; e.readClipboard = [&text] { return text; }; }
};

struct RoutingInlineTestAccess
{
    static void consume (RoutingComponent& r) { r.consumePendingRoomCorrectionRequest(); }
    static void applyAfterReady (RoutingComponent& r, const RoutingState& saved)
    {
        r.pendingSavedRouting = saved;
        r.applySavedRouting (r.audioEngine.getRoutingRestoreGeneration(), (int) saved.inputChannels.size());
    }
    static bool retryable (RoutingComponent& r, int width)
    {
        return r.pendingSavedRouting && (int) r.desiredRoutingState().inputChannels.size() == width
            && !r.lastRestoreAttemptGeneration;
    }
    static PeqEditorComponent* editor (RoutingComponent& r) { return dynamic_cast<PeqEditorComponent*> (r.activeFeatureEditor.getComponent()); }
    static RoutingState& state (RoutingComponent& r) { return r.routingState; }
    static bool sync (RoutingComponent& r, juce::String& e) { return r.syncEngineToState (&e); }
    static void create (RoutingComponent& r, int host) { createLinkGroup (r.routingState.linkGroups, ChannelLayer::hardwareOutput, host); }
    static void join (RoutingComponent& r, int channel)
    {
        addChannelToLinkGroup (r.routingState.linkGroups, 0, channel);
        copyLinkedChannelSettings (r.routingState, ChannelLayer::hardwareOutput, r.routingState.linkGroups[0].hostChannel);
    }
    static void leave (RoutingComponent& r, int channel) { removeChannelFromLinkGroup (r.routingState.linkGroups, 0, channel); }
};

// Routing UI owns this friend. EngineTest uses CoreEngineTestAccess.
struct AudioEngineTestAccess
{
    static void pollDevice (AudioEngine& e) { e.timerCallback(); }
    static void useStoppedTap (AudioEngine& e) { e.inputSourceMode.store ((int) ProcessorInputSourceMode::wasapiSystemLoopback); }
};

struct PlaybackOutputControllerTestAccess
{
    static PlaybackOutputState& data (PlaybackOutputController& c) { return c.data; }
    static void hold (PlaybackOutputController& c) { c.waiting = true; }
    static bool settled (PlaybackOutputController& c) { return ! c.pending && ! c.waiting && c.bankInstalled; }
    static void changed (PlaybackOutputController& c) { c.changed (true); }
    static void tick (PlaybackOutputController& c) { c.timerCallback(); }
};
}

namespace
{
using namespace xtc;
using namespace sparc::test;
using Peq = PeqTextTestAccess;
using Route = RoutingInlineTestAccess;
using Bank = PlaybackOutputControllerTestAccess;

juce::String ko (const char* text) { return juce::String::fromUTF8 (text); }

void contains (const juce::String& text, const char* wanted, const std::string& what)
{ check (text.contains (ko (wanted)), what + ": \"" + wanted + "\" is missing in \"" + text.toStdString() + "\""); }

// Zero handles what is there without waiting for more.
void pumpMessages (double milliseconds)
{
    const auto end = juce::Time::getMillisecondCounterHiRes() + milliseconds;
    do
    {
       #if JUCE_MAC
        CFRunLoopRunInMode (kCFRunLoopDefaultMode, milliseconds > 0 ? 0.002 : 0.0, true);
       #elif JUCE_WINDOWS
        MSG message;
        while (PeekMessage (&message, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage (&message); DispatchMessage (&message); }
        if (milliseconds > 0) juce::Thread::sleep (1);
       #else
        if (milliseconds > 0) juce::Thread::sleep (1);
       #endif
    }
    while (juce::Time::getMillisecondCounterHiRes() < end);
}


// Endpoints without hardware, registered before the engine starts so that JUCE
// never creates its own driver types.
struct FakeOutput final : juce::AudioIODevice
{
    explicit FakeOutput (const juce::String& deviceName) : AudioIODevice (deviceName, "RoutingFake"), outs (deviceName == "Wide" ? 64 : deviceName == "Two" ? 2 : 8) { current = this; }
    ~FakeOutput() override { close(); if (current == this) current = nullptr; }
    static juce::StringArray names (int count) { juce::StringArray a; for (int i = 0; i < count; ++i) a.add ("Port " + juce::String (i + 1)); return a; }
    juce::StringArray getOutputChannelNames() override
    {
        if (getName() == "Ambiguous") return { "A", "A", "", "", "B", "B", "C", "C" };
        return names (outs);
    }
    juce::StringArray getInputChannelNames() override { return names (2); }
    juce::Array<double> getAvailableSampleRates() override { return { 48000.0 }; }
    juce::Array<int> getAvailableBufferSizes() override { return { 512 }; }
    int getDefaultBufferSize() override { return 512; }
    juce::String open (const juce::BigInteger& in, const juce::BigInteger& out, double, int) override
    { activeIn = in; activeOut = out; activeIn.setRange (2, 512, false); activeOut.setRange (outs, 512, false); opened = true; return {}; }
    void close() override { stop(); opened = false; }
    bool isOpen() override { return opened; }
    void start (juce::AudioIODeviceCallback* next) override { if (next) next->audioDeviceAboutToStart (this); callback = next; }
    void stop() override { if (auto* old = std::exchange (callback, nullptr)) old->audioDeviceStopped(); }
    bool isPlaying() override { return callback != nullptr; }
    juce::String getLastError() override { return {}; }
    int getCurrentBufferSizeSamples() override { return 512; }
    double getCurrentSampleRate() override { return 48000.0; }
    int getCurrentBitDepth() override { return 32; }
    juce::BigInteger getActiveOutputChannels() const override { return activeOut; }
    juce::BigInteger getActiveInputChannels() const override { return activeIn; }
    int getOutputLatencyInSamples() override { return 0; }
    int getInputLatencyInSamples() override { return 0; }
    inline static FakeOutput* current = nullptr;
    int outs;
    bool opened = false;
    juce::BigInteger activeIn, activeOut;
    juce::AudioIODeviceCallback* callback = nullptr;
};

struct FakeOutputs final : juce::AudioIODeviceType
{
    FakeOutputs() : AudioIODeviceType ("RoutingFake") {}
    void scanForDevices() override {}
    juce::StringArray getDeviceNames (bool) const override { return present ? juce::StringArray { "Eight", "Two", "Other", "Ambiguous", "Wide" } : juce::StringArray(); }
    inline static bool present = true;
    int getDefaultDeviceIndex (bool) const override { return 0; }
    int getIndexOfDevice (juce::AudioIODevice* d, bool) const override { return d ? getDeviceNames (false).indexOf (d->getName()) : -1; }
    bool hasSeparateInputsAndOutputs() const override { return false; }
    juce::AudioIODevice* createDevice (const juce::String& out, const juce::String&) override { return new FakeOutput (out); }
};

struct Desk
{
    ScopedFolder folder;
    juce::ApplicationProperties properties;
    AppStateStore store { properties, folder.path };
    AudioEngine engine;
    std::unique_ptr<RoutingComponent> routing;
    std::shared_ptr<measurements::RoomCorrectionWorkspace> workspace = std::make_shared<measurements::RoomCorrectionWorkspace>();
    std::unique_ptr<SpatialSession> session;
    std::unique_ptr<PlaybackOutputController> outputs;
    std::vector<float> in = std::vector<float> (512), out = std::vector<float> (512 * 64);

    Desk()
    {
        store.beginProjectSession();
        engine.getDeviceManager().addAudioDeviceType (std::make_unique<FakeOutputs>());
        juce::String error;
        check (engine.initialise (error, {}, {}, 0), "Engine: " + error.toStdString());
        check (FakeOutput::current != nullptr, "The test endpoint did not open");
        routing = std::make_unique<RoutingComponent> (store, engine);
        routing->setCanonicalNavigation (true);
        routing->setBounds (0, 0, 1200, 900);
        run ([this] { return engine.isRoutingRestoreReady() && routing->getHardwareOutputCount() == 8; }, "Initial routing");
    }

    ~Desk() { outputs.reset(); session.reset(); routing.reset(); }

    void audio (int blocks = 1)
    {
        for (; blocks > 0; --blocks)
        {
            auto* device = FakeOutput::current;
            if (! device || ! device->callback) return;
            const float* ins[2] { in.data(), in.data() };
            float* outs[64]; for (int i = 0; i < device->outs; ++i) outs[i] = out.data() + i * 512;
            device->callback->audioDeviceIOCallbackWithContext (ins, device->activeIn.countNumberOfSetBits(), outs,
                                                               device->activeOut.countNumberOfSetBits(), 512, {});
        }
    }

    // Audio, the message loop and the controller's timer advance together, without
    // waiting for the 100 ms of that timer. The limit only bounds a failure.
    bool reach (const std::function<bool()>& done, double limitMs)
    {
        const auto end = juce::Time::getMillisecondCounterHiRes() + limitMs;
        while (! done()) { if (juce::Time::getMillisecondCounterHiRes() > end) return false; step(); }
        return true;
    }
    void step() { audio (4); engine.reclaimCompletedRoutingTransitions(); if (outputs) Bank::tick (*outputs); pumpMessages (0); }
    // Every running transition has ended and the controller has seen the result.
    void settle()
    {
        for (int i = 0; i < 3; ++i) step();
        run ([this] { return engine.isRoutingRestoreReady() && ! routing->hasPendingLiveEdits() && ! engine.isSpatialModeTransitionActive()
                          && (! engine.isPlaybackOutputHeld() || engine.isPlaybackOutputHoldSettled()); }, "Transition");
        for (int i = 0; i < 3; ++i) step();
    }
    void run (const std::function<bool()>& done, const std::string& what, double limitMs = 60000)
    {
        if (! reach (done, limitMs)) throw Failure (what + (outputs ? " (" + outputs->status().toStdString() + ")" : ""));
    }
    void idle (double milliseconds) { reach ([] { return false; }, milliseconds); }
    // Every step is one tick of the controller, so 40 stand for four seconds.
    void steps (int count) { while (--count >= 0) step(); }

    ChannelDspConfig& dsp (int output) { return Route::state (*routing).outputChannels[(size_t) output].dsp; }
    OutputChannelConfig played (int output) { return engine.getRoutingState().outputChannels[(size_t) output]; }
    const OutputChannelConfig& saved (int output, int bank = 0) { return outputs->state().banks[(size_t) bank].routing.outputChannels[(size_t) output]; }
    void install (const char* what)
    {
        run ([this] { return engine.isRoutingRestoreReady(); }, "Earlier transition");
        juce::String error;
        check (Route::sync (*routing, error), std::string (what) + ": " + error.toStdString());
    }

    // Every new assignment takes half a second to prepare the renderer. Tests that only
    // follow ports through many confirmations pass false and play without it.
    void playback (bool renderer = true, const std::vector<juce::String>& positions = { "FL", "FR", "FC", "SUB1", "SL", "SR", "BL", "BR" })
    {
        session = std::make_unique<SpatialSession> (store, engine);
        if (! renderer)
        {
            session->useLegacy();
            // Its first output matrix belongs to the start; without a renderer no other follows.
            run ([this] { return engine.getAcceptedSpatialState().matrices != nullptr && ! session->getPreparationStatus().preparing; }, "Renderer off");
        }
        outputs = std::make_unique<PlaybackOutputController> (store, engine, *routing, *session, workspace);
        // The same request the renderer page makes for a plain stereo programme.
        outputs->requestDestination = [this, renderer] (PlaybackOutputType type, juce::String&)
        {
            auto next = session->configuration();
            next.enabled = renderer; next.stereoListening = true;
            next.rendererMode = spatial::RendererMode::direct;
            next.speakerXtcEnabled = next.sharedModel = false;
            next.rawBrirPlayback = next.projectWorkflow = next.roleManagedOutputs = next.fixedRmsGain = next.spatialAutoGain = true;
            const auto target = type == PlaybackOutputType::headphones ? spatial::RenderDestination::headphones : spatial::RenderDestination::speakers;
            const bool staged = next.destination != target;
            next.destination = target;
            if (! renderer) { session->configuration() = next; return true; }
            if (staged) session->stageRendererDraft (next);
            session->editRendererControls (next);
            return true;
        };
        layout (positions);
    }
    void ready (const std::string& what, double limitMs = 60000)
    { run ([this] { return Bank::settled (*outputs) && ! engine.isPlaybackOutputHeld() && engine.isRoutingRestoreReady(); }, what, limitMs); }
    void layout (const std::vector<juce::String>& positions)
    {
        juce::String error;
        check (outputs->setLayout (positions, error), "Layout: " + error.toStdString());
        ready ("Playback did not start after applying the layout");
    }
    void device (const juce::String& name, std::vector<int> channels)
    {
        auto& manager = engine.getDeviceManager();
        auto setup = manager.getAudioDeviceSetup();
        setup.outputDeviceName = setup.inputDeviceName = name;
        setup.useDefaultInputChannels = setup.useDefaultOutputChannels = false;
        setup.inputChannels.clear(); setup.inputChannels.setRange (0, 2, true);
        setup.outputChannels.clear(); for (const int c : channels) setup.outputChannels.setBit (c);
        const auto error = manager.setAudioDeviceSetup (setup, true);
        check (error.isEmpty(), "Device: " + error.toStdString());
        engine.handleOutputDeviceConfigurationChanged();
        // The engine looks twice a second whether the new stream runs. Ask it at every step.
        run ([&] { AudioEngineTestAccess::pollDevice (engine);
                   return engine.getActiveOutputChannelCount() == (int) channels.size() && engine.isRoutingRestoreReady(); }, "Device channels");
    }
    void measure (int output)
    {
        measurements::MeasurementPath p;
        p.key = { { measurements::MeasurementTargetDomain::hardwareOutput, output }, measurements::MeasurementReceiverRole::omnidirectionalMicrophone };
        p.stableLabel = "FL"; p.sampleRate = 48000.0; p.playbackOutputChannel = p.routingOutputIndex = output; p.physicalMicChannel = 0;
        p.impulseSamples.assign (4096, 0.0f); p.impulseSamples[100] = 0.5f; p.validatedDirectPeakSample = 100;
        juce::String error;
        check (workspace->replaceTarget (p.key.target, { p }, error), "Measurement: " + error.toStdString());
    }
    size_t measured (const measurements::RoomCorrectionWorkspace::Snapshot& s) { return s.measurements.pathsInDisplayOrder().size(); }
    juce::File impulse (const char* name, float gain = 0.5f)
    {
        const auto file = folder.path.getChildFile (ko (name));
        std::unique_ptr<juce::OutputStream> stream = file.createOutputStream();
        juce::WavAudioFormat wav;
        auto writer = wav.createWriterFor (stream, juce::AudioFormatWriterOptions{}.withSampleRate (48000.0).withNumChannels (1)
            .withBitsPerSample (32).withSampleFormat (juce::AudioFormatWriterOptions::SampleFormat::floatingPoint));
        juce::AudioBuffer<float> b (1, 256); b.clear(); b.setSample (0, 0, gain);
        check (writer != nullptr && writer->writeFromAudioSampleBuffer (b, 0, 256), "Could not write a FIR");
        return file;
    }
};

template <typename T> T* find (juce::Component& c, const std::function<bool(T&)>& wanted)
{
    for (auto* child : c.getChildren())
    {
        if (auto* t = dynamic_cast<T*> (child); t && wanted (*t)) return t;
        if (auto* deeper = find<T> (*child, wanted)) return deeper;
    }
    return nullptr;
}
juce::Slider& slider (juce::Component& c, const char* name)
{
    auto* s = find<juce::Slider> (c, [name] (auto& x) { return x.getName() == ko (name); });
    check (s != nullptr, std::string ("No slider ") + name);
    return *s;
}

juce::MouseEvent mouse (juce::Component& c, juce::Point<float> at, juce::Point<float> down, bool dragged)
{
    return { juce::Desktop::getInstance().getMainMouseSource(), at, juce::ModifierKeys (juce::ModifierKeys::leftButtonModifier),
             1.0f, 0.0f, 0.0f, 0.0f, 0.0f, &c, &c, juce::Time::getCurrentTime(), down, juce::Time::getCurrentTime(), 1, dragged };
}

// One mouse event per audio block is about 94 Hz, faster than the 50 ms output crossfade.
void eqDrag()
{
    Desk d;
    d.routing->openHardwareOutputEq (0);
    juce::Component::SafePointer<PeqEditorComponent> editor (Route::editor (*d.routing));
    check (editor != nullptr, "No EQ editor");
    auto& row = Peq::rows (*editor)[0];
    row.enabled->setToggleState (true, juce::sendNotificationSync);
    if (! editor->getConfig().peqBands[0].enabled) row.enabled->onClick();
    d.run ([&] { return d.engine.isRoutingRestoreReady() && d.played (0).dsp.peqBands[0].enabled; }, "Band 1 was not switched on");
    const juce::Component::SafePointer<juce::Slider> gain (row.gain.get());
    const juce::Point<float> down ((float) gain->getWidth() * 0.45f, (float) gain->getHeight() * 0.5f);
    gain->mouseDown (mouse (*gain, down, down, false));
    double shown = 0;
    for (int i = 1; i <= 20; ++i)
    {
        d.audio();
        check (gain != nullptr, "The dragged slider was destroyed before mouse event " + std::to_string (i));
        gain->mouseDrag (mouse (*gain, { down.x + 2.0f * (float) i, down.y }, down, true));
        if (gain) shown = gain->getValue();
    }
    check (gain != nullptr, "The dragged slider was destroyed");
    gain->mouseUp (mouse (*gain, { down.x + 40.0f, down.y }, down, true));
    d.run ([&] { return std::abs (d.played (0).dsp.peqBands[0].gainDb - shown) < 1e-9; }, "The final EQ value never reached the engine");
    checkNear (editor->getConfig().peqBands[0].gainDb, shown, 1e-9, "The editor shows another value");
    check (! d.routing->hasPendingLiveEdits(), "A finished edit is still reported as pending");
}

void eqMissingFilter()
{
    // A permanent refusal must be shown, and must not be retried or accepted.
    Desk d;
    d.routing->openHardwareOutputEq (0);
    auto& editor = *Route::editor (*d.routing);
    check (editor.importEqText ("Filter 1: ON PK Fc 100 Hz Gain -6 dB Q 1"), "Import failed");
    auto next = d.engine.getRoutingState();
    next.outputChannels[1].dsp.gainDb = -3;
    d.run ([&] { return d.engine.isRoutingRestoreReady(); }, "Transition");
    juce::String error;
    check (d.engine.setRoutingState (next, error), "Other edit");
    auto changed = editor.getConfig(); changed.gainDb = -4;
    editor.setConfig (changed);
    Peq::rows (editor)[0].gain->setValue (-9, juce::sendNotificationSync);
    d.settle();
    checkNear (d.played (0).dsp.peqBands[0].gainDb, -6, 1e-9, "A stale editor overwrote a newer routing state");
    checkNear (d.played (1).dsp.gainDb, -3, 1e-9, "The newer routing state was lost");
}

void rejectedResponseFir()
{
    Desk d; d.playback (false); d.settle();
    const auto previous = d.played (0).speakerCalibration;
    const auto invalid = d.folder.path.getChildFile ("invalid.wav");
    check (invalid.replaceWithText ("not a WAV file"), "Cannot create malformed correction FIR");
    auto draft = previous;
    draft.enabled = true;
    draft.convolution = { InputConvolutionMode::customFile, invalid.getFullPathName(), -1 };
    const auto revision = d.engine.getRoutingRevision();
    const auto restore = d.engine.getRoutingRestoreGeneration();
    juce::String error;
    const auto apply = [&] { return d.routing->setDeviceResponse (0, false, draft, revision, restore, 0, error); };
    check (! apply() && error.isNotEmpty(), "An immediate FIR failure was reported as success");
    check (d.played (0).speakerCalibration == previous && d.engine.getRoutingRevision() == revision,
           "The refused response replaced the installed correction");
    // Retry before the deferred failure callbacks run.
    draft.convolution.filePath = d.impulse ("valid.wav").getFullPathName();
    check (apply() && error.isEmpty(), "The previous failure blocked the next valid response");
    d.settle();
    check (d.played (0).speakerCalibration == draft, "The valid response was lost after the timer ran");
}

void wideOutputBank()
{
    Desk d; d.playback (false);
    std::vector<int> ports (64);
    for (int i = 0; i < 64; ++i) ports[(size_t) i] = i;
    d.device ("Wide", ports); d.settle();
    check (d.outputs->state().layout.outputChannels.size() == 32 && d.engine.getRoutingState().outputChannels.size() == 64,
           "Expected a 32-row document on a 64-channel device");
    d.run ([&] { return d.routing->getHardwareOutputCount() == 64; }, "Wide routing snapshot");
    d.dsp (31).gainDb = -7;
    d.install ("Edit before layout confirmation");
    checkNear (d.outputs->capture().active().routing.outputChannels[31].dsp.gainDb, -7, 0, "The new row lost its edit");
    check (d.saved (31).role == OutputRole::none, "The placeholder became a confirmed speaker");
    d.settle();
    std::vector<juce::String> layout (32, "None");
    layout[0] = "FL"; layout[1] = "FR"; layout[31] = "SPK32";
    d.layout (layout); d.settle();
    d.dsp (0).gainDb = -8;
    d.dsp (31).gainDb = -12;
    d.install ("Edit the first and last bank rows");
    d.outputs->select (PlaybackOutputType::headphones);
    checkNear (d.saved (0).dsp.gainDb, -8, 0, "Switching lost the first row");
    checkNear (d.saved (31).dsp.gainDb, -12, 0, "Switching lost the last row");
    d.outputs->select (PlaybackOutputType::speakers);
    check (d.outputs->showsStoredRouting() && d.played (32).role == OutputRole::speaker, "Expected an extra live output");
    DeviceResponsePage page (*d.routing, d.engine, d.store, false);
    auto* targets = find<juce::ComboBox> (page, [] (auto& box) { return box.getComponentID() == "response.targets"; });
    check (targets && targets->indexOfItemId (32) >= 0 && targets->indexOfItemId (33) < 0, "Editor advertised an unstored output");

    juce::String error;
    OutputResponseCalibration response;
    response.enabled = true;
    const auto apply = [&] (int row)
    {
        return d.routing->setDeviceResponse (row, false, response, d.engine.getRoutingRevision(),
                                             d.engine.getRoutingRestoreGeneration(), 0, error);
    };
    const auto before = d.outputs->revision();
    check (!apply (32) && error.isNotEmpty(), "Output 33 accepted by a 32-row bank");
    d.routing->editOutputLive (32, false, -17);
    const auto bad = d.folder.path.getChildFile ("broken.wav");
    check (bad.replaceWithText ("not audio"), "Write invalid FIR");
    response.convolution = { InputConvolutionMode::customFile, bad.getFullPathName(), -1 };
    check (!apply (31) && error.isNotEmpty() && d.outputs->revision() == before
        && !d.saved (31).speakerCalibration.enabled, "Rejected edits changed the held bank");
    response.convolution.filePath = d.impulse ("good.wav").getFullPathName();
    check (apply (31) && error.isEmpty() && d.saved (31).speakerCalibration == response, "Valid held-bank response refused");
    d.ready ("Reinstall the wide bank");
    checkNear (d.played (0).dsp.gainDb, -8, 0, "Reinstall lost the first gain");
    check (d.played (31).speakerCalibration == response, "Reinstall lost output 32's response");
}

void stoppedTapRestore()
{
    Desk d;
    auto saved = d.engine.getRoutingState();
    saved.inputChannels.resize (6);
    AudioEngineTestAccess::useStoppedTap (d.engine);
    check (!d.engine.getLoopbackCaptureDiagnostics().running, "Tap must be stopped");
    // Enter immediately after the last readiness check saw six live inputs.
    Route::applyAfterReady (*d.routing, saved);
    check (Route::retryable (*d.routing, 6), "Stereo fallback consumed a six-channel restore");
    saved.inputChannels.resize (2);
    Route::applyAfterReady (*d.routing, saved);
    check (Route::retryable (*d.routing, 2), "A matching cached width was mistaken for a running tap");
}

void queuedFilterBatches()
{
    Desk d;
    RoutingInteractionController edits (*d.routing);
    const auto first = d.impulse ("first.wav"), second = d.impulse ("second.wav");
    d.dsp (0).gainDb = -1;
    d.install ("Prepare an output runtime"); d.settle();
    d.dsp (0).gainDb = -3;
    d.install ("Start a crossfade");
    check (!d.engine.isRoutingRestoreReady(), "Expected a running output transition");
    int installed = 0;
    const auto batch = [&] (std::vector<int> targets, const juce::File& file)
    {
        edits.submitEdit (RoutingInteractionController::EditKind::filter, ChannelLayer::hardwareOutput, -1,
            [targets, path = file.getFullPathName()] (RoutingState& state)
            {
                for (int target : targets)
                    state.outputChannels[(size_t) target].convolution = { InputConvolutionMode::customFile, path, -1 };
            },
            [&] (bool success, const juce::String&) { if (success) ++installed; }, targets);
    };
    batch ({ 1, 2 }, second);
    batch ({ 3, 4 }, second);
    batch ({ 2, 1 }, first); // Same set replaces the first batch, preserving the other pair.
    check (installed == 0 && edits.hasPendingEdits(), "The batches did not wait for the crossfade");
    d.audio (16);
    juce::String error;
    check (edits.flushPendingEdits (error) && installed == 2, "Two independent FIR batches must finish");
    for (int i = 1; i <= 4; ++i)
        checkText (d.played (i).convolution.filePath, (i <= 2 ? first : second).getFullPathName(), "FIR batch output");
}

void stripDrag()
{
    Desk d;
    Route::create (*d.routing, 0); Route::join (*d.routing, 1);
    d.install ("Link");
    ChannelPanelComponent strip (*d.routing, 0);
    strip.setBounds (0, 0, 120, 302);
    auto& gain = slider (strip, "출력 게인 (dB)");
    auto& delay = slider (strip, "출력 지연 (ms)");
    for (int i = 1; i <= 12; ++i)
    {
        gain.setValue (0.5 * i, juce::sendNotificationSync);
        d.audio();
        delay.setValue (i, juce::sendNotificationSync);
        strip.refreshFromState();
        checkNear (gain.getValue(), 0.5 * i, 1e-9, "The strip jumped back while its edit was waiting");
    }
    d.run ([&] { return std::abs (d.played (0).dsp.gainDb - 6) < 1e-9 && std::abs (d.played (0).dsp.delayMs - 12) < 1e-9; },
           "The last strip value never reached the engine");
    checkNear (d.played (1).dsp.gainDb, 6, 1e-9, "Linked output gain");
    checkNear (d.played (1).dsp.delayMs, 12, 1e-9, "Linked output delay");
    strip.refreshFromState();
    checkNear (gain.getValue(), 6, 1e-9, "Strip gain");
}

void linkKeepsRole()
{
    Desk d;
    auto& route = Route::state (*d.routing).outputChannels;
    route[0].role = OutputRole::speaker; route[0].speakerPosition = "FL"; route[0].source = OutputSourceSelect::off;
    route[3].role = OutputRole::lfe; route[3].speakerPosition = "SUB1"; route[3].source = outputSourceForInputChannel (3);
    route[0].dsp.gainDb = -4; route[3].dsp.gainDb = -1;
    d.install ("Layout");
    Route::create (*d.routing, 0); Route::join (*d.routing, 3);
    d.install ("Link");
    auto sub = d.played (3);
    check (sub.role == OutputRole::lfe && sub.speakerPosition == "SUB1", "Linking turned the SUB into another speaker");
    check (sub.source == outputSourceForInputChannel (3), "Linking replaced the SUB feed");
    checkNear (sub.dsp.gainDb, -4, 1e-9, "The link group does not share its gain");
    Route::leave (*d.routing, 3);
    d.install ("Leave");
    check (d.played (3).role == OutputRole::lfe, "Leaving the group did not keep the SUB");
}

void deviceRoundTrip()
{
    Desk d; d.playback();
    for (int i = 0; i < 8; ++i) { d.dsp (i).gainDb = -10 - i; d.dsp (i).delayMs = 1 + i; }
    d.install ("Corrections"); d.settle();
    d.device ("Two", { 0, 1 });
    d.settle();
    d.device ("Eight", { 0, 1, 2, 3, 4, 5, 6, 7 });
    d.ready ("Playback did not return with the original device");
    for (int i = 0; i < 8; ++i)
    {
        const auto where = "Output " + std::to_string (i + 1);
        checkNear (d.played (i).dsp.gainDb, -10 - i, 1e-9, where + " gain after changing the device and back");
        checkNear (d.saved (i).dsp.delayMs, 1 + i, 1e-9, where + " saved delay");
    }
    check (d.played (3).role == OutputRole::lfe, "SUB role");
}

void channelUnticked()
{
    Desk d; d.playback (false);
    for (int i = 0; i < 8; ++i) d.dsp (i).gainDb = -10 - i;
    d.install ("Corrections"); d.settle();
    d.device ("Eight", { 0, 1, 3, 4, 5, 6, 7 });
    d.settle();
    d.layout ({ "FL", "FR", "SUB1", "SL", "SR", "BL", "BR", "None" });
    const int physical[] { 0, 1, 3, 4, 5, 6, 7 };
    for (int i = 0; i < 7; ++i)
        checkNear (d.played (i).dsp.gainDb, -10 - physical[i], 1e-9, "The correction moved to another device channel at output " + std::to_string (i + 1));
    d.device ("Eight", { 0, 1, 2, 3, 4, 5, 6, 7 });
    d.settle();
    d.layout ({ "FL", "FR", "FC", "SUB1", "SL", "SR", "BL", "BR" });
    for (const int i : { 0, 1, 3, 4, 5, 6, 7 }) checkNear (d.played (i).dsp.gainDb, -10 - i, 1e-9, "Correction after ticking the channel again at output " + std::to_string (i + 1));
}

void heldMeasurements()
{
    Desk d; d.playback(); d.measure (0); d.settle();
    checkNear ((double) d.measured (d.outputs->capture().banks[0].room), 1, 0, "Measurement while playing");
    Bank::hold (*d.outputs);
    d.measure (1); d.measure (2);
    checkNear ((double) d.measured (d.outputs->capture().banks[0].room), 3, 0, "Measurements made while playback was held are missing in the project");
    d.outputs->configureHeadphoneChannels (6, 7);
    d.outputs->select (PlaybackOutputType::headphones);
    checkNear ((double) d.measured (d.workspace->snapshot()), 0, 0, "Headphones have their own measurements");
    d.outputs->select (PlaybackOutputType::speakers);
    checkNear ((double) d.measured (d.workspace->snapshot()), 3, 0, "Measurements after switching the output");
}

void missingFilter()
{
    Desk d; d.playback (false);
    const auto file = d.impulse ("보정.wav");
    auto& fir = Route::state (*d.routing).outputChannels[7].convolution;
    fir.mode = InputConvolutionMode::customFile; fir.filePath = file.getFullPathName();
    d.dsp (7).gainDb = -3;
    d.install ("FIR"); d.settle();
    d.outputs->configureHeadphoneChannels (0, 1);
    d.outputs->select (PlaybackOutputType::headphones); d.ready ("Headphones");
    file.deleteFile();
    d.outputs->select (PlaybackOutputType::speakers); d.settle(); d.steps (40);
    check (d.engine.isPlaybackOutputHeld(), "Playback continued without the assigned filter");
    contains (d.outputs->status(), "출력 8", "The missing filter message names no output");
    contains (d.outputs->status(), "보정.wav", "The missing filter message names no file");
    const auto message = d.outputs->status();
    d.settle();
    checkText (d.outputs->status(), message, "The message flickers");
    // Use the actual strip list. The previous headphone bank hides output 8.
    HardwareOutputProcessingComponent page (*d.routing, d.engine);
    page.setBounds (0, 0, 1000, 900);
    const auto& rows = page.getDisplayedOutputIndices();
    check (std::find (rows.begin(), rows.end(), 7) != rows.end(), "Held speaker row is hidden");
    auto* clear = find<juce::TextButton> (page, [] (auto& b)
    { return b.getButtonText() == ko ("지우기") && b.isVisible() && b.isEnabled(); });
    check (clear && clear->onClick, "Missing FIR has no reachable clear action");
    clear->onClick();
    d.ready ("Clearing the missing filter did not bring playback back");
    check (d.saved (7).convolution.filePath.isEmpty(), "The missing filter is still saved");
    check (d.saved (7, 1).convolution.filePath.isEmpty(), "Headphone correction changed");
    checkNear (d.played (7).dsp.gainDb, -3, 1e-9, "Clearing the filter lost the gain");
}

void missingFilterReturns()
{
    Desk d; d.playback (false);
    const auto file = d.impulse ("away.wav");
    auto& fir = Route::state (*d.routing).outputChannels[7].convolution;
    fir.mode = InputConvolutionMode::customFile; fir.filePath = file.getFullPathName();
    d.install ("FIR"); d.settle();
    d.outputs->configureHeadphoneChannels (0, 1);
    d.outputs->select (PlaybackOutputType::headphones); d.ready ("Headphones");
    const auto away = file.getSiblingFile ("elsewhere.wav");
    check (file.moveFileTo (away), "Move away");
    d.outputs->select (PlaybackOutputType::speakers); d.settle();
    check (d.engine.isPlaybackOutputHeld(), "Playback continued without the assigned filter");
    check (away.moveFileTo (file), "Move back");
    d.ready ("Playback did not return with the filter file");
    checkText (d.played (7).convolution.filePath, file.getFullPathName(), "Filter");
}

std::unique_ptr<OutputMimoRuntime> identityMatrix (const RoutingState& route, juce::String& error)
{
    auto a = std::make_shared<LowbandMimoArtifact>();
    a->backend = LowbandMimoArtifact::Backend::iir; a->stageId = "identity";
    a->offlineQualified = a->timingQualified = true; a->status = "offline_validated_pending_physical_acceptance";
    a->inputIds = { "FL" }; a->outputIds = { "FL" }; a->primaryOutputs = { 0 };
    a->pathDelaySamples = { 0 }; a->feed = { 0 }; a->direct.resize (1);
    return OutputMimoRuntime::prepare (a, route.outputChannels, 512, error);
}

void matrixThenHeadphones()
{
    Desk d; d.playback (false);
    d.engine.setPlaybackOutputHeld (true);
    d.run ([&] { return d.engine.isPlaybackOutputHoldSettled(); }, "Hold");
    juce::String error;
    auto matrix = identityMatrix (d.engine.getRoutingState(), error);
    check (matrix != nullptr, "Matrix: " + error.toStdString());
    check (d.engine.installMatrixCorrection (matrix, "identity", d.engine.getRoutingRevision(), error), "Install: " + error.toStdString());
    auto& bank = Bank::data (*d.outputs).banks[0];
    bank.mimoEnabled = true; bank.mimoSha256 = "identity"; bank.mimoOutputIds = { "FL" };
    d.engine.setPlaybackOutputHeld (false); d.settle();
    check (d.engine.matrixCorrectionStatus().active && ! d.engine.matrixCorrectionStatus().fault, "The matrix is not playing");
    // Headphones without assigned channels stay held, but must not block the way back.
    d.outputs->select (PlaybackOutputType::headphones); d.settle(); d.steps (40);
    bank.mimoEnabled = false;
    d.outputs->select (PlaybackOutputType::speakers);
    d.ready ("Speakers stay held after headphones");
    d.outputs->configureHeadphoneChannels (6, 7);
    d.outputs->select (PlaybackOutputType::headphones);
    d.ready ("Headphones");
    check (! d.engine.matrixCorrectionStatus().active, "The speaker matrix still runs on headphones");
}

void missingMatrix()
{
    Desk d; d.playback();
    const auto file = d.folder.path.getChildFile ("room.sparcmimo");
    file.deleteFile();
    auto& bank = Bank::data (*d.outputs).banks[0];
    bank.mimoFile = file.getFullPathName(); bank.mimoSha256 = "gone"; bank.mimoOutputIds = { "FL" };
    d.outputs->enableMatrixCorrection (true); d.settle(); d.steps (40);
    check (d.engine.isPlaybackOutputHeld(), "Playback continued without the assigned matrix");
    contains (d.outputs->status(), "room.sparcmimo", "The missing matrix message names no file");
    check (d.outputs->waitsForFilterFile(), "The dock is not told about the missing file");
    // A file that is there again but is not a matrix gets another answer.
    check (file.replaceWithText ("not a matrix"), "Write");
    d.run ([&] { return ! d.outputs->status().contains ("room.sparcmimo"); }, "The returned matrix file is ignored");
    check (! d.outputs->waitsForFilterFile(), "The dock still reports a missing file");
    check (d.engine.isPlaybackOutputHeld(), "Playback continued with a broken matrix");
    // The way out has to be on the page itself.
    juce::Component area; ui::InlineFeatureHost pane (area);
    area.setBounds (0, 0, 900, 800); area.addAndMakeVisible (pane); pane.setBounds (area.getLocalBounds());
    d.outputs->resolveInlineFeatureHost = [&pane] { return &pane; };
    d.outputs->showMimoDesigner(); d.idle (100);
    auto* page = pane.currentEditor(); check (page != nullptr, "The designer did not open");
    auto* use = dynamic_cast<juce::Button*> (page->findChildWithID ("mimo.outputEnabled"));
    auto* remove = dynamic_cast<juce::Button*> (page->findChildWithID ("mimo.outputRemove"));
    check (use && use->isVisible() && use->isEnabled() && use->getToggleState() && remove && remove->isVisible(),
           "The applied matrix cannot be switched off");
    use->setToggleState (false, juce::sendNotificationSync);
    d.ready ("Switching the matrix off did not bring playback back");
    checkText (Bank::data (*d.outputs).banks[0].mimoFile, file.getFullPathName(), "Switching off forgot the filter");
    check (pane.currentEditor() == page && ! use->getToggleState(), "Switching off closed the designer");
    remove->onClick(); d.ready ("Removing the matrix");
    check (Bank::data (*d.outputs).banks[0].mimoFile.isEmpty() && ! use->isVisible(), "The matrix is still assigned");
    d.outputs->resolveInlineFeatureHost = {};
}

// A refused room correction has to say why in the language of the page.
void refusedCorrection()
{
    Desk d; d.playback();
    const auto target = d.routing->getCurrentRoomCorrectionTargetSnapshot();
    check (target.has_value(), "No output target");
    int number = 0; juce::String last;
    const auto send = [&] (const juce::File& fir, OutputRole role, const char* plant)
    {
        measurements::RoomCorrectionApplyRequest r;
        r.sampleRate = target->sampleRate; r.expectedOutputChannelCount = target->outputChannelCount;
        r.expectedOutputRoles = target->outputRoles; r.expectedTopologyIdentifier = target->topologyIdentifier;
        r.createdUtc = juce::Time::getCurrentTime().toISO8601 (true); r.requestId = "request-" + juce::String (++number);
        r.expectedOutputPlantIdentifier = plant;
        measurements::RoomCorrectionChannelRequest c;
        c.outputChannel = 2; c.filterFilePath = fir.getFullPathName(); c.expectedOutputRole = role;
        c.measurementStableId = "m"; c.measurementDisplayName = "M"; c.measurementRevision = c.previewSourceRevision = 1;
        r.channels = { c };
        juce::String error;
        check (measurements::writeRoomCorrectionApplyRequest (
                   measurements::pendingRoomCorrectionRequestFile (d.store.getSharedFilterDirectory()), r, error), error.toStdString());
        d.run ([&] { const auto s = d.routing->getHardwareOutputFirStatus (2);
                     return s.phase == measurements::RoomCorrectionApplyPhase::rejected && s.stateText != last; }, "The request was not answered");
        const auto text = last = d.routing->getHardwareOutputFirStatus (2).stateText;
        check (! text.containsAnyOf ("abcdefghijklmnopqrstuvwxyz"), "English reason: " + text.toStdString());
        return text;
    };
    // RoomCorrectionContext picks its remedy by this word.
    const auto role = target->outputRoles[2];
    contains (send (d.impulse ("a.wav"), role, "older settings"), "바뀌", "Changed settings");
    contains (send (d.folder.path.getChildFile ("missing.wav"), role, ""), "출력 3", "Missing filter");
}

void malformedCorrection()
{
    Desk d; d.playback();
    measurements::RoomCorrectionApplyRequest request;
    request.requestId = "newer";
    request.channels.resize (2);
    request.channels[0].outputChannel = 0;
    request.channels[1].outputChannel = 2;
    d.routing->noteRoomCorrectionApplyPending (request);
    const auto file = measurements::pendingRoomCorrectionRequestFile (d.store.getSharedFilterDirectory());
    const auto send = [&] (const juce::String& text)
    {
        check (file.getParentDirectory().createDirectory().wasOk() && file.replaceWithText (text), "Invalid request fixture");
        d.run ([&] { return !file.exists(); }, "Request not consumed");
    };
    using Phase = measurements::RoomCorrectionApplyPhase;
    send (R"({"schema":"sparc-room-correction-apply-v3","requestId":"older"})");
    check (d.routing->getHardwareOutputFirStatus (0).phase == Phase::pending, "Older failure cancelled a newer request");
    send (R"({"schema":"sparc-room-correction-apply-v3","requestId":"newer"})");
    for (int i : { 0, 2 })
        check (d.routing->getHardwareOutputFirStatus (i).phase == Phase::rejected, "Malformed request left a channel pending");
    request.requestId = "truncated";
    d.routing->noteRoomCorrectionApplyPending (request);
    send ("{");
    check (d.routing->getHardwareOutputFirStatus (2).phase == Phase::rejected, "Truncated request left its watcher pending");

    const auto pending = [&] (int output, const char* id)
    {
        request.channels.resize (1);
        request.channels.front().outputChannel = output;
        request.requestId = id;
        d.routing->noteRoomCorrectionApplyPending (request);
    };
    pending (0, "orphan-a"); pending (1, "orphan-b"); pending (2, "waiting");
    const auto broken = file.getSiblingFile ("inflight-measurement-room-correction-broken.json");
    check (broken.replaceWithText ("{") && file.replaceWithText (R"({"requestId":"waiting"})"), "Create competing requests");
    Route::consume (*d.routing);
    check (!broken.exists() && file.existsAsFile(), "Corrupt claim not retired first");
    for (int i : { 0, 1 })
        check (d.routing->getHardwareOutputFirStatus (i).phase == Phase::rejected, "Unattributed claim left orphans pending");
    d.routing->expireRoomCorrectionApply ("orphan-b");
    check (d.routing->getHardwareOutputFirStatus (2).phase == Phase::pending, "Another request was still on disk");
    d.routing->expireRoomCorrectionApply ("waiting");
    check (d.routing->getHardwareOutputFirStatus (2).phase == Phase::rejected, "Timeout did not retire the matching request");
}

void sceneXtcLabel()
{
    spatial::SpatialGraphDesign d;
    auto& c = d.configuration;
    c.destination = spatial::RenderDestination::speakers; c.rendererMode = spatial::RendererMode::spatial;
    c.speakerXtcEnabled = true; c.spatialBypassed = false;
    check (! installedSceneUsesXtc (d), "A scene without a filter counts as XTC");
    d.physicalXtcHash = "hash";
    check (installedSceneUsesXtc (d), "The XTC inside the scene is not shown");
    c.speakerXtcEnabled = false; check (! installedSceneUsesXtc (d), "Switched off");
    c.speakerXtcEnabled = true; c.destination = spatial::RenderDestination::headphones;
    check (! installedSceneUsesXtc (d), "Headphones");
}

void sameCountDevice()
{
    Desk d; d.playback (false);
    d.dsp (2).gainDb = -7; d.install ("Correction"); d.settle();
    d.device ("Other", { 0, 1, 2, 3, 4, 5, 6, 7 }); d.settle();
    check (d.engine.isPlaybackOutputHeld(), "An unconfirmed device plays");
    check (d.outputs->connectionReviewNeeded(), "The new device needs no confirmation");
    juce::String error;
    check (d.outputs->setLayout (d.outputs->layoutPositions(), error), "Confirm: " + error.toStdString());
    d.ready ("Playback did not start after confirming the new device");
    check (! d.outputs->connectionReviewNeeded(), "A confirmed device still asks");
    checkNear (d.played (2).dsp.gainDb, -7, 1e-9, "Correction on the new device");

    d.outputs->configureHeadphoneChannels (6, 7);
    d.outputs->select (PlaybackOutputType::headphones); d.ready ("Headphones");
    PlaybackOutputPreferences page (*d.outputs);
    page.setBounds (0, 0, 900, 200);
    auto* apply = dynamic_cast<juce::TextButton*> (page.findChildWithID ("preferences.headphoneApply"));
    check (apply && ! apply->isEnabled(), "An applied connection can be applied again");
    d.device ("Eight", { 0, 1, 2, 3, 4, 5, 6, 7 }); d.settle(); page.refresh();
    check (apply->isEnabled(), "The headphone connection cannot be confirmed on the new device");
    apply->onClick();
    d.ready ("Headphones did not start after confirming the new device");

    // The speakers were confirmed on the other device. The page has to offer it
    // without changing a role and changing it back.
    SpeakerLayoutComponent layout (*d.routing, d.engine);
    layout.setBounds (0, 0, 900, 900);
    auto* confirm = dynamic_cast<juce::TextButton*> (layout.findChildWithID ("speakerLayoutApply"));
    juce::TextButton* reload = nullptr;
    for (auto* child : layout.getChildren())
        if (auto* button = dynamic_cast<juce::TextButton*> (child); button && button->getButtonText() == juce::String::fromUTF8 ("초안 취소·다시 읽기")) reload = button;
    check (reload && confirm, "Page controls");
    d.outputs->select (PlaybackOutputType::speakers); d.settle(); reload->onClick();
    check (d.engine.isPlaybackOutputHeld() && confirm->isEnabled(), "The page cannot confirm the new device");
    confirm->onClick();
    d.ready ("Playback did not start after confirming on the page");
    reload->onClick();
    check (! confirm->isEnabled(), "The page still asks for a confirmation");
    checkNear (d.played (2).dsp.gainDb, -7, 1e-9, "Correction after confirming on the page");
}

juce::Label* labelWith (juce::Component& c, const juce::String& text)
{ return find<juce::Label> (c, [&] (auto& l) { return l.getText().contains (text); }); }

// The assignment page as the user sees it after a change of the device channels.
struct LayoutPage
{
    explicit LayoutPage (Desk& d) : page (*d.routing, d.engine) { page.setBounds (0, 0, 900, 900); reload(); }
    void reload() { button ("speakerLayoutReload").onClick(); }
    juce::TextButton& button (const char* id) { auto* b = dynamic_cast<juce::TextButton*> (page.findChildWithID (id)); check (b != nullptr, id); return *b; }
    juce::TextButton& apply() { return button ("speakerLayoutApply"); }
    juce::ComboBox& row (int i)
    { auto* b = dynamic_cast<juce::ComboBox*> (page.findChildWithID ("speakerLayoutOutput" + juce::String (i + 1))); check (b != nullptr, "No row"); return *b; }
    void assign (int i, const juce::String& start)
    {
        for (int n = 0; n < row (i).getNumItems(); ++n)
            if (row (i).getItemText (n).startsWith (start)) { row (i).setSelectedItemIndex (n, juce::sendNotificationSync); return; }
        check (false, "No such choice: " + start.toStdString());
    }
    juce::String status() { return dynamic_cast<juce::Label&> (*page.findChildWithID ("speakerLayoutStatus")).getText(); }
    juce::ComboBox& count (const char* id) { return dynamic_cast<juce::ComboBox&> (*page.findChildWithID (id)); }
    // Takes every output out of use whose channel is gone, as the status text asks.
    void repair (int connected)
    {
        count ("speakerLayoutCount").setSelectedId (101, juce::sendNotificationSync);
        for (int i = connected; i < (int) page.getDraftLayout().size(); ++i) assign (i, ko ("미사용"));
        const auto draft = page.getDraftLayout(); int subs = 0, tr = 0; bool speaker = false;
        for (const auto& name : draft) { subs += name.startsWith ("SUB"); tr += name == "TR"; speaker = speaker || name == "FL" || name == "FR"; }
        if (! speaker) { subs -= draft[0].startsWith ("SUB"); tr -= draft[0] == "TR"; assign (0, "FL"); }
        count ("speakerLayoutSubCount").setSelectedId (subs + 1, juce::sendNotificationSync); count ("speakerLayoutTrCount").setSelectedId (tr + 1, juce::sendNotificationSync);
    }
    SpeakerLayoutComponent page;
};

// The controller refreshes its status from a timer, after the previous change-over.
void statusNames (Desk& d, const std::string& port, const std::string& what)
{ d.run ([&] { return d.outputs->status().contains (port); }, what + " " + port + " is not in the status", 4000); }

const std::vector<int> allPorts { 0, 1, 2, 3, 4, 5, 6, 7 };

// Finding 0: what the page shows is what one click applies.
void confirmKeepsPorts()
{
    Desk d; d.playback (false, { "None", "FL", "FR", "SUB1", "None", "None", "None", "None" });
    for (int i = 1; i < 4; ++i) d.dsp (i).gainDb = -10 - i;
    d.install ("Corrections"); d.settle();
    LayoutPage page (d);
    check (! page.apply().isEnabled(), "An applied layout asks for a confirmation");
    const auto expect = [&] (const std::vector<int>& ports)
    {
        const char* names[] { "None", "FL", "FR", "SUB1" };
        for (size_t i = 0; i < ports.size(); ++i)
            if (ports[i] >= 1 && ports[i] < 4)
            {
                const auto where = "Port " + std::to_string (ports[i] + 1);
                checkText (d.played ((int) i).speakerPosition, names[ports[i]], where);
                checkNear (d.played ((int) i).dsp.gainDb, -10 - ports[i], 1e-9, where + " correction");
            }
    };
    for (const std::vector<int>& ports : { std::vector<int> { 1, 2, 3, 4, 5, 6, 7 }, { 1, 2, 3 }, allPorts, { 0, 1, 2, 3, 6 }, { 1, 2, 3, 6, 7 } })
    {
        d.device ("Eight", ports); d.settle(); page.reload();
        check (page.row (ports[0] == 1 ? 0 : 1).getText().startsWith ("FL"), "The page shows FL on another port");
        check (labelWith (page.page, "Port 2") != nullptr, "The rows do not name the port");
        check (page.apply().isEnabled(), "The connection cannot be confirmed: " + page.status().toStdString());
        page.apply().onClick(); d.ready ("Confirmation"); expect (ports);
        page.reload(); check (! page.apply().isEnabled(), "The page asks twice");
    }
    // A strip edit that still waits for the engine belongs to FL, whichever output FL is now.
    d.device ("Eight", { 0, 1, 2, 3, 4 }); d.settle(); page.reload();
    d.routing->editOutputLive (0, false, -5); d.routing->editOutputLive (0, false, -6);
    check (d.routing->hasPendingLiveEdits(), "No edit is waiting");
    page.apply().onClick();
    check (! d.routing->hasPendingLiveEdits(), "An edit still waits under its old output number");
    d.ready ("Confirmation with a waiting edit"); d.settle();
    checkNear (d.played (1).dsp.gainDb, -6, 1e-9, "The waiting edit"); checkNear (d.played (0).dsp.gainDb, 0, 0, "The waiting edit went to another port");
}

void phonesKeepPorts()
{
    Desk d; d.playback (false);
    d.outputs->select (PlaybackOutputType::headphones);
    check (d.outputs->configureHeadphoneChannels (4, 5), "Headphones"); d.ready ("Headphones");
    d.dsp (4).gainDb = -4; d.dsp (5).gainDb = -5; d.install ("Ear corrections"); d.settle();
    PlaybackOutputPreferences page (*d.outputs); page.setBounds (0, 0, 900, 200);
    auto* apply = dynamic_cast<juce::TextButton*> (page.findChildWithID ("preferences.headphoneApply"));
    auto* left = dynamic_cast<juce::ComboBox*> (page.findChildWithID ("preferences.headphoneLeft"));
    for (const std::vector<int>& ports : { std::vector<int> { 1, 2, 3, 4, 5, 6, 7 }, { 4, 5 }, allPorts })
    {
        d.device ("Eight", ports); d.settle(); page.refresh();
        check (left->getText().contains ("Port 5"), "The page shows another port: " + left->getText().toStdString());
        check (apply->isEnabled(), "The connection cannot be confirmed");
        apply->onClick(); d.ready ("Headphones");
        for (size_t i = 0; i < ports.size(); ++i)
        {
            const auto position = ports[i] == 4 ? "HPL" : ports[i] == 5 ? "HPR" : "";
            const auto out = d.played ((int) i);
            check ((out.role == OutputRole::headphone) == (*position != 0), "Port " + std::to_string (ports[i] + 1) + " plays");
            if (*position) { checkText (out.speakerPosition, position, "Ear"); checkNear (out.dsp.gainDb, -ports[i], 1e-9, "Ear correction"); }
        }
    }
    // The left ear loses its port.
    d.device ("Eight", { 0, 1, 2, 3, 5, 6, 7 }); d.settle(); page.refresh();
    check (! apply->isEnabled(), "A missing ear can be confirmed");
    check (labelWith (page, "Port 5") != nullptr, "The missing port is not named");
    statusNames (d, "Port 5", "Missing ear:");
    d.device ("Eight", allPorts); d.ready ("The same channels need no confirmation");
}

void usedPortGone()
{
    Desk d; d.playback (false, { "None", "FL", "FR", "SUB1", "Custom", "None", "None", "None" });
    for (int i = 1; i < 5; ++i) d.dsp (i).gainDb = -10 - i;
    d.install ("Corrections"); d.settle();
    LayoutPage page (d);
    struct Gone { int port; const char* role; };
    for (const auto gone : { Gone { 1, "FL" }, Gone { 3, "SUB1" }, Gone { 4, "사용자" } })
    {
        auto ports = allPorts; ports.erase (ports.begin() + gone.port);
        d.device ("Eight", ports); d.settle(); page.reload();
        const auto port = "Port " + std::to_string (gone.port + 1);
        check (! page.apply().isEnabled(), port + " is gone but the layout can be confirmed");
        contains (page.status(), gone.role, "The page names no role"); contains (page.status(), port.c_str(), "The page names no port");
        juce::String error;
        check (! d.outputs->setLayout (d.outputs->layoutPositions(), error) && error.contains (port), "Refusal: " + error.toStdString());
        check (d.engine.isPlaybackOutputHeld(), "Plays without " + port);
        statusNames (d, port, "Missing output:");
        d.device ("Eight", allPorts); d.ready ("The same channels need no confirmation");
        for (int i = 1; i < 5; ++i) checkNear (d.played (i).dsp.gainDb, -10 - i, 1e-9, "Correction after " + port + " came back");
    }
    // Moving FL to a connected port is a real change and drops the old correction.
    d.device ("Eight", { 0, 2, 3, 4, 5, 6, 7 }); d.settle(); page.reload();
    page.assign (7, ko ("미사용")); page.assign (0, "FL");
    check (page.apply().isEnabled(), "The repaired layout: " + page.status().toStdString());
    page.apply().onClick(); d.ready ("Repaired layout");
    checkText (d.played (0).speakerPosition, "FL", "New port of FL"); checkNear (d.played (0).dsp.gainDb, 0, 0, "Correction of port 1");
    checkNear (d.played (1).dsp.gainDb, -12, 1e-9, "Correction of port 3");
    d.device ("Eight", allPorts); d.settle(); page.reload(); page.apply().onClick(); d.ready ("All channels");
    checkText (d.played (0).speakerPosition, "FL", "FL after port 2 came back"); check (d.played (1).role == OutputRole::none, "Port 2 plays again");
}

// Finding 1: both ends of a custom route are outputs.
void customRouteMoves()
{
    Desk d; d.playback (false, { "None", "FL", "FR", "SUB1", "Custom", "Custom", "None", "None" });
    auto& c = d.session->configuration();
    c.customRoutesInitialised = true; c.customOutputRoutes = { { 1, 4, 0.5f }, { 3, 5, 0.25f } };
    d.outputs->capture();
    for (const std::vector<int>& ports : { std::vector<int> { 1, 2, 3, 4, 5, 6, 7 }, { 1, 2, 3, 4, 5 }, allPorts })
    {
        d.device ("Eight", ports); d.settle();
        d.layout (d.outputs->layoutPositions());
        for (const std::vector<spatial::SpatialOutputRoute>* routes : { &d.outputs->state().banks[0].customRoutes, &std::as_const (d.session->configuration()).customOutputRoutes })
        {
            check (routes->size() == 2, "A route is lost");
            checkText (d.played ((*routes)[0].input).speakerPosition, "FL", "Source of the first custom output");
            checkText (d.played ((*routes)[1].input).speakerPosition, "SUB1", "Source of the second custom output");
            checkNear (ports[(size_t) (*routes)[0].output], 4, 0, "Port of the first custom output");
            checkNear (ports[(size_t) (*routes)[1].output], 5, 0, "Port of the second custom output");
        }
    }
}

// Finding 2: the headphones are confirmed on the new channel list before the speakers.
void headphonesFirst()
{
    const std::vector<juce::String> names { "FL", "FR", "FC", "SUB1", "SL", "SR" };
    for (const bool reopened : { false, true })
    {
        Desk d; d.playback (false);
        d.device ("Eight", { 2, 3, 4, 5, 6, 7 }); d.settle();
        d.layout ({ "FL", "FR", "FC", "SUB1", "SL", "SR", "None", "None" });
        for (int i = 0; i < 6; ++i) d.dsp (i).gainDb = -10 - i;
        d.install ("Corrections"); d.settle();
        d.device ("Eight", allPorts); d.settle();
        d.outputs->select (PlaybackOutputType::headphones); d.settle();
        check (d.outputs->configureHeadphoneChannels (0, 1), "Headphones: " + d.outputs->status().toStdString());
        d.ready ("Headphones");
        if (reopened)
        {
            persistence::SystemPresetSnapshot project; project.playbackOutputs.emplace();
            check (persistence::deserialisePlaybackOutputs (persistence::serialisePlaybackOutputs (d.outputs->capture()), *project.playbackOutputs), "Reopen");
            d.outputs->restore (project); d.ready ("Reopened project");
        }
        d.outputs->select (PlaybackOutputType::speakers); d.settle();
        d.layout ({ "None", "None", "FL", "FR", "FC", "SUB1", "SL", "SR" });
        for (int i = 2; i < 8; ++i) checkNear (d.played (i).dsp.gainDb, -8 - i, 1e-9, "Correction of port " + std::to_string (i + 1));
    }
}

// Two ports are switched off and only the higher one returns.
void portsReturnInAnyOrder()
{
    Desk d; d.playback (false, { "FL", "FR", "None", "SUB1", "SL", "None", "SR", "BL" });
    for (int i = 0; i < 8; ++i) d.dsp (i).gainDb = -10 - i;
    d.install ("Corrections"); d.settle();
    d.outputs->select (PlaybackOutputType::headphones);
    check (d.outputs->configureHeadphoneChannels (0, 1), "Headphones"); d.ready ("Headphones");
    // Headphones do not use the speaker ports, so their loss is no obstacle here.
    for (const std::vector<int>& ports : { std::vector<int> { 0, 1, 2, 4, 5, 7 }, { 0, 1, 2, 4, 5, 6, 7 }, allPorts })
    {
        d.device ("Eight", ports); d.settle();
        const auto find = [&] (int port) { return (int) std::distance (ports.begin(), std::find (ports.begin(), ports.end(), port)); };
        check (d.outputs->configureHeadphoneChannels (find (0), find (1)), "Confirm: " + d.outputs->status().toStdString()); d.ready ("Confirm");
    }
    d.outputs->select (PlaybackOutputType::speakers); d.settle();
    d.layout ({ "FL", "FR", "None", "SUB1", "SL", "None", "SR", "BL" });
    for (const int i : { 0, 1, 3, 4, 6, 7 }) checkNear (d.played (i).dsp.gainDb, -10 - i, 1e-9, "Correction of port " + std::to_string (i + 1));
}

// A link edit made while one port is switched off is an edit like any other.
void linkWithMissingPort()
{
    Desk d; d.playback (false, { "FL", "FR", "None", "SUB1", "SL", "SR", "BL", "BR" });
    Route::create (*d.routing, 6); Route::join (*d.routing, 7); d.dsp (2).gainDb = -3;
    d.install ("Links"); d.settle();
    d.outputs->select (PlaybackOutputType::headphones); d.outputs->configureHeadphoneChannels (0, 1); d.ready ("Headphones");
    d.outputs->select (PlaybackOutputType::speakers); d.ready ("Speakers");
    d.device ("Eight", { 0, 1, 3, 4, 5, 6, 7 }); d.settle();
    d.layout ({ "FL", "FR", "SUB1", "SL", "SR", "BL", "BR", "None" });
    Route::create (*d.routing, 0); d.install ("Host");
    auto& groups = Route::state (*d.routing).linkGroups;
    addChannelToLinkGroup (groups, findLinkGroupIndex (groups, ChannelLayer::hardwareOutput, 0), 1);
    d.install ("New link"); d.settle();
    const auto saved = d.outputs->capture().banks[0].routing.linkGroups;
    check (saved.size() == 2, "Saved link groups: " + std::to_string (saved.size()));
    checkNear (saved[(size_t) findLinkGroupIndex (saved, ChannelLayer::hardwareOutput, 6)].hostChannel, 5, 0, "Host of the old group");
    check (findLinkGroupIndex (saved, ChannelLayer::hardwareOutput, 1) >= 0, "The new link is lost");
}

// Findings 4 and 5: the strips describe the stored bank while playback is held.
void heldStrips()
{
    Desk d; d.playback (false);
    const auto here = d.impulse ("here.wav"), gone = d.impulse ("gone.wav"), ear = d.impulse ("ear.wav");
    const auto assign = [&] (int i, const juce::File& f)
    { auto& c = Route::state (*d.routing).outputChannels[(size_t) i].convolution; c.mode = InputConvolutionMode::customFile; c.filePath = f.getFullPathName(); };
    assign (4, here); assign (7, gone);
    Route::create (*d.routing, 0); Route::join (*d.routing, 1);
    d.install ("Links"); d.settle();
    const auto text = [&] (int i) { return d.routing->getHardwareOutputConvolutionStatus (i); };
    checkText (text (4), ko ("직접 지정한 FIR"), "Playing");
    d.outputs->configureHeadphoneChannels (2, 3);
    d.outputs->select (PlaybackOutputType::headphones); d.ready ("Headphones");
    assign (2, ear); d.install ("Ear FIR"); d.settle();
    gone.deleteFile();
    d.outputs->select (PlaybackOutputType::speakers); d.settle(); d.steps (40);
    check (d.engine.isPlaybackOutputHeld() && d.outputs->showsStoredRouting(), "The speakers are not held");
    checkText (text (4), ko ("FIR 적용 대기"), "Existing filter");
    checkText (text (7), ko ("FIR 파일 없음"), "Missing filter");
    check (! text (2).contains (ko ("직접 지정한 FIR")), "The filter of the headphones is shown on a speaker");
    ChannelPanelComponent strip (*d.routing, 0); strip.setBounds (0, 0, 120, 302); strip.refreshFromState();
    auto* unlink = find<juce::TextButton> (strip, [] (auto& b) { return b.getButtonText() == ko ("연결 해제"); });
    check (unlink != nullptr, "No release button"); unlink->onClick();
    check (d.outputs->state().banks[0].routing.linkGroups.empty(), "The link group was not released");
    d.routing->clearHardwareOutputConvolution (7); d.ready ("Speakers");
    checkText (text (4), ko ("직접 지정한 FIR"), "Playing again");
}

// The connection page of the headphones as the user sees it.
struct PairPage
{
    explicit PairPage (Desk& desk) : d (desk), page (*desk.outputs) { page.setBounds (0, 0, 900, 200); }
    juce::ComboBox& box (bool right)
    { auto* b = dynamic_cast<juce::ComboBox*> (page.findChildWithID (right ? "preferences.headphoneRight" : "preferences.headphoneLeft")); check (b != nullptr, "No ear box"); return *b; }
    juce::TextButton& apply()
    { auto* b = dynamic_cast<juce::TextButton*> (page.findChildWithID ("preferences.headphoneApply")); check (b != nullptr, "No apply button"); return *b; }
    juce::String text() { return dynamic_cast<juce::Label&> (*page.findChildWithID ("preferences.headphoneStatus")).getText(); }
    void pick (bool right, int port)
    {
        const auto name = "Port " + juce::String (port + 1);
        for (int i = 0; i < box (right).getNumItems(); ++i)
            if (box (right).getItemText (i).endsWith (name)) { box (right).setSelectedItemIndex (i, juce::sendNotificationSync); page.refresh(); return; }
        check (false, "No choice " + name.toStdString());
    }
    void ports (std::vector<int> p) { d.device ("Eight", std::move (p)); d.settle(); page.refresh(); }
    void press (const std::string& what)
    {
        check (apply().isEnabled(), what + ": the connection cannot be applied: " + text().toStdString());
        apply().onClick(); d.ready (what);
    }
    void expect (int left, int right, const std::string& what)
    {
        for (const bool side : { false, true })
        {
            int row = -1; const auto active = FakeOutput::current->activeOut; const int port = side ? right : left;
            for (int c = 0; c <= port; ++c) row += active[c];
            checkText (d.played (row).speakerPosition, side ? "HPR" : "HPL", what + ", port " + std::to_string (port + 1));
        }
    }
    Desk& d; PlaybackOutputPreferences page;
};

// Round 2, finding 0: a draft whose saved ear is gone cannot be returned to.
void ambiguousPortDraft()
{
    Desk d; d.playback (false);
    d.outputs->select (PlaybackOutputType::headphones);
    d.device ("Ambiguous", { 0, 1, 2, 4 }); d.settle();
    check (d.outputs->configureHeadphoneChannels (0, 1), "Headphones"); d.ready ("Headphones");
    PairPage pair (d);
    const auto labels = d.outputs->outputLabels();
    pair.box (false).setSelectedId (3, juce::sendNotificationSync);
    check (pair.apply().isEnabled(), "Draft was not editable");
    d.device ("Ambiguous", { 0, 1, 3, 5 }); d.settle(); pair.page.refresh();
    check (labels == d.outputs->outputLabels(), "Expected identical display names");
    check (!pair.apply().isEnabled(), "Draft can move to a different identically named port");
    contains (pair.text(), "장치 채널", "Missing port conflict");
}

void contradictoryPorts()
{
    Desk d; d.playback (false);
    persistence::SystemPresetSnapshot snapshot;
    snapshot.playbackOutputs = d.outputs->capture();
    auto& state = *snapshot.playbackOutputs;
    check (state.ports.size() == 8 && state.active().topology == d.engine.getOutputTopologyIdentifier(), "Expected confirmed device");
    std::swap (state.ports[0], state.ports[1]);
    d.outputs->restore (snapshot); d.settle();
    check (d.engine.isPlaybackOutputHeld() && d.outputs->connectionReviewNeeded(), "Contradictory saved ports were confirmed");
    check (d.outputs->state().active().topology.isEmpty(), "Restore retained an invalid confirmation");
}

void phonesDraftDropped()
{
    Desk d; d.playback (false);
    d.outputs->select (PlaybackOutputType::headphones);
    check (d.outputs->configureHeadphoneChannels (4, 5), "Headphones"); d.ready ("Headphones");
    PairPage pair (d);
    struct Draft { std::vector<int> gone; bool right; int port; std::vector<int> then; int left, other; };
    for (const auto& c : { Draft { { 0, 4, 7 }, false, 1, { 0, 1, 2, 3, 5, 6 }, 1, 5 }, { { 3, 5 }, true, 7, { 0, 1, 2, 3, 4, 7 }, 4, 0 }, { { 0, 4, 5 }, false, 2, { 0, 2, 3 }, 0, 3 } })
    {
        auto ports = allPorts; std::erase_if (ports, [&] (int p) { return std::find (c.gone.begin(), c.gone.end(), p) != c.gone.end(); });
        pair.ports (ports); pair.pick (c.right, c.port);
        pair.ports (c.then);
        contains (pair.text(), "초안", "The dropped draft is not mentioned");
        check (! pair.apply().isEnabled(), "A dropped draft can be applied");
        for (const bool side : { false, true })
        {
            const int row = d.outputs->headphoneOutput (side), port = side ? 5 : 4;
            const bool here = std::find (c.then.begin(), c.then.end(), port) != c.then.end();
            check (here ? pair.box (side).getText().endsWith ("Port " + juce::String (port + 1)) : pair.box (side).getSelectedId() == 0,
                   "The box shows the dropped draft: " + pair.box (side).getText().toStdString() + " / " + std::to_string (row));
        }
        pair.pick (false, c.left); pair.pick (true, c.other);
        pair.press ("After the dropped draft"); pair.expect (c.left, c.other, "Chosen ears");
        pair.ports (allPorts); pair.pick (false, 4); pair.pick (true, 5); pair.press ("Back to 5/6"); pair.expect (4, 5, "Ears");
    }
    // Both ears still exist: the draft stays until it is returned, and the page says to what.
    pair.pick (false, 1);
    pair.ports ({ 1, 2, 3, 4, 5, 6, 7 });
    check (! pair.apply().isEnabled(), "A draft of another channel list can be applied");
    contains (pair.text(), "Port 5", "The applied ports are not named"); contains (pair.text(), "Port 6", "The applied ports are not named");
    pair.pick (false, 4); pair.pick (true, 5);
    check (pair.apply().isEnabled(), "The returned draft cannot be confirmed: " + pair.text().toStdString());
    pair.pick (false, 5 + 1);
    check (pair.box (false).getText().endsWith ("Port 7"), "The first choice after returning the draft is lost: " + pair.box (false).getText().toStdString());
    pair.pick (false, 5); pair.pick (true, 6); pair.press ("New ears"); pair.expect (5, 6, "New ears");
}

// Round 2, finding 1: in an old project each output was confirmed on its own list.
persistence::SystemPresetSnapshot oldProject (Desk& d, const std::vector<int>& speakerPorts, const std::vector<int>& phonePorts, PlaybackOutputType selected, int phoneSubs)
{
    const auto list = [] (const std::vector<int>& ports) { juce::String id = "RoutingFake|Eight|outputs:"; for (const int p : ports) id << p << ","; return id + ";"; };
    persistence::SystemPresetSnapshot s; s.playbackOutputs = d.outputs->capture();
    auto& o = *s.playbackOutputs; o.ports.clear(); o.selected = selected;
    const std::vector<juce::String> names { "FL", "FR", "SUB1" };
    for (size_t i = 0; i < 8; ++i)
    {
        auto& l = o.layout.outputChannels[i]; l = {}; l.role = i < 2 ? OutputRole::speaker : i == 2 ? OutputRole::lfe : OutputRole::none;
        l.speakerPosition = i < 3 ? names[i] : juce::String(); l.source = i == 2 ? outputSourceForInputChannel (3) : OutputSourceSelect::off;
        for (auto& b : o.banks) b.routing.outputChannels[i] = l;
        if (i < 3) o.banks[0].routing.outputChannels[i].dsp.gainDb = -10 - (double) i;
    }
    for (size_t b = 0; b < 2; ++b)
    {
        auto& bank = o.banks[b]; bank.configured = bank.correctionReviewed = true; bank.legacyBindings = false; bank.routing.linkGroups.clear(); bank.customRoutes.clear();
        bank.topology = list (b ? phonePorts : speakerPorts); bank.includedTrCount = 0; bank.includeTr = false;
        bank.includedSubCount = b ? phoneSubs : 1; bank.includeSubs = bank.includedSubCount > 0;
    }
    auto& ears = o.banks[1]; ears.headphoneLeft = 4; ears.headphoneRight = 5;
    ears.routing.outputChannels[4].dsp.gainDb = -4; ears.routing.outputChannels[5].dsp.gainDb = -5;
    ears.routing.outputChannels[4].source = OutputSourceSelect::programBusLeft; ears.routing.outputChannels[5].source = OutputSourceSelect::programBusRight;
    // Through the file format of the old version.
    const auto json = persistence::serialisePlaybackOutputs (o); check (! json.hasProperty ("outputPorts"), "Not an old project");
    check (persistence::deserialisePlaybackOutputs (json, o), "Old project");
    return s;
}
void oldTwoLists()
{
    const std::vector<int> without1 { 1, 2, 3, 4, 5, 6, 7 }, without4 { 0, 1, 2, 4, 5, 6, 7 };
    struct Opened { std::vector<int> speakers, phones, first; PlaybackOutputType selected; };
    Desk d; d.playback (false); bool speakersFirst = false;
    for (const auto& c : { Opened { without1, allPorts, { 0, 1 }, PlaybackOutputType::speakers }, { without1, allPorts, allPorts, PlaybackOutputType::speakers },
                           { without1, allPorts, allPorts, PlaybackOutputType::headphones }, { allPorts, without4, allPorts, PlaybackOutputType::speakers },
                           { without4, without1, { 0, 1 }, PlaybackOutputType::headphones } })
    {
        d.device ("Eight", allPorts); d.settle();
        const auto project = oldProject (d, c.speakers, c.phones, c.selected, 0);
        d.device (c.first.size() == 2 ? "Two" : "Eight", c.first); d.settle();
        d.outputs->restore (project); d.settle();
        if (c.first.size() == 2) { d.device ("Eight", allPorts); d.settle(); }
        const auto names = [&] (int row) { return d.outputs->portName (d.outputs->outputOrder(), row); };
        const auto port = [] (int p) { return "Port " + juce::String (p + 1); };
        speakersFirst = ! speakersFirst;
        {
            for (const bool speakers : { speakersFirst, ! speakersFirst })
            {
                d.outputs->select (speakers ? PlaybackOutputType::speakers : PlaybackOutputType::headphones); d.settle();
                if (speakers)
                {
                    const auto positions = d.outputs->layoutPositions();
                    for (int i = 0; i < 3; ++i)
                    {
                        const auto row = (int) std::distance (positions.begin(), std::find (positions.begin(), positions.end(), i == 0 ? "FL" : i == 1 ? "FR" : "SUB1"));
                        checkText (names (row), port (c.speakers[(size_t) i]), "Speaker " + std::to_string (i + 1) + " moved");
                    }
                    if (d.outputs->connectionReviewNeeded()) d.layout (positions); else d.ready ("Speakers");
                    for (int i = 0; i < 3; ++i) checkNear (d.played (c.speakers[(size_t) i]).dsp.gainDb, -10 - i, 0, "Correction of speaker " + std::to_string (i + 1));
                }
                else
                {
                    checkText (names (d.outputs->headphoneOutput (false)), port (c.phones[4]), "The left ear moved");
                    checkText (names (d.outputs->headphoneOutput (true)), port (c.phones[5]), "The right ear moved");
                    if (d.outputs->connectionReviewNeeded())
                        check (d.outputs->configureHeadphoneChannels (d.outputs->headphoneOutput (false), d.outputs->headphoneOutput (true)), d.outputs->status().toStdString());
                    d.ready ("Headphones");
                    checkText (d.played (c.phones[4]).speakerPosition, "HPL", "Left ear"); checkText (d.played (c.phones[5]).speakerPosition, "HPR", "Right ear");
                    checkNear (d.played (c.phones[4]).dsp.gainDb, -4, 0, "Left ear correction");
                }
            }
        }
    }
}
// The headphones share the SUB of the speakers, but the two lists put it on different ports.
void oldTwoListsShareSub()
{
    Desk d; d.playback (false);
    const auto project = oldProject (d, { 1, 2, 3, 4, 5, 6, 7 }, allPorts, PlaybackOutputType::headphones, 1);
    d.outputs->restore (project); d.ready ("The headphones match the connected list");
    checkText (d.played (2).speakerPosition, "SUB1", "SUB of the headphones"); checkText (d.played (4).speakerPosition, "HPL", "Left ear");
    d.outputs->select (PlaybackOutputType::speakers); d.settle();
    check (d.engine.isPlaybackOutputHeld() && d.outputs->connectionReviewNeeded(), "Speakers of an unknown order play without a confirmation");
    d.device ("Eight", { 1, 2, 3, 4, 5, 6, 7 }); d.settle();
    check (d.engine.isPlaybackOutputHeld() && d.outputs->connectionReviewNeeded(), "A stale confirmation matches again");
}

// Round 2, finding 2: neither page may refuse because of what the other one repairs.
void earAndSubGone()
{
    struct Gone { const char* device; std::vector<int> ports; int left, right; };
    Desk d; d.playback (false);
    for (const auto& c : { Gone { "Eight", { 0, 1, 2, 5, 6, 7 }, 0, 5 }, { "Two", { 0, 1 }, 1, 0 } })
        for (const int way : { 0, c.left ? 2 : 1 })
        {
            d.device ("Eight", allPorts); d.settle(); d.outputs->select (PlaybackOutputType::speakers); d.settle();
            std::vector<juce::String> positions { "FL", "FR", "None", "SUB1", "None", "TR", "None", "None" };
            positions.resize (d.outputs->layoutPositions().size(), "None"); d.layout (positions);
            d.outputs->select (PlaybackOutputType::headphones);
            check (d.outputs->configureHeadphoneChannels (4, 6), "Headphones"); d.ready ("Headphones");
            juce::String error; check (d.outputs->setLayout (d.outputs->layoutPositions(), error, 1, 0), error.toStdString()); d.ready ("SUB");
            d.device (c.device, c.ports); d.settle();
            PairPage pair (d); LayoutPage page (d);
            if (way == 1)
            {
                // The layout page: SUB1 is taken out, whatever happened to the ear.
                positions = d.outputs->layoutPositions();
                page.assign ((int) std::distance (positions.begin(), std::find (positions.begin(), positions.end(), "SUB1")), ko ("미사용"));
                dynamic_cast<juce::ComboBox&> (*page.page.findChildWithID ("speakerLayoutSubCount")).setSelectedId (1, juce::sendNotificationSync);
                check (page.apply().isEnabled(), "The layout page refuses because of an ear: " + page.status().toStdString());
                contains (page.status(), "헤드폰", "The layout page does not say that an ear is missing");
                page.apply().onClick(); d.settle();
                check (d.outputs->layoutPositions() != positions, "The layout was not applied");
            }
            else if (way == 2)
            {
                d.outputs->select (PlaybackOutputType::speakers); d.settle();
                std::vector<juce::String> two (d.outputs->layoutPositions().size(), "None"); two[0] = "FL"; two[1] = "FR";
                check (d.outputs->setLayout (two, error, 0, 0), error.toStdString()); d.ready ("Speakers");
                checkNear (d.outputs->state().banks[1].includedSubCount, 0, 0, "The headphones still count a SUB that has no output");
                d.outputs->select (PlaybackOutputType::headphones); d.settle();
            }
            pair.page.refresh();
            pair.pick (false, c.left); pair.pick (true, c.right);
            if (way == 0)
            {
                contains (pair.text(), "SUB1", "The page does not say what it switches off"); contains (pair.text(), "4)", "The page names no port");
            }
            pair.press ("Way " + std::to_string (way)); pair.expect (c.left, c.right, "Ears");
            for (const auto& o : d.engine.getRoutingState().outputChannels) check (o.role != OutputRole::lfe, "A SUB plays");
            if (way == 0)
            {
                contains (d.outputs->status(), "헤드폰", "Status");
                checkNear (d.outputs->state().banks[0].includedSubCount, 1, 0, "SUB of the speakers");
            }
        }
    // Projects of the earlier versions can hold a SUB count without any SUB.
    d.device ("Eight", allPorts); d.settle(); check (d.outputs->configureHeadphoneChannels (4, 5), "Headphones"); d.ready ("Headphones");
    auto& bank = Bank::data (*d.outputs).banks[1]; bank.includeSubs = true; bank.includedSubCount = 1; Bank::changed (*d.outputs); d.settle();
    check (d.engine.isPlaybackOutputHeld(), "Plays with a missing SUB");
    PairPage pair (d); pair.page.refresh(); contains (pair.text(), "SUB", "The page names no reason"); pair.press ("SUB without an output"); pair.expect (4, 5, "Ears");
}

// Round 2, finding 3: a correction file belongs to roles, not to row numbers.
struct Transfer
{
    explicit Transfer (Desk& desk) : d (desk) {}
    juce::File save (const char* name)
    {
        const auto file = d.folder.path.getChildFile (name);
        d.outputs->exportCorrection (file); d.run ([&] { return d.outputs->status() == ko ("출력 보정을 내보냈습니다."); }, "Export");
        return file;
    }
    // The routing as version a37cfa9 wrote it: the stored bank, without any port or ear.
    juce::File saveOld (const char* name, const RoutingState& bank)
    {
        const auto file = d.folder.path.getChildFile (name);
        persistence::SystemPresetSnapshot s; s.name = d.outputs->state().selected == PlaybackOutputType::headphones ? "Headphones output correction" : "Speakers output correction";
        s.routing = bank; s.metadata.getDynamicObject()->setProperty ("kind", "playback-output-correction");
        juce::String error; check (persistence::SystemPresetSerializer::save (file, s, error), "Old file: " + error.toStdString());
        return file;
    }
    juce::String load (const juce::File& file)
    {
        const auto before = d.outputs->status(); d.outputs->importCorrection (file);
        d.run ([&] { return d.outputs->status() != before; }, "Import"); const auto answer = d.outputs->status();
        d.ready ("Playback after the import"); return answer;
    }
    Desk& d;
};
void importByRole()
{
    for (const bool old : { false, true })
    {
        Desk d; d.playback (false, { "None", "FL", "FR", "SUB1", "TR", "TR", "None", "None" }); Transfer files (d);
        for (int i = 1; i < 6; ++i) d.dsp (i).gainDb = -10 - i;
        d.install ("Corrections"); d.settle();
        const auto speakers = old ? files.saveOld ("speakers.sparccorrection", d.outputs->capture().banks[0].routing) : files.save ("speakers.sparccorrection");
        d.device ("Eight", { 1, 2, 3, 4, 5, 6, 7 }); d.settle(); d.layout (d.outputs->layoutPositions());
        for (int i = 0; i < 5; ++i) d.dsp (i).gainDb = 0;
        d.install ("Flat"); d.settle();
        files.load (speakers);
        for (int i = 0; i < 5; ++i) checkNear (d.played (i).dsp.gainDb, -11 - i, 0, "Correction of " + d.played (i).speakerPosition.toStdString() + " on port " + std::to_string (i + 2));
        checkNear (d.played (5).dsp.gainDb, 0, 0, "Unused output");

        if (! old)
        {
        // A corrected SUB without a counterpart: nothing is changed.
        d.layout ({ "FR", "FL", "None", "TR", "TR", "None", "None", "None" });
        for (int i = 0; i < 2; ++i) d.dsp (i).gainDb = -1 - i;
        d.install ("Other corrections"); d.settle();
        const auto answer = files.load (speakers);
        contains (answer, "불러오기 거부", "A file with an unknown output"); contains (answer, "SUB1", "The refusal names no output"); check (! answer.contains ("FL"), "Names a known output");
        checkNear (d.played (0).dsp.gainDb, -1, 0, "The refused file changed FR"); checkNear (d.played (1).dsp.gainDb, -2, 0, "The refused file changed FL");
        // Roles that changed their places take their corrections with them.
        d.layout ({ "SUB1", "FR", "FL", "TR", "TR", "None", "None", "None" }); files.load (speakers);
        checkNear (d.played (0).dsp.gainDb, -13, 0, "SUB1"); checkNear (d.played (1).dsp.gainDb, -12, 0, "FR"); checkNear (d.played (2).dsp.gainDb, -11, 0, "FL");
        }

        // The ears are no part of the layout.
        d.device ("Eight", allPorts); d.settle();
        d.outputs->select (PlaybackOutputType::headphones); check (d.outputs->configureHeadphoneChannels (6, 7), "Headphones"); d.ready ("Headphones");
        d.dsp (6).gainDb = -6; d.dsp (7).gainDb = -7; d.install ("Ears"); d.settle();
        const auto phones = old ? files.saveOld ("phones.sparccorrection", d.outputs->capture().banks[1].routing) : files.save ("phones.sparccorrection");
        contains (files.load (speakers), "현재 출력과 일치하는", "A speaker file for headphones");
        d.device ("Eight", { 0, 2, 3, 4, 5, 6, 7 }); d.settle(); check (d.outputs->configureHeadphoneChannels (6, 5), "Swapped ears"); d.ready ("Swapped ears");
        d.dsp (5).gainDb = d.dsp (6).gainDb = 0; d.install ("Flat ears"); d.settle();
        files.load (phones);
        checkText (d.played (6).speakerPosition, "HPL", "Left ear"); checkNear (d.played (6).dsp.gainDb, -6, 0, "Left ear correction"); checkNear (d.played (5).dsp.gainDb, -7, 0, "Right ear correction");
    }
}

// Round 3: whose correction an older file holds, and corrections that nobody here plays.
void importLeftovers()
{
    Desk d; d.playback (false, { "FL", "FR", "None", "SUB1", "None", "None", "None", "None" }); Transfer files (d); juce::String error;
    const auto ears = [&] (int left, int right, double l, double r, const std::string& what)
    { checkNear (d.played (left).dsp.gainDb, l, 0, what + ", left ear"); checkNear (d.played (right).dsp.gainDb, r, 0, what + ", right ear"); };
    const auto gains = [&] (int left, double l, double r) { d.dsp (left).gainDb = l; d.dsp (left + 1).gainDb = r; d.install ("Ears"); d.settle(); };
    d.outputs->select (PlaybackOutputType::headphones); check (d.outputs->configureHeadphoneChannels (0, 1), "First pair"); d.ready ("First pair"); gains (0, -9, -8);
    check (d.outputs->configureHeadphoneChannels (4, 5), "Second pair"); d.ready ("Second pair");
    const auto flat = files.saveOld ("flat.sparccorrection", d.outputs->capture().banks[1].routing);
    auto answer = files.load (flat); ears (4, 5, 0, 0, "Flat pair after an earlier one"); contains (answer, "헤드폰 왼쪽", "The correction of the other pair is not named");
    // On other output numbers nothing tells which pair was the last one.
    d.device ("Eight", { 1, 2, 3, 4, 5, 6, 7 }); d.settle(); check (d.outputs->configureHeadphoneChannels (3, 4), "Shifted pair"); d.ready ("Shifted pair");
    answer = files.load (flat); ears (3, 4, 0, 0, "Pair on other numbers"); contains (answer, "불러오기 거부", "A pair was guessed"); contains (answer, "출력 번호", "The refusal names no way out");
    d.device ("Eight", allPorts); d.settle(); check (d.outputs->configureHeadphoneChannels (4, 5), "Second pair again"); d.ready ("Second pair again");
    ears (4, 5, 0, 0, "After the refusal");

    // A SUB in the file that has no output here.
    check (d.outputs->setLayout (d.outputs->layoutPositions(), error, 1, 0), error.toStdString()); d.ready ("Headphones with SUB1");
    d.dsp (3).gainDb = -3; gains (4, -4, -5); const auto used = files.save ("used.sparccorrection");
    check (d.outputs->setLayout (d.outputs->layoutPositions(), error, 0, 0), error.toStdString()); d.ready ("Headphones without SUB1");
    const auto unused = files.save ("unused.sparccorrection"), old = files.saveOld ("old.sparccorrection", d.outputs->capture().banks[1].routing);
    const auto layout = [&] (const std::vector<juce::String>& positions)
    { d.outputs->select (PlaybackOutputType::speakers); d.settle(); d.layout (positions); d.outputs->select (PlaybackOutputType::headphones); d.ready ("Headphones"); gains (4, 0, 0); };
    layout ({ "FL", "FR", "None", "None", "None", "None", "None", "None" });
    for (const auto& file : { unused, old })
    {
        answer = files.load (file); check (! answer.contains (ko ("거부")), "Refused: " + answer.toStdString()); contains (answer, "SUB1", "The SUB that is left out is not named");
        ears (4, 5, -4, -5, "File with an unused SUB"); for (int i = 0; i < 4; ++i) check (d.saved (i, 1).dsp.gainDb != -3, "The correction of SUB1 went to output " + std::to_string (i + 1));
        gains (4, 0, 0);
    }
    answer = files.load (used); contains (answer, "불러오기 거부", "A SUB that the headphones played"); contains (answer, "SUB1", "The refusal names no output"); ears (4, 5, 0, 0, "Refused file");
    // With an output for it the unused SUB keeps its correction.
    layout ({ "FL", "FR", "SUB1", "None", "None", "None", "None", "None" });
    answer = files.load (unused); check (! answer.contains ("SUB1"), "Names a loaded output: " + answer.toStdString()); ears (4, 5, -4, -5, "File with SUB1 on another port"); checkNear (d.saved (2, 1).dsp.gainDb, -3, 0, "SUB1 on another port");
}
// Round 3: SUB1 comes back while the headphones play SUB2 alone.
void subReturns()
{
    Desk d; d.playback (false, { "FL", "FR", "None", "SUB1", "None", "None", "SUB2", "None" }); juce::String error;
    d.outputs->select (PlaybackOutputType::headphones); check (d.outputs->configureHeadphoneChannels (4, 5), "Headphones"); d.ready ("Headphones");
    const auto subs = [&] (int count) { check (d.outputs->setLayout (d.outputs->layoutPositions(), error, count, 0), error.toStdString()); d.ready ("SUB count"); };
    subs (2); PairPage pair (d); pair.ports ({ 0, 1, 2, 4, 5, 6, 7 }); subs (1); checkText (d.played (5).speakerPosition, "SUB2", "SUB2 alone");
    pair.ports (allPorts); const auto text = pair.text();
    contains (text, "SUB2 (Port 7)", "The page does not say what it switches off"); contains (text, "SUB1 (Port 4)", "The page does not say why"); contains (text, "출력 배정", "The page names no way to keep a SUB");
    check (! text.contains (ko ("함께 쓸 수 없습니다")), "A false reason: " + text.toStdString());
    // The named way keeps both.
    subs (2); pair.page.refresh(); check (! pair.text().contains ("SUB"), "Still switches off a SUB: " + pair.text().toStdString());
    checkText (d.played (3).speakerPosition, "SUB1", "Returned SUB"); checkText (d.played (6).speakerPosition, "SUB2", "Second SUB");
    // Really in the way: an output that is gone.
    pair.ports ({ 0, 1, 2, 3, 4, 5 }); contains (pair.text(), "함께 쓸 수 없습니다", "The reason for a missing SUB"); check (! pair.text().contains ("SUB1"), "Names a SUB that goes on: " + pair.text().toStdString());
}
// Round 3: why the ears cannot play, and outputs that no device has.
void layoutPageTexts()
{
    Desk d; d.playback (false); d.outputs->select (PlaybackOutputType::headphones); d.settle();
    const auto missing = ko ("현재 장치에 없습니다"); LayoutPage page (d);
    contains (page.status(), "지정되지 않았습니다", "Headphones that were never connected"); check (! page.status().contains (missing), "Says that something is missing: " + page.status().toStdString());
    check (d.outputs->configureHeadphoneChannels (4, 5), "Headphones"); d.ready ("Headphones"); page.reload(); check (! page.status().contains (ko ("헤드폰")), "A note without a reason: " + page.status().toStdString());
    d.device ("Two", { 0, 1 }); d.settle(); page.reload(); contains (page.status(), "현재 장치에 없습니다", "Ears without a channel");
    {
        const juce::ScopedValueSetter<bool> unplugged (FakeOutputs::present, false);
        d.engine.getDeviceManager().closeAudioDevice(); d.steps (10); page.reload();
        check (! page.status().contains (ko ("다시 골라야")), "Asks to choose without a device: " + page.status().toStdString()); contains (page.status(), "출력 장치를 연결", "No device");
    }
    // An old project: the headphones moved to another device and left corrections behind.
    d.device ("Eight", allPorts); d.settle(); auto project = oldProject (d, allPorts, allPorts, PlaybackOutputType::speakers, 0); auto& bank = project.playbackOutputs->banks[1];
    bank.topology = "RoutingFake|Two|outputs:0,1,;"; bank.headphoneLeft = 0; bank.headphoneRight = 1; d.outputs->restore (project); d.settle();
    LayoutPage opened (d); const auto rows = d.outputs->layoutPositions().size(); check (rows > 8, "The project has no extra outputs");
    for (size_t i = 8; i < rows; ++i) check (labelWith (opened.page, ko ("출력 ") + juce::String ((int) i + 1)) == nullptr, "An output that no device has looks connected");
    check (labelWith (opened.page, ko ("연결 안 됨")) != nullptr && labelWith (opened.page, ko ("출력 8")) != nullptr, "Labels of the outputs");
}

// Random channel lists of one interface. A port keeps its role, corrections, route
// ends and links, or the page refuses to confirm and names the port.
void randomPorts (int firstSeed, int lastSeed)
{
    int confirmed = 0, refused = 0;
    for (int seed = firstSeed; seed <= lastSeed; ++seed)
    {
        juce::Random random (seed);
        Desk d; d.playback (false);
        std::vector<juce::String> role { "None", "FL", "Custom", "FR", "SUB1", "TR", "None", "None" };
        std::vector<double> gain (8), ear (8);
        int phones[2] { 6, 7 };
        d.layout (role);
        for (int i = 0; i < 8; ++i) if (role[(size_t) i] != "None") d.dsp (i).gainDb = gain[(size_t) i] = -1 - random.nextInt (20);
        d.dsp (3).gainDb = gain[3] = gain[1];
        Route::create (*d.routing, 1); Route::join (*d.routing, 3); gain[3] = gain[1];
        d.install ("Corrections"); d.settle();
        d.outputs->setLevel (3, -7, 5);
        d.session->configuration().customRoutesInitialised = true;
        d.session->configuration().customOutputRoutes = { { 3, 2, 0.5f } };
        d.outputs->capture();
        d.outputs->configureHeadphoneChannels (6, 7);
        d.outputs->select (PlaybackOutputType::headphones); d.ready ("Headphones");
        for (int i = 6; i < 8; ++i) d.dsp (i).gainDb = ear[(size_t) i] = -i;
        d.install ("Ears"); d.settle();
        d.outputs->select (PlaybackOutputType::speakers); d.ready ("Speakers");
        LayoutPage page (d);
        PairPage pair (d);
        for (int step = 0; step < 5; ++step)
        {
            const auto where = "Seed " + std::to_string (seed) + " step " + std::to_string (step) + ": ";
            std::vector<int> ports;
            for (int p = 0; p < 8; ++p) if (random.nextInt (role[(size_t) p] == "None" && p != phones[0] && p != phones[1] ? 2 : 14) != 0) ports.push_back (p);
            d.device ("Eight", ports); d.settle();
            const auto on = [&] (int p) { return std::find (ports.begin(), ports.end(), p) != ports.end(); };
            const bool phonesFirst = random.nextBool();
            for (const bool speakers : { ! phonesFirst, phonesFirst })
            {
                d.outputs->select (speakers ? PlaybackOutputType::speakers : PlaybackOutputType::headphones); d.settle();
                page.reload(); pair.page.refresh();
                bool complete = true;
                for (int p = 0; p < 8; ++p)
                    if (! on (p) && ((speakers && role[(size_t) p] != "None") || role[(size_t) p] == "SUB1" || role[(size_t) p] == "TR" || (! speakers && (p == phones[0] || p == phones[1]))))
                    {
                        const auto& optional = d.outputs->state().active();
                        if ((role[(size_t) p] == "SUB1" && ! optional.includeSubs) || (role[(size_t) p] == "TR" && ! optional.includeTr)) continue;
                        complete = false;
                        const auto port = "Port " + std::to_string (p + 1);
                        if (speakers) contains (page.status(), port.c_str(), where + "missing port"); else statusNames (d, port, where);
                    }
                auto& apply = speakers ? page.apply() : pair.apply();
                if (! complete)
                {
                    check (! apply.isEnabled(), where + "an incomplete connection can be confirmed"); ++refused;
                    // Whatever is gone, the same page offers a way out.
                    if (speakers) { page.repair (d.engine.getActiveOutputChannelCount()); check (page.apply().isEnabled(), where + "no way out: " + page.status().toStdString()); page.reload(); continue; }
                    if (ports.size() < 2) continue;
                    phones[0] = ports[(size_t) random.nextInt ((int) ports.size())]; do phones[1] = ports[(size_t) random.nextInt ((int) ports.size())]; while (phones[1] == phones[0]);
                    pair.pick (false, phones[0]); pair.pick (true, phones[1]); check (apply.isEnabled(), where + "no way out: " + pair.text().toStdString());
                }
                if (apply.isEnabled()) { apply.onClick(); ++confirmed; }
                d.ready (where + "playback");
                for (size_t i = 0; i < ports.size(); ++i)
                {
                    const auto p = (size_t) ports[i]; const auto out = d.played ((int) i); const auto port = where + "port " + std::to_string (p + 1);
                    if (speakers)
                    {
                        if (role[p] == "None") { check (out.role == OutputRole::none, port + " plays"); continue; }
                        checkText (out.speakerPosition, role[p], port); checkNear (out.dsp.gainDb, gain[p], 1e-9, port + " correction");
                        if (role[p] == "TR") checkNear (d.outputs->state().banks[0].trDb[i], -7, 1e-9, port + " tactile level");
                    }
                    else if ((int) p == phones[0] || (int) p == phones[1])
                    { checkText (out.speakerPosition, (int) p == phones[0] ? "HPL" : "HPR", port); checkNear (out.dsp.gainDb, ear[p], 1e-9, port + " ear correction"); }
                }
                if (speakers)
                {
                    const auto routes = d.outputs->state().banks[0].customRoutes;
                    check (routes.size() == 1 && ports[(size_t) routes[0].input] == 3 && ports[(size_t) routes[0].output] == 2, where + "route ends");
                    const auto links = d.engine.getRoutingState().linkGroups;
                    check (links.size() == 1 && ports[(size_t) links[0].hostChannel] == 1 && ports[(size_t) links[0].memberChannels[1]] == 3, where + "link group");
                }
            }
        }
    }
    check (confirmed >= 4 && refused >= 1, "Too few cases: " + std::to_string (confirmed) + " confirmed, " + std::to_string (refused) + " refused");
}
void randomPortsShort() { randomPorts (1, 1); }

struct Counter final : juce::ChangeListener { void changeListenerCallback (juce::ChangeBroadcaster*) override { ++count; } int count = 0; };

void noDevice()
{
    Desk d; d.playback();
    const juce::ScopedValueSetter<bool> unplugged (FakeOutputs::present, false);
    d.engine.getDeviceManager().closeAudioDevice(); d.steps (10);
    Counter counter; d.outputs->addChangeListener (&counter);
    d.steps (60);
    d.outputs->removeChangeListener (&counter);
    check (counter.count <= 1, "Without a device the controller announces a change " + std::to_string (counter.count) + " times in 60 ticks");
}

void importMessage()
{
    Desk d;
    d.routing->openHardwareOutputEq (0);
    auto& editor = *Route::editor (*d.routing);
    for (const int gain : { -3, -6, -9 })
        check (editor.importEqText ("Filter 1: ON PK Fc 100 Hz Gain " + juce::String (gain) + " dB Q 1"), "Import");
    d.run ([&] { return std::abs (d.played (0).dsp.peqBands[0].gainDb + 9) < 1e-9; }, "The imported EQ says it is there, but never plays");
    contains (Peq::status (editor), "가져왔습니다", "Import message");
}

void clipboardKeys()
{
    ChannelDspConfig config; int changes = 0;
    PeqEditorComponent editor (config, false, juce::File(), [&] (const auto&) { ++changes; });
    juce::String text; Peq::clipboard (editor, text);
    const auto command = juce::ModifierKeys (juce::ModifierKeys::commandModifier);
    check (Peq::key (editor, { 'C', command, 0 }) && text.isNotEmpty(), "The copy shortcut does nothing");
    check (Peq::key (editor, { 'V', command, 0 }) && changes == 1, "The paste shortcut does nothing");
    check (! Peq::key (editor, { 'C', juce::ModifierKeys (juce::ModifierKeys::commandModifier | juce::ModifierKeys::shiftModifier), 0 }), "Shift");
   #if JUCE_MAC
    check (! Peq::key (editor, { 'V', juce::ModifierKeys (juce::ModifierKeys::ctrlModifier), 0 }), "Control+V is not paste on macOS");
    contains (Peq::copyTip (editor), "⌘C", "Tooltip");
   #else
    contains (Peq::copyTip (editor), "Ctrl+C", "Tooltip");
   #endif
}

RewEqImportResult rew (const juce::String& filters, const juce::String& title = "L: seat 1")
{
    return importRewEqText ("Filter Settings file\n\nRoom EQ V5.40\nDated: 25-Dec-2026 09:00:00\n\nNotes:first line\nmoved the sofa: louder\n\nEqualiser: Generic\n"
                            + title + "\n" + filters);
}

void rewFiles()
{
    const auto r = rew ("Filter  1: ON  PK       Fc   63.0 Hz  Gain  -5.0 dB  Q  4.00\nFilter  2: ON  None\n"
                        "Filter  3: ON  LS Q     Fc  80.0 Hz  Gain  3.0 dB  Q  0.900\nFilter  4: ON  HS Q     Fc 8000 Hz  Gain -2.0 dB  Q  0.8\n"
                        "Filter  5: ON  LP Q     Fc 120 Hz  Q  0.71\nFilter  6: ON  HP Q     Fc 20 Hz  Q  0.60\nFilter  7: ON  Notch    Fc 50 Hz  Q  30\n");
    check (r.success, "A REW filter file is refused: " + r.error.toStdString());
    const PeqBandType types[] { PeqBandType::bell, PeqBandType::bell, PeqBandType::lowShelf, PeqBandType::highShelf,
                                PeqBandType::lowPass, PeqBandType::highPass, PeqBandType::notch };
    check (r.config.peqBands.size() == 7, "Band count");
    for (size_t i = 0; i < 7; ++i) check (r.config.peqBands[i].type == types[i], "Type of band " + std::to_string (i + 1));
    checkNear (r.config.peqBands[2].q, .9, 1e-9, "Low shelf Q"); checkNear (r.config.peqBands[3].gainDb, -2, 1e-9, "High shelf gain");
    check (rew ("Filter 1: ON PK Fc 63 Hz Gain -5 dB Q 4\n", "Left").success, "Plain title");

    // What follows the filters, other text, and types without an exact equivalent stay refused.
    check (! rew ("Filter 1: ON PK Fc 63 Hz Gain -5 dB Q 4\nCopy: L=R\n").success, "Routing after the filters was ignored");
    check (! rew ("Filter 1: ON Modal Fc 63 Hz Gain -5 dB Q 4 T60 target 300 ms\n").success, "Modal");
    check (! rew ("Filter 1: ON LS 6dB Fc 63 Hz Gain -5 dB\n").success, "First-order shelf");
    check (! importRewEqText ("Left\nFilter 1: ON PK Fc 63 Hz Gain -5 dB Q 4\n").success, "Unknown text accepted");
    check (! importRewEqText ("Include: other.txt\nFilter 1: ON PK Fc 63 Hz Gain -5 dB Q 4\n").success, "Include accepted");
    check (! rew ("").success, "An empty REW file was accepted");
}

void headroom()
{
    for (const double q : { 1.0, 10.0, 30.0, 100.0 })
        for (const double hz : { 33.0, 251.3, 7123.0 })
        {
            ChannelDspConfig c; c.peqBands[0] = { true, PeqBandType::bell, hz, 12, q };
            PeqEditorComponent editor (c, false, juce::File(), {});
            checkNear (editor.getSuggestedHeadroomGainDb(), -12, .1, "Headroom of +12 dB at " + std::to_string (hz) + " Hz, Q " + std::to_string (q));
        }
    ChannelDspConfig c; c.peqBands[0] = { true, PeqBandType::lowPass, 251.3, 0, 40 };
    PeqEditorComponent resonance (c, false, juce::File(), {});
    checkNear (resonance.getSuggestedHeadroomGainDb(), -20 * std::log10 (40.0), .05, "Headroom of a resonant low-pass");
    PeqEditorComponent flat (ChannelDspConfig{}, false, juce::File(), {});
    checkNear (flat.getSuggestedHeadroomGainDb(), 0, 0, "Flat EQ");
    check (! Peq::headroom (flat).contains ("-0.0"), "Negative zero: " + Peq::headroom (flat).toStdString());
    ChannelDspConfig tiny; tiny.gainDb = -.04;
    PeqEditorComponent nearZero (tiny, false, juce::File(), {});
    check (! Peq::headroom (nearZero).contains ("-0.0"), "Negative zero after rounding: " + Peq::headroom (nearZero).toStdString());
}

void tactileSlope()
{
    ChannelDspConfig c; c.trSlope.enabled = true; c.trSlope.pivotFrequencyHz = 40; c.trSlope.slopeDbPerOct = -6; c.trSlope.maxBoostDb = 12; c.trSlope.minCutDb = -24;
    PeqEditorComponent editor (c, true, juce::File(), {});
    const auto applied = makeTrSlopeResponse (c.trSlope, 48000);
    double peak = 0; for (double hz = 10; hz <= 20000; hz *= 1.002) peak = std::max (peak, applied.gainDbAtFrequency (hz));
    checkNear (editor.getSuggestedHeadroomGainDb(), -peak, .02, "The plot shows another TR slope than the output plays");
}

void removeBand()
{
    Desk d;
    d.routing->openHardwareOutputEq (0);
    auto& editor = *Route::editor (*d.routing);
    const auto before = Peq::rows (editor).size();
    Peq::rows (editor)[0].remove->triggerClick(); pumpMessages (30);
    d.run ([&] { return Peq::rows (editor).size() == before - 1; }, "Remove");

    // The handler of the clicked button is still running when the change is reported.
    ChannelDspConfig config; bool reported = false, alive = false;
    juce::Component::SafePointer<juce::Button> clicked;
    PeqEditorComponent page (config, false, juce::File(), [&] (const auto&) { reported = true; alive = clicked != nullptr; });
    clicked = Peq::rows (page)[2].remove.get();
    clicked->onClick();
    check (reported && alive, "The clicked button was destroyed inside its own handler");
    check (Peq::rows (page).size() == config.peqBands.size() - 1, "Rows after removing a band");
}

void stripRange()
{
    Desk d;
    d.dsp (0).gainDb = -47.5; d.install ("Deep cut");
    ChannelPanelComponent strip (*d.routing, 0);
    auto& gain = slider (strip, "출력 게인 (dB)");
    checkNear (gain.getValue(), -47.5, .05, "The strip shows another gain than the output plays");
    d.dsp (0).gainDb = 0; d.install ("Reset"); strip.refreshFromState();
    checkNear (gain.getMinimum(), -24, 1e-9, "Usual range");
}

void transientErrors()
{
    for (const auto* text : { "A previous hardware-output transition is awaiting control-thread reclamation.",
                              "The audio device changed while preparing the routing state.",
                              "The routing state changed before the prepared runtimes could be installed.",
                              "Completed hardware-output transitions could not be reclaimed safely.",
                              "A previous input/program routing transition is still active.",
                              "A spatial mode transition is still completing. Apply again shortly.",
                              "A playback transition is still completing. Apply again shortly." })
        check (isTransientRoutingError (text), std::string ("Given up instead of retried: ") + text);
    for (const auto* text : { "", "Routing is locked during a measurement workflow.", "The FIR file no longer exists.",
                              "Matrix correction owns these outputs. Disable it in Playback before editing mono EQ, delay or FIR." })
        check (! isTransientRoutingError (text), std::string ("Retried forever: ") + text);
}

BusMatrixStageSnapshot customStage()
{
    BusMatrixStageSnapshot stage;
    stage.direct.sourceLabels = { "FL", "FR" }; stage.direct.destinationLabels = { "Out 1" };
    stage.direct.cells.resize (2);
    stage.direct.cells[0].connected = stage.direct.cells[0].firEditable = true; stage.direct.cells[0].gain = .5f;
    stage.direct.cells[0].firOwner = "a"; stage.direct.cells[0].firDescription = "a.wav";
    return stage;
}

void matrixCellMenu()
{
    const auto stage = customStage();
    auto items = busMatrixCellActions (stage.direct.cells[0]);
    check (items == std::vector<BusMatrixEditKind> ({ BusMatrixEditKind::setGain, BusMatrixEditKind::chooseFir, BusMatrixEditKind::clearFir }),
           "A connected custom path offers no volume and filter");
    check (busMatrixCellActions (stage.direct.cells[1]).empty(), "An open path offers a volume");
    auto fixed = stage.direct.cells[0]; fixed.editable = false;
    check (busMatrixCellActions (fixed).empty(), "A fixed path can be edited");
    auto plain = stage.direct.cells[0]; plain.firEditable = false;
    check (busMatrixCellActions (plain) == std::vector<BusMatrixEditKind> ({ BusMatrixEditKind::setGain }), "Path without its own filter");
    double gain = 0;
    check (parseBusMatrixGainDb ("-6", gain) && std::abs (gain - .501187) < 1e-5, "-6 dB");
    check (parseBusMatrixGainDb (" 0 dB ", gain) && std::abs (gain - 1) < 1e-9, "0 dB");
    check (! parseBusMatrixGainDb ("loud", gain) && ! parseBusMatrixGainDb ("20", gain) && ! parseBusMatrixGainDb ("", gain), "Invalid volume accepted");
}

// Finding 6: the volume of a disconnected path belongs to the open project.
void matrixGainForgotten()
{
    Desk d; d.playback (false);
    BusMatrixComponent m; m.setVisible (true); m.setBounds (0, 0, 900, 500);
    const auto put = [&] (bool connected, float gain)
    {
        std::array<BusMatrixStageSnapshot, 3> stages; stages[0].visible = stages[1].visible = false;
        stages[2] = customStage(); stages[2].title = "x"; stages[2].direct.cells[0].connected = connected; stages[2].direct.cells[0].gain = gain;
        m.setStages (stages);
    };
    BusMatrixEdit last; int edits = 0; m.onEdit = [&] (const BusMatrixEdit& e) { last = e; ++edits; };
    const auto click = [&]
    {
        const auto cell = m.getCellBounds (BusMatrixSide::direct, 0, 0).getCentre();
        auto* view = m.getComponentAt (cell); const auto at = view->getLocalPoint (&m, cell).toFloat();
        const auto before = edits; view->mouseDown (mouse (*view, at, at, false)); check (edits == before + 1, "The click reached no cell");
    };
    m.setStage (2);
    put (true, 3.98f); click(); check (! last.connected, "Disconnect");
    put (false, 1.0f); click(); check (last.connected, "Connect"); checkNear (last.gain, 3.98, 1e-5, "Volume after a click by mistake");
    put (true, 3.98f); click();
    persistence::SystemPresetSnapshot other; other.playbackOutputs = d.outputs->capture();
    d.outputs->restore (other);
    put (false, 1.0f); click(); check (last.connected, "Connect"); checkNear (last.gain, 1, 0, "Volume in another project");
}

const Suite suite { "routingui", {
    { "eq-drag-survives", eqDrag },
    { "eq-stale-editor", eqMissingFilter },
    { "response-fir-rejected", rejectedResponseFir },
    { "wide-output-bank", wideOutputBank },
    { "stopped-tap-restore", stoppedTapRestore },
    { "queued-filter-batches", queuedFilterBatches },
    { "strip-final-value", stripDrag },
    { "link-keeps-sub", linkKeepsRole },
    { "device-round-trip", deviceRoundTrip },
    { "channel-unticked", channelUnticked },
    { "held-measurements", heldMeasurements },
    { "missing-filter", missingFilter },
    { "missing-filter-returns", missingFilterReturns },
    { "matrix-then-headphones", matrixThenHeadphones },
    { "missing-matrix", missingMatrix },
    { "refused-correction", refusedCorrection },
    { "malformed-correction", malformedCorrection },
    { "ambiguous-port-draft", ambiguousPortDraft },
    { "contradictory-ports", contradictoryPorts },
    { "scene-xtc-label", sceneXtcLabel },
    { "same-count-device", sameCountDevice },
    { "no-device-quiet", noDevice },
    { "import-plays", importMessage },
    { "clipboard-keys", clipboardKeys },
    { "rew-files", rewFiles },
    { "headroom", headroom },
    { "tactile-slope", tactileSlope },
    { "remove-band", removeBand },
    { "strip-range", stripRange },
    { "transient-errors", transientErrors },
    { "matrix-cell-menu", matrixCellMenu },
    { "matrix-gain-forgotten", matrixGainForgotten },
    { "confirm-keeps-ports", confirmKeepsPorts },
    { "phones-keep-ports", phonesKeepPorts },
    { "used-port-gone", usedPortGone },
    { "custom-route-moves", customRouteMoves },
    { "headphones-first", headphonesFirst },
    { "ports-return", portsReturnInAnyOrder },
    { "link-with-missing-port", linkWithMissingPort },
    { "held-strips", heldStrips },
    { "random-ports", randomPortsShort },
    { "phones-draft-dropped", phonesDraftDropped },
    { "old-two-lists", oldTwoLists },
    { "old-two-lists-sub", oldTwoListsShareSub },
    { "ear-and-sub-gone", earAndSubGone },
    { "import-leftovers", importLeftovers },
    { "sub-returns", subReturns },
    { "layout-page-texts", layoutPageTexts },
    { "import-by-role", importByRole },
} };
}
