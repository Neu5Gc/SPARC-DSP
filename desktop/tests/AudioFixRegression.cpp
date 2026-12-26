// SPDX-License-Identifier: AGPL-3.0-only
#include "Audio/Loopback/WasapiLoopbackCapture.h"
#include "Audio/Routing/OutputChainProcessor.h"
#include "Ui/Project/ProjectOpenPolicy.h"
#include "../apps/measurement/Audio/MeasurementAudioEngine.h"
#include "Persistence/AppStateStore.h"
#include <iostream>
#include <stdexcept>
#include <thread>

static void check (bool condition, const char* message)
{
    if (! condition) throw std::runtime_error (message);
}

namespace xtc
{
struct MeasurementAudioEngineTestAccess
{
    static void run()
    {
        juce::AudioDeviceManager manager;
        MeasurementAudioEngine engine (MeasurementAudioEngine::ExternalProcessingTag {});
        engine.attachToExternalDeviceManager (manager);
        MeasurementLevelCheckTarget target;
        target.route = MeasurementSignalRoute::deviceOutput;
        juce::String error;
        check (! engine.startMeasurementLevelCheck ({}, target, 1, error)
               && error.contains ("Integrated"), "integrated device route accepted");
        auto& state = engine.measurementState;
        state.completionPending = true;
        state.completionReason = MeasurementAudioEngine::CompletionReason::completed;
        state.captureSegments.resize (2);
        state.recordedInputs[0] = { 0.25f };
        int calls = 0;
        state.callback = [&] (MeasurementCaptureResult result)
        {
            ++calls;
            check (result.segments.size() == 2 && result.recordedInputs[0].at (0) == 0.25f,
                   "completion payload lost");
            check (! state.completionPending && ! engine.isMeasurementSessionBusy(), "completion still busy");
        };
        engine.dispatchPendingMeasurementCompletion();
        engine.dispatchPendingMeasurementCompletion();
        state.rawReferenceMask.resize (1024);
        state.completionPending = true;
        state.callback = [&] (auto) { ++calls; };
        check (engine.cancelMeasurementCapture(), "cancellation failed");
        engine.dispatchPendingMeasurementCompletion();
        check (calls == 1 && state.rawReferenceMask.empty(), "duplicate or cancelled callback");
    }
};

static void devices()
{
    juce::TemporaryFile temp (".settings");
    juce::PropertiesFile::Options options;
    options.applicationName = temp.getFile().getFileNameWithoutExtension();
    options.filenameSuffix = ".settings";
    options.folderName = temp.getFile().getParentDirectory().getFullPathName();
    options.millisecondsBeforeSaving = -1;
    check (options.getDefaultFile() == temp.getFile(), "unexpected settings path");
    const std::vector<juce::String> aux { "first", "second" };
    for (bool fail : { false, true })
    {
        options.doNotSave = fail;
        juce::ApplicationProperties properties;
        properties.setStorageParameters (options);
        AppStateStore store (properties);
        MainViewState state;
        state.auxOutputEnabled = true;
        state.auxOutputDeviceCount = 2;
        state.processorLoopbackDeviceId = "loop";
        if (fail)
        {
            check (store.loadAudioDeviceStateXml() == "primary" && store.loadAuxOutputDeviceStateXmls() == aux
                   && store.loadAuxOutputDeviceStateXml() == "first"
                   && store.loadMainViewState().processorLoopbackDeviceId == "loop", "incomplete device save");
        }
        check (store.saveProjectDevices ({}, fail ? "changed" : "primary", aux, state) == ! fail,
               "device save result ignored");
    }
}

struct WasapiLoopbackCaptureTestAccess
{
    static void run()
    {
        WasapiLoopbackCapture c;
        c.requested = true;
        c.running = true;
        c.sourceChannelCount = 1;
        c.runningSampleRate = 48000;
        c.effectiveTargetLatencyMs = 2;
        constexpr unsigned capacity = WasapiLoopbackCapture::ringCapacityFrames;
        c.writeFrameIndex = capacity;
        c.ring[0][0] = 0.75f;
        const auto continuity = c.measurementDiscontinuityCount();
        check (! c.reservePacket (1) && c.writeFrameIndex == capacity
               && c.measurementDiscontinuityCount() == continuity + 1, "full ring loss was not reported");
        c.readNeedsReprime = false;
        c.readPositionFrames = capacity - 96.5;
        c.nativeReadFrame = capacity - 97;
        juce::AudioBuffer<float> block (1, 32);
        c.readInto (block, 32);
        check (c.nativeReadFrame == capacity - 65, "interpolation base released early");
        check (c.reservePacket (capacity - 65) && ! c.reservePacket (capacity - 64), "partial packet accepted");
        check (c.ring[0][0] == 0.75f, "unread slot changed");
        c.requestReadReprime();
        c.readInto (block, 32);
        check (c.reservePacket (capacity), "reprime did not release discarded frames");
        std::array<float, WasapiLoopbackCapture::maximumCapturedChannels> frame { 0.5f };
        for (int i=0; i<96; ++i) c.writeFrame (frame, 1);
        c.readInto (block, 32);
        check (block.getSample (0, 0) == 0.5f, "playback failed after wrap");

        // Hold the consumer at the interpolation base while the producer fills
        // every remaining slot. A two-frame packet cannot straddle that base.
        const auto held = c.nativeReadFrame.load();
        const auto before = c.measurementDiscontinuityCount();
        const auto free = unsigned (capacity - (c.writeFrameIndex.load() - held));
        bool dropped = false;
        std::thread producer ([&]
        {
            if (! c.reservePacket (free - 1)) return;
            frame[0] = 0.125f;
            for (unsigned i=0; i<free-1; ++i) c.writeFrame (frame, 1);
            dropped = ! c.reservePacket (2);
        });
        const float sample = c.readInterpolatedSample (0, double (held) + 0.5);
        producer.join();
        check (dropped && c.measurementDiscontinuityCount() == before + 1
               && sample == 0.5f && c.readInterpolatedSample (0, double (held) + 0.5) == sample,
               "producer crossed consumer boundary");
    }
};

static void auxiliaryMimo()
{
    auto artifact = std::make_shared<LowbandMimoArtifact>();
    artifact->inputIds = artifact->outputIds = { "L", "R", "AuxL", "AuxR" };
    artifact->primaryOutputs = { 0, 1, 2, 3 };
    artifact->stageId = "test";
    artifact->offlineQualified = artifact->timingQualified = true;
    artifact->status = "offline_validated_pending_physical_acceptance";
    artifact->pathDelaySamples.resize (16);
    artifact->firLength = 1;
    artifact->fir.resize (16);
    std::vector<OutputChannelConfig> channels (4);
    for (size_t i=0; i<4; ++i)
    {
        channels[i].role = OutputRole::speaker;
        channels[i].speakerPosition = artifact->inputIds[i];
        artifact->fir[i*5] = 1;
    }
    juce::String error;
    auto matrix = OutputMimoRuntime::prepare (artifact, channels, 64, error);
    if (! matrix) throw std::runtime_error (error.toStdString());
    juce::AudioFormatManager formats;
    OutputChainProcessor chain (formats);
    chain.prepare (48000, 64, channels.size());
    chain.setConfig (channels);
    chain.exchangeMimo (matrix);
    juce::AudioBuffer<float> source (4, 64), transport (66, 64);
    source.clear();
    for (int i=0; i<4; ++i) source.setSample (i, 0, 0.25f);
    for (int width : { 4, 66 })
    {
        transport.setSample (65, 0, 0.5f);
        chain.render (channels, source, 1, transport.getArrayOfWritePointers(), width, 64, false, &source);
        check (! chain.matrixCorrection()->fault, "reserved channels faulted the matrix");
        for (int i=0; i<4; ++i)
            check (transport.getMagnitude (i, 0, 64) > 0.01f, "silent primary or auxiliary MIMO output");
        if (width == 66) check (transport.getSample (65, 0) == 0, "stale transport slot");
    }
}
}

int main()
{
    try
    {
        juce::ScopedJuceInitialiser_GUI init;
        xtc::devices();
        xtc::MeasurementAudioEngineTestAccess::run();
        using namespace xtc::project_open;
        check (! restoreOnExit (Exit::newerEdit, true, true), "newer edit lost");
        check (restoreOnExit (Exit::failure, true, true), "device rollback skipped");
        Warmup warmup;
        warmup.start (100, 10, 200);
        check (! warmup.failed (2900, 20, true), "normal progress timed out");
        check (warmup.failed (5900, 20, true), "stalled output did not time out");
        warmup.start (100, 10, 200);
        check (warmup.failed (101, 11, false), "stopped device ignored");
        for (int i=1; i<=15; ++i)
            check (! warmup.failed (100+i*1000, 10+i, true), "premature deadline");
        check (warmup.failed (15300, 26, true), "progress reset absolute deadline");
        xtc::WasapiLoopbackCaptureTestAccess::run();
        xtc::auxiliaryMimo();
        std::cout << "Device store, measurement, project open policy, WASAPI ring and auxiliary MIMO passed\n";
        return 0;
    }
    catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
}
