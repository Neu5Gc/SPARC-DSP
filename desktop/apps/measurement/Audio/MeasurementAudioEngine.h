#pragma once

#include "JuceIncludes.h"
#include "Audio/AudioDeviceRecovery.h"
#include "Routing/RoutingModel.h"
#include "../../processor/Audio/Loopback/WasapiLoopbackCapture.h"

#include <array>
#include <atomic>
#include <cmath>
#include <functional>
#include <cstdint>
#include <vector>

namespace xtc
{
struct MeasurementAudioEngineTestAccess;
class AppStateStore;

inline juce::String disconnectedDeviceText() { return juce::String::fromUTF8 ("오디오 장치가 연결되지 않았습니다."); }

enum class MeasurementActionType
{
    none = 0,
    levelCheck,
    capture
};

enum class MeasurementSignalRoute
{
    deviceOutput = 0,
    processorInput,
    processorOutput,
    processorCorrectedOutput
};

// Captured by each request; no persistent UI switch can bypass a later room
// sweep. Standalone deviceOutput always remains a raw acquisition boundary.
enum class MeasurementExcitationPurpose { roomResponse=0, deviceResponse };

struct MeasurementLevelCheckTarget
{
    MeasurementSignalRoute route = MeasurementSignalRoute::deviceOutput;
    std::array<int, 2> outputChannels { 0, -1 };
    int outputChannelCount = 1;
    MeasurementExcitationPurpose purpose = MeasurementExcitationPurpose::roomResponse;
};

struct MeasurementCaptureSegment
{
    int outputChannel = -1;
    int startSample = 0;
    std::vector<float> signal;
    float gainLinear = 1.0f;
    std::vector<int> outputChannels; // Empty retains legacy single-output playback.
    bool bypassOutputProcessing = false; // Raw timing markers only.
    std::vector<float> outputChannelGains; // Empty means unity; otherwise one bounded gain per group output.
};

struct MeasurementCaptureSegmentInfo
{
    int outputChannel = -1;
    int startSample = 0;
    int sampleCount = 0;
    float excitationGainLinear = 1.0f; // Immutable common/segment gain; excludes intentional grouped routing weights.
};

struct MeasurementCapturePlan
{
    MeasurementSignalRoute route = MeasurementSignalRoute::deviceOutput;
    MeasurementExcitationPurpose purpose = MeasurementExcitationPurpose::roomResponse;
    std::vector<MeasurementCaptureSegment> segments;
    int totalCaptureSamples = 0;
    int armSilenceSamples = 0;
    float gainLinear = 1.0f;
    std::array<int, 2> inputChannels { 0, -1 };
    // External player/AVR capture: no excitation and no required local output.
    // No segments; raw deviceOutput/processorOutput route, bounded at 10 min.
    bool applyChannelMeasurementTrims = true;
    bool recordOnly = false;
};

struct MeasurementCapturePlaybackCursor
{
    int segmentIndex = 0;
};

bool normaliseMeasurementCaptureTimeline (MeasurementCapturePlan&, juce::String& error);
bool readMeasurementCaptureTimelineSample (
    const std::vector<MeasurementCaptureSegment>&,
    MeasurementCapturePlaybackCursor&,
    int timelineSample,
    int& outputChannel,
    float& signalSample) noexcept;

struct MeasurementCaptureResult
{
    juce::String measurementMicrophoneId, measurementMicrophoneName;
    bool independentMicrophoneClock = false;
    juce::String responseCalibrationIdentity;
    MeasurementExcitationPurpose excitationPurpose=MeasurementExcitationPurpose::roomResponse;
    double sampleRate = 0.0;
    int outputChannel = 0;
    std::vector<MeasurementCaptureSegmentInfo> segments;
    std::array<int, 2> inputChannels { 0, -1 };
    int inputChannelCount = 1;
    int capturedSamples = 0;
    int armedDiscardedSamples = 0;
    std::array<std::vector<float>, 2> recordedInputs;
    std::array<float, 2> armedPeakAbs { 0.0f, 0.0f };
    std::array<int, 2> armedNonFiniteInputSamples { 0, 0 };
    std::array<float, 2> peakAbs { 0.0f, 0.0f };
    std::array<double, 2> rmsLinear { 0.0, 0.0 };
    std::array<bool, 2> clipLatched { false, false };
    std::array<int, 2> nonFiniteInputSamples { 0, 0 };
    bool outputProtectionTriggered = false;
    juce::String error;

    float excitationGainAt (int timelineSample) const noexcept
    {
        for (const auto& segment : segments)
        {
            const auto offset = static_cast<std::int64_t> (timelineSample) - segment.startSample;
            if (offset >= 0 && offset < segment.sampleCount)
                return segment.excitationGainLinear;
        }
        return 0.0f;
    }
    bool succeeded() const noexcept
    {
        return error.isEmpty()
            && std::isfinite (sampleRate)
            && sampleRate > 0.0
            && capturedSamples > 0
            && ! recordedInputs[0].empty()
            && recordedInputs[0].size() == (size_t) capturedSamples
            && (inputChannelCount == 1
                || (inputChannelCount == 2
                    && recordedInputs[1].size() == recordedInputs[0].size()));
    }
};

class MeasurementAudioEngine : public juce::AudioIODeviceCallback,
                               private juce::AsyncUpdater,
                               private juce::Timer
{
public:
    using MeasurementCompletionCallback = std::function<void(MeasurementCaptureResult)>;

    struct ExternalProcessingTag {};

    MeasurementAudioEngine();
    explicit MeasurementAudioEngine (ExternalProcessingTag);
    ~MeasurementAudioEngine() override;

    double getMeasurementChannelTrimDb(int channel) const noexcept
    {return juce::isPositiveAndBelow(channel,128)?measurementChannelTrims[(size_t)channel]:0;}
    double measurementTrimDbForRoute (MeasurementSignalRoute route, int channel) const noexcept
    {
        return route == MeasurementSignalRoute::processorInput ? 0.0 : getMeasurementChannelTrimDb (channel);
    }
    bool setMeasurementChannelTrimDb(int channel,double db)
    {if(isMeasurementWorkflowBusy()||!juce::isPositiveAndBelow(channel,128)||!std::isfinite(db)||db<-36||db>12)return false;measurementChannelTrims[(size_t)channel]=db;return true;}
    bool initialise (juce::String& error, const juce::String& savedDeviceStateXml = {});
    bool requestDeviceRecovery();
    juce::String getDeviceRecoveryStatus() const;
    void failMeasurementForDeviceLoss();
    void attachToExternalDeviceManager (juce::AudioDeviceManager&);
    bool isProcessorIntegrated() const noexcept;
    // Message/control thread only; never queried by the audio callback.
    std::function<bool()> processorPresetTransactionProvider;
    std::function<juce::String()> processorOutputTopologyProvider;
    juce::String getProcessorOutputTopologyIdentifier() const { return processorOutputTopologyProvider ? processorOutputTopologyProvider() : juce::String(); }
    std::function<std::uint64_t()> processorAppliedRevisionProvider;
    std::function<juce::String()> processorResponseCalibrationIdentityProvider;
    std::function<double()> processorMaximumOutputDelayMsProvider;
    std::function<OutputSourceSelect(int)> processorOutputSourceProvider;
    OutputSourceSelect getProcessorOutputSource (int output) const
    { return processorOutputSourceProvider ? processorOutputSourceProvider (output) : OutputSourceSelect::off; }
    std::uint64_t getProcessorAppliedRevision() const { return processorAppliedRevisionProvider ? processorAppliedRevisionProvider() : 0; }
    double getProcessorMaximumOutputDelayMs() const { return processorMaximumOutputDelayMsProvider ? processorMaximumOutputDelayMsProvider() : 0.0; }
    void setProcessorOutputChannelCount (int count);
    void setProcessorOutputConfiguration (std::vector<OutputRole> roles);
    int getProcessorOutputChannelCount() const noexcept;
    OutputRole getProcessorOutputRole (int outputIndex) const noexcept;
    bool isProcessorOutputTr (int outputIndex) const noexcept;
    juce::AudioDeviceManager& getDeviceManager() noexcept;
    const juce::AudioDeviceManager& getDeviceManager() const noexcept;
    juce::AudioFormatManager& getFormatManager() noexcept;

    // Control thread only. Empty endpoint ID selects the primary hardware input.
    static std::vector<LoopbackCaptureDevice> availableMeasurementMicrophones();
    // Bind the existing app-local settings owner once; restores identity without
    // substituting another endpoint. Review mode never opens the saved device.
    void attachMicrophonePreferences (AppStateStore&);
    juce::String setMeasurementMicrophone (const juce::String& endpointId);
    juce::String measurementMicrophoneId() const;
    juce::String measurementMicrophoneName() const;
    // A device pair opens under the output name; the microphone is the input side.
    static juce::String primaryInputName (const juce::String& input, const juce::String& device)
    { return input.isNotEmpty() ? input : device; }
    // JUCE joins two Core Audio devices into one callback without a common clock.
    static bool usesSeparateDeviceClocks (const juce::String& deviceType, const juce::String& input, const juce::String& output)
    { return deviceType == "CoreAudio" && input.isNotEmpty() && output.isNotEmpty() && input != output; }
    // Stricter than the rule above, for arrival times compared between two sweeps. A Windows driver pairs
    // any two endpoints without a common clock and names the interface in the last parentheses.
    static bool inputSharesOutputClock (const juce::String& deviceType, const juce::String& input, const juce::String& output);
    bool measurementSharesOneClock() const;
    /** True when played and recorded samples do not share one clock. */
    bool measurementUsesSeparateClocks() const;
    /** Korean notice for the page before a sweep; empty when one clock is used. */
    juce::String separateClockNotice() const;
    juce::String measurementMicrophoneStatus() const;
    juce::BigInteger measurementInputMask() const;
    juce::StringArray measurementInputNames() const;

    juce::String serialiseDeviceState() const;
    bool applyDeviceStateXml (const juce::String& stateXml, juce::String& error);

    bool startMeasurementLevelCheck (const std::array<std::vector<float>, 2>& excitationSignals,
                                     MeasurementLevelCheckTarget target,
                                     float playbackGainLinear,
                                     juce::String& error,
                                     std::array<int, 2> inputChannels = { 0, 1 },
                                     const void* workflowOwner = nullptr);
    bool startMeasurementCapture (const std::vector<float>& excitationSignal,
                                  int outputChannel,
                                  int captureTailSamples,
                                  int armSilenceSamples,
                                  float playbackGainLinear,
                                  MeasurementCompletionCallback callback,
                                  juce::String& error,
                                  std::array<int, 2> inputChannels = { 0, -1 },
                                  MeasurementSignalRoute route = MeasurementSignalRoute::deviceOutput,
                                  const void* workflowOwner = nullptr);
    bool startSegmentedMeasurementCapture (MeasurementCapturePlan,
                                           MeasurementCompletionCallback,
                                           juce::String& error,
                                           const void* workflowOwner = nullptr);
    bool cancelMeasurementCapture (const void* workflowOwner = nullptr);
    bool isMeasurementCaptureActive() const noexcept;
    bool isMeasurementSessionBusy() const noexcept;
    bool beginMeasurementWorkflow (const void* owner) noexcept;
    bool endMeasurementWorkflow (const void* owner) noexcept;
    bool isMeasurementWorkflowOwnedBy (const void* owner) const noexcept;
    bool isMeasurementWorkflowBusy() const noexcept;
    bool beginMeasurementPostProcessing (const void* owner) noexcept;
    void endMeasurementPostProcessing (const void* owner) noexcept;
    std::uint64_t getMeasurementSessionGeneration() const noexcept;
    std::uint64_t getAudioDeviceLifecycleGeneration() const noexcept;
    MeasurementActionType getMeasurementActionType() const noexcept;
    MeasurementSignalRoute getMeasurementSignalRoute() const noexcept;
    MeasurementExcitationPurpose getMeasurementExcitationPurpose() const noexcept
    {return (MeasurementExcitationPurpose)activeExcitationPurpose.load(std::memory_order_acquire);}
    bool getLatestMeasurementInputBlocks (std::array<std::vector<float>, 2>& blocks,
                                          double& sampleRate,
                                          MeasurementActionType& actionType,
                                          std::array<float, 2>& peakAbs,
                                          std::array<bool, 2>& clipLatched) const;
    // Value-only diagnostics. UI uses counter advances with its own clock to
    // distinguish fresh silent buffers from a stopped callback/publication.
    struct InputDiagnostics
    {
        std::uint64_t callbackCount = 0, measurementBlockCount = 0, previewCount = 0;
        std::uint64_t lifecycleGeneration = 0;
        int callbackChannels = 0, callbackSamples = 0;
        std::array<int, 2> selectedChannels { 0, -1 };
        std::array<bool, 2> available {};
        std::array<float, 2> rmsLinear {}, peakAbs {};
        std::array<int, 2> nonFiniteSamples {};
        int captureSamples = 0, captureTotalSamples = 0, playbackSamples = 0;
        bool deviceRunning = false;
        bool programLoopback = false;
        MeasurementActionType action = MeasurementActionType::none;
    };
    bool getInputDiagnostics (InputDiagnostics&) const noexcept;
    juce::String getInputDiagnosticCompletionText() const;
    // Called once at hardware callback entry, before program/loopback processing.
    void observeHardwareInput (const float* const*, int channels, int samples, bool programLoopback = false) noexcept;

    void setLiveMonitorInputChannels (std::array<int, 2> inputChannels) noexcept;
    std::uint32_t setLiveMonitorInputChannelsAndGetClipBaseline (
        std::array<int, 2> inputChannels, int logicalChannel) noexcept;
    std::uint32_t getLiveMonitorClipGeneration (int logicalChannel) const noexcept;

    // Call from the message thread. The audio callback only marks completion;
    // this method transfers result buffers and invokes the client callback.
    void dispatchPendingMeasurementCompletion();

    void processExternalAudioBlock (const float* const* inputChannelData,
                                    int numInputChannels,
                                    float* const* destinationChannelData,
                                    int numDestinationChannels,
                                    int numSamples,
                                    float* const* rawReferenceChannelData = nullptr);
    // Audio thread: valid for the just-rendered corrected capture block, including completion.
    const std::uint8_t* getCorrectedCaptureRawReferenceMask() const noexcept;
    int getCorrectedCaptureRawReferenceMaskSize() const noexcept;
    void noteCorrectedVerificationOutputDiagnostics (int protectedSamples, int nonFiniteSamples) noexcept;
    void notePhysicalMeasurementOutputDiagnostics(int protectedSamples,int nonFiniteSamples) noexcept;

    void audioDeviceIOCallbackWithContext (const float* const* inputChannelData,
                                           int numInputChannels,
                                           float* const* outputChannelData,
                                           int numOutputChannels,
                                           int numSamples,
                                           const juce::AudioIODeviceCallbackContext&) override;
    void audioDeviceAboutToStart (juce::AudioIODevice* device) override;
    void audioDeviceStopped() override;
    void audioDeviceError (const juce::String&) override { deviceRecovery.deviceError(); }

private:
    std::array<double,128> measurementChannelTrims{};
    friend struct MeasurementAudioEngineTestAccess;
    friend struct RoomCorrectionVerificationTestAccess;

    enum class CompletionReason
    {
        none = 0,
        completed,
        outputUnavailable,
        inputUnavailable,
        deviceRestarted,
        deviceStopped,
        unsupportedSampleRate,
        cancelled
    };

    juce::AudioDeviceManager deviceManager;
    AudioDeviceRecovery deviceRecovery { deviceManager };
    bool manualRecoveryPending = false;
    juce::AudioFormatManager formatManager;
    juce::AudioDeviceManager* externalDeviceManager = nullptr;
    bool ownsAudioCallback = true;
    mutable juce::SpinLock processorOutputRolesLock;
    std::array<OutputRole, 64> processorOutputRoles {};
    int processorOutputRoleCount = 0;

    struct MeasurementState
    {
        bool active = false;
        bool recordOnly = false;
        MeasurementActionType actionType = MeasurementActionType::none;
        MeasurementSignalRoute signalRoute = MeasurementSignalRoute::deviceOutput;
        MeasurementExcitationPurpose purpose = MeasurementExcitationPurpose::roomResponse;
        juce::String responseCalibrationIdentity;
        juce::String measurementMicrophoneId, measurementMicrophoneName;
        bool separateClocks = false;
        std::uint64_t microphoneDiscontinuityBaseline = 0;
        int outputChannel = 0;
        std::array<int, 2> levelCheckOutputChannels { 0, -1 };
        int levelCheckOutputChannelCount = 1;
        std::array<int, 2> inputChannels { 0, -1 };
        int inputChannelCount = 1;
        std::vector<MeasurementCaptureSegment> captureSegments;
        MeasurementCapturePlaybackCursor capturePlaybackCursor;
        std::vector<std::uint8_t> rawReferenceMask;
        int rawReferenceMaskSize = 0;
        bool outputProtectionTriggered = false;
        int writePosition = 0;
        // Elapsed diagnostic saturates; each waveform has its own bounded phase.
        int playbackPosition = 0;
        std::array<size_t, 2> levelCheckPhases {};
        int totalSamples = 0;
        int armSilenceSamplesRemaining = 0;
        int armedDiscardedSamples = 0;
        float playbackGainLinear = 1.0f;
        double sampleRate = 0.0;
        std::array<std::vector<float>, 2> excitationSignals;
        std::array<std::vector<float>, 2> recordedInputs;
        std::array<float, 2> armedPeakAbs { 0.0f, 0.0f };
        std::array<int, 2> armedNonFiniteInputSamples { 0, 0 };
        std::array<float, 2> livePeakAbs { 0.0f, 0.0f };
        std::array<bool, 2> clipLatched { false, false };
        std::array<double, 2> inputSumSquares { 0.0, 0.0 };
        std::array<std::uint64_t, 2> inputSampleCounts { 0, 0 };
        std::array<int, 2> nonFiniteInputSamples { 0, 0 };
        MeasurementCompletionCallback callback;
        CompletionReason completionReason = CompletionReason::none;
        bool completionPending = false;
    };

    struct LatestInputPreview
    {
        std::array<std::vector<float>, 2> blocks;
        int sampleCount = 0;
        double sampleRate = 0.0;
        MeasurementActionType actionType = MeasurementActionType::none;
        std::array<float, 2> peakAbs { 0.0f, 0.0f };
        std::array<bool, 2> clipLatched { false, false };
    };

    static void fillResultDiagnosticsFromState (MeasurementCaptureResult&, const MeasurementState&);
    static void deactivateStatePreservingAudioThreadBuffers (MeasurementState&) noexcept;
    static juce::String completionErrorForReason (CompletionReason);
    void finishMeasurementFromAudioThread (CompletionReason) noexcept;
    void processMeasurementAudioBlock (const float* const* inputChannelData,
                                       int numInputChannels,
                                       float* const* destinationChannelData,
                                       int numDestinationChannels,
                                       int numSamples,
                                       float* const* rawReferenceChannelData = nullptr);
    void requestRequiredStandaloneSampleRate();
    bool validateMeasurementInputs (const std::array<int, 2>&, int&, juce::String&) const;
    void serviceMeasurementMicrophone();
    void handleAsyncUpdate() override;
    void timerCallback() override;

    // MeasurementState is written exclusively by the audio callback while active.
    // Message-thread start/cancel/completion work takes AudioDeviceManager's callback
    // lock before replacing it, so the realtime path never takes a blocking lock.
    // JUCE supplies compact active-input pointers; selection and capture metadata
    // use physical device indices. Prepared only during device lifecycle changes.
    std::array<int, 256> callbackInputPhysicalChannels {};
    int preparedInputChannelCount = 0;
    bool inputChannelMappingPrepared = false;
    // Published/reconfigured only while the primary callback is paused. The
    // producer is stopped BEFORE acquiring that callback lock. Allocation is lazy.
    std::unique_ptr<WasapiLoopbackCapture> measurementMicrophone;
    AppStateStore* microphonePreferences = nullptr; // App owner outlives the engine.
    juce::String selectedMicrophoneId, selectedMicrophoneName, microphoneControlError;
    juce::AudioBuffer<float> microphoneBlock;
    bool independentMicrophoneSelected = false;
    bool microphoneBlockValid = false;
    int microphoneBlockSamples = 0, microphoneBlockChannels = 0;
    std::uint64_t microphoneBlockSerial = 0;
    std::atomic<bool> microphoneReopenPending { false };
    // Only the standalone hardware callback expands outputs. Processor routes
    // already supply logical destinations and must retain their existing indices.
    std::array<int, 256> callbackOutputPhysicalChannels {};
    int preparedOutputChannelCount = 0;
    bool outputChannelMappingPrepared = false;
    MeasurementState measurementState;
    std::atomic<bool> measurementActive { false };
    std::atomic<bool> measurementSessionBusy { false };
    // A UI workflow keeps this lease from the initiating action through every
    // capture, analysis pass, and guided pose wait. The realtime callback never
    // reads or writes this control-path token.
    std::atomic<std::uintptr_t> measurementWorkflowOwner { 0 };
    // Control-path epoch used by UI callbacks to reject work opened before any
    // intervening measurement action. The realtime callback never reads it.
    std::atomic<std::uint64_t> measurementSessionGeneration { 0 };
    // Advances for every device stop/start notification, including the idle
    // gaps between passes in a guided or multi-pass workflow.
    std::atomic<std::uint64_t> audioDeviceLifecycleGeneration { 0 };
    // Non-zero only while one measurement UI owns background analysis. Start
    // paths read this under the existing callback lock; the callback does not.
    std::atomic<std::uintptr_t> measurementPostProcessingOwner { 0 };
    std::atomic<int> activeActionType { (int) MeasurementActionType::none };
    std::atomic<int> activeSignalRoute { (int) MeasurementSignalRoute::deviceOutput };
    std::atomic<int> activeExcitationPurpose { (int) MeasurementExcitationPurpose::roomResponse };
    std::atomic<int> liveMonitorInputChannel0 { 0 };
    std::atomic<int> liveMonitorInputChannel1 { 1 };
    std::array<std::atomic<std::uint32_t>, 2> liveMonitorClipGenerations {};

    // Preview publication is best-effort: the callback never waits for the UI.
    mutable juce::SpinLock inputDiagnosticsLock;
    InputDiagnostics rawInputDiagnostics;
    std::atomic<std::uint64_t> hardwareCallbackCount { 0 }, measurementBlockCount { 0 }, previewCount { 0 };
    std::atomic<int> diagnosticCaptureSamples { 0 }, diagnosticCaptureTotal { 0 }, diagnosticPlaybackSamples { 0 };
    std::atomic<int> diagnosticCompletionReason { (int) CompletionReason::none };
    std::atomic<bool> diagnosticDeviceRunning { false };
    // Prepared only by the device lifecycle. The callback uses this atomically
    // published state to fail mute if a device is reopened at an unsupported rate.
    std::atomic<bool> requiredSampleRateActive { true };
    std::atomic<bool> requiredStandaloneSampleRateCorrectionPending { false };
    std::atomic<bool> requiredStandaloneSampleRateCorrectionInProgress { false };
    // The manager may report the reopened device after setAudioDeviceSetup returns.
    std::atomic<bool> requiredStandaloneSampleRateCorrectionAwaitingDeviceStart { false };
    std::atomic<bool> requiredStandaloneSampleRateCorrectionAttempted { false };
    mutable juce::SpinLock previewLock;
    LatestInputPreview latestInputPreview;
};
} // namespace xtc

