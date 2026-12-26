#pragma once

#include "JuceIncludes.h"
#include "Audio/AudioDeviceRecovery.h"
#include "OutputTransportTiming.h"

#include <atomic>
#include <cstdint>
#include <vector>

namespace xtc
{
struct AuxOutputDeviceSinkTestAccess;

struct AuxOutputDeviceDiagnostics
{
    bool enabled = false;
    bool running = false;
    bool sampleRateMismatch = false;
    bool transportTimingReady = false;
    juce::String deviceName;
    double primarySampleRate = 0.0;
    double deviceSampleRate = 0.0;
    int primaryChannels = 0;
    int deviceChannels = 0;
    int sourceChannelOffset = 0;
    int sourceChannels = 0;
    double bufferFillMs = 0.0;
    double readRatio = 1.0;
    double commonPresentationMs = 0.0;
    double alignmentErrorMs = 0.0;
    int deviceBlockSize = 0;
    int deviceLatencySamples = 0;
    std::uint64_t pushedFrames = 0;
    std::uint64_t underrunFrames = 0;
    std::uint64_t overrunFrames = 0;
    std::uint64_t resyncCount = 0;
};

class AuxOutputDeviceSink final : public juce::AudioIODeviceCallback
{
public:
    static constexpr int maximumAssignedOutputChannels = 64;

    AuxOutputDeviceSink();
    ~AuxOutputDeviceSink() override;

    bool initialise (juce::String& error,
                     const juce::String& savedDeviceStateXml = {},
                     bool shouldOpenSavedDevice = false);
    juce::AudioDeviceManager& getDeviceManager() noexcept;
    const juce::AudioDeviceManager& getDeviceManager() const noexcept;
    juce::String serialiseDeviceState() const;
    bool serviceDeviceRecovery (double nowMs, bool mayReopen, bool force);
    bool hasDeviceRecoveryTarget() const noexcept { return deviceRecovery.hasConnectionIntent(); }
    bool isDeviceRecoveryReady() const noexcept { return deviceRecovery.isAudioAllowed(); }
    juce::String getDeviceRecoveryStatus() const { return virtualAvrEndpoint.load()?"Virtual AVR is input only; auxiliary output muted.":deviceRecovery.getStatus(); }

    void setEnabled (bool shouldEnable) noexcept;
    bool isEnabled() const noexcept;
    // The last configured width remains stable while a device is temporarily
    // disconnected, so later output-device channel assignments do not shift.
    int getAssignedOutputChannelCount() const noexcept;
    bool syncDeviceTiming (double sampleRate, int bufferSize, juce::String& error);

    // The primary producer must be paused by the caller while this changes ring
    // storage. This method also pauses this sink's independent device callback.
    // ringAccessLock additionally protects against an independently restarted
    // aux device lifecycle racing the primary producer.
    void prepareForPrimaryDevice (double sampleRate, int maximumBlockSize, int channelCount);
    // Safe to call from the primary device lifecycle. This pauses the separate
    // aux callback before resetting its producer/consumer timeline.
    void reset();
    // Control path with primary producer paused. Reprimes against the next
    // timestamped source block; it never replays a previous clock generation.
    void setCommonPresentationFrames (int frames, std::uint64_t expectedTimingRevision,
                                      bool resetPrimaryHistory = true);
    struct TimingSnapshot { int block, latency; std::uint64_t revision; };
    TimingSnapshot getTimingSnapshot(); // control path; coherent across device restart
    int getNegotiatedBlockSize() const noexcept { return deviceBlockSize.load(); }
    int getReportedOutputLatencySamples() const noexcept { return deviceLatencySamples.load(); }
    std::uint64_t getTimingRevision() const noexcept { return timingRevision.load(); }
    void pushFromOutputSlice (const juce::AudioBuffer<float>& sourceBuffer,
                              int sourceChannelOffset,
                              int numOutputChannels,
                              int numSamples, double primaryCallbackMs, bool newSourceEpoch = false) noexcept;

    AuxOutputDeviceDiagnostics getDiagnostics() const;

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
    friend struct AuxOutputDeviceSinkTestAccess;

    class ScopedRealtimeRingAccess
    {
    public:
        explicit ScopedRealtimeRingAccess (AuxOutputDeviceSink&) noexcept;
        ~ScopedRealtimeRingAccess();
        bool isAcquired() const noexcept { return acquired; }
    private:
        AuxOutputDeviceSink& owner;
        bool acquired = false;
    };

    class ScopedRingMutation
    {
    public:
        explicit ScopedRingMutation (AuxOutputDeviceSink&) noexcept;
        ~ScopedRingMutation();
    private:
        AuxOutputDeviceSink& owner;
    };

    // Lifecycle callers serialize with this lock, publish mutation intent, and
    // wait outside realtime callbacks until current producer/consumer access
    // drains. Normal SPSC producer and consumer callbacks never exclude each
    // other and never wait.
    bool tryEnterRealtimeRingAccess() noexcept;
    void leaveRealtimeRingAccess() noexcept;
    void beginRingMutation() noexcept;
    void endRingMutation() noexcept;
    void ensureRingCapacity (int channelCount, double sampleRate);
    void renderAtTime (float* const* outputs, int channels, int samples, double callbackMs) noexcept;
    void resetRing() noexcept;
    float readInterpolatedSample (int channel, double framePosition) const noexcept;
    bool ratesMatch() const noexcept;

    static constexpr double ringHistorySeconds = 1.0;
    static constexpr int minimumRingCapacityFrames = 1 << 14;
    juce::AudioDeviceManager deviceManager;
    AudioDeviceRecovery deviceRecovery { deviceManager };
    std::atomic<int> confirmedOutputChannels { 0 };
    juce::SpinLock ringAccessLock;
    std::atomic<bool> ringMutationInProgress { false };
    std::atomic<int> activeRingCallbacks { 0 };
    std::vector<std::vector<float>> ring;
    int ringCapacityFrames = 0;
    std::uint64_t ringMask = 0;
    std::atomic<bool> enabled { false };
    std::atomic<bool> changingTiming { false };
    bool servicingRecovery = false; // Message-thread driver calls can re-enter removal.
    std::atomic<bool> running { false };
    std::atomic<bool> virtualAvrEndpoint { false };
    std::atomic<double> primarySampleRate { 0.0 };
    std::atomic<double> deviceSampleRate { 0.0 };
    std::atomic<int> primaryChannelCount { 0 };
    std::atomic<int> deviceChannelCount { 0 };
    std::atomic<int> latestSourceChannelOffset { 0 };
    std::atomic<int> latestSourceChannelCount { 0 };
    std::atomic<std::uint64_t> writeFrameIndex { 0 };
    std::atomic<double> readFramePositionForWriter { 0.0 };
    std::atomic<bool> readNeedsReprime { true };
    std::atomic<std::uint64_t> pushedFrameCount { 0 };
    std::atomic<std::uint64_t> underrunFrameCount { 0 };
    std::atomic<std::uint64_t> overrunFrameCount { 0 };
    std::atomic<std::uint64_t> resyncCounter { 0 };
    std::atomic<double> latestBufferFillMs { 0.0 };
    std::atomic<double> latestReadRatio { 1.0 };
    std::atomic<int> deviceBlockSize { 0 }, deviceLatencySamples { 0 }, commonPresentationFrames { 0 };
    std::atomic<std::uint64_t> timingRevision { 0 }, anchorSequence { 0 };
    std::atomic<double> anchorFrame { 0.0 }, anchorCallbackMs { 0.0 }, anchorEpochFloor { 0.0 };
    std::atomic<std::uint64_t> appliedTimingRevision { 0 };
    double producerEpochFloor = 0.0;
    bool producerDroppedBlock = false;
    double consumerEpochFloor = -1.0, previousConsumerMs = 0.0;
    int previousConsumerSamples = 0;
    bool haveConsumerAnchor = false;
    double consumerAnchorFrame = 0.0, consumerAnchorMs = 0.0, consumerAnchorEpoch = 0.0;
    std::atomic<double> latestAlignmentErrorMs { 0.0 };
    OutputTransportClockFollower clockFollower;
    double readFramePosition = 0.0;
    double lastReadRatio = 1.0;
};
} // namespace xtc
