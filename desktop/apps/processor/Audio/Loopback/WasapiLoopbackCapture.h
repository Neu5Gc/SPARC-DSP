#pragma once

#include "JuceIncludes.h"
#include "Routing/RoutingModel.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <vector>

namespace xtc
{
enum class WasapiSourceKind { renderLoopback, physicalCapture, measurementCapture };

struct LoopbackCaptureDevice
{
    juce::String id;
    juce::String name;
    bool isDefault = false;
};

struct LoopbackCaptureDiagnostics
{
    bool supported = false;
    bool requested = false;
    bool running = false;
    juce::String deviceName;
    juce::String lastError;
    double sampleRate = 0.0;
    int sourceChannels = 0;
    double requestedTargetLatencyMs = 0.0;
    double effectiveTargetLatencyMs = 0.0;
    double outputCallbackMs = 0.0;
    double bufferFillMs = 0.0;
    double readRatio = 1.0;
    std::uint64_t capturedFrames = 0;
    std::uint64_t underrunFrames = 0;
    std::uint64_t underrunEvents = 0;
    std::uint64_t resyncCount = 0;
    bool priming = false;
    bool idle = false;
    bool selfProcessExcluded = false;
    std::array<float, 2> latestPeakAbs { 0.0f, 0.0f };
};

class WasapiLoopbackCapture final : private juce::Thread
{
public:
    static constexpr int maximumCapturedChannels = maximumProcessorInputChannels;

    WasapiLoopbackCapture();
    ~WasapiLoopbackCapture() override;

    static bool isSupported() noexcept;
    static std::vector<LoopbackCaptureDevice> enumerateDevices(WasapiSourceKind = WasapiSourceKind::renderLoopback);

    bool start (const juce::String& deviceId,
                double expectedSampleRate,
                double requestedLatencyMs,
                double effectiveLatencyMs,
                double outputCallbackMs,
                juce::String& error,
                WasapiSourceKind = WasapiSourceKind::renderLoopback);
    // Control/lifecycle only. start() requires the previous producer to have
    // stopped; it never joins while the consumer callback is paused.
    bool stop (int timeoutMs = 1500);

    void readInto (juce::AudioBuffer<float>& destination, int numSamples, bool measurementInProgress = false) noexcept;
    int getCapturedChannelCount() const noexcept;
    int getLastKnownCapturedChannelCount() const noexcept;
    std::uint32_t getFormatGeneration() const noexcept { return formatGeneration.load (std::memory_order_acquire); }
    LoopbackCaptureDiagnostics getDiagnostics() const;
    double bufferFillMs() const noexcept {return latestBufferFillMs.load(std::memory_order_acquire);}
    double targetLatencyMs() const noexcept
    {
        return juce::jmax (effectiveTargetLatencyMs.load (std::memory_order_acquire),
                           latestPlaybackTargetLatencyMs.load (std::memory_order_acquire));
    }
    // Lifetime continuity token, not a count of lost samples. Never reset on
    // start: an in-flight measurement must also detect a capture restart.
    std::uint64_t measurementDiscontinuityCount() const noexcept;
    // A running device alone is insufficient: require a fully rendered block
    // after priming. Signal silence is valid; absent/partial input is not.
    bool measurementStreamReady() const noexcept;

private:
    friend struct WasapiLoopbackCaptureTestAccess;
    friend struct CoreEngineTestAccess;
    // Inert outside the no-device lifecycle and ring interleaving tests.
    struct WorkerTestHooks
    {
        void (*run) (WasapiLoopbackCapture&, void*) = nullptr;
        void (*joining) (void*) = nullptr;
        void* context = nullptr;
        bool failStart = false;
        void (*beforeReadValidation) (WasapiLoopbackCapture&, void*) = nullptr;
    };
    WorkerTestHooks* workerTestHooks = nullptr;
    void run() override;
    void resetRing() noexcept;
    void readNativeMeasurement (juce::AudioBuffer<float>& destination, int numSamples, bool capturing) noexcept;
    void noteMeasurementPacket (std::uint64_t position, unsigned frames, bool positionValid,
                                bool discontinuity) noexcept;
    void requestReadReprime() noexcept;
    void recordUnderrun (int missingFrames) noexcept;
    void recordMeasurementDiscontinuity() noexcept;
    void recordCaptureDiscontinuity() noexcept;
    void writeFrame (const std::array<float, maximumCapturedChannels>& samples,
                     int channelCount) noexcept;
    void pushExternalAudioBlock (const float* const* channelData,
                                 int numChannels,
                                 int numFrames,
                                 bool interleaved,
                                 const float* interleavedData,
                                 const int* strides = nullptr) noexcept;
    float readInterpolatedSample (int channel, double position) noexcept;
    void setLastError (const juce::String& error);
    juce::String getLastError() const;

    static constexpr int ringCapacityFrames = 1 << 18;
    static constexpr int ringMask = ringCapacityFrames - 1;

    std::array<std::vector<float>, maximumCapturedChannels> ring;
    std::atomic<std::uint64_t> writeFrameIndex { 0 };
    // Producer-published packet geometry; playback must retain a full packet
    // interval when the driver's delivery quantum exceeds the latency target.
    std::atomic<unsigned> maximumPlaybackPacketFrames { 0 };
    // In measurement mode the producer never overwrites frames still owned by
    // the consumer, even if an output callback is suspended mid-copy.
    std::atomic<std::uint64_t> nativeReadFrame { 0 };
    std::uint64_t nextPacketPosition = 0;
    bool packetPositionKnown = false;
    std::atomic<std::uint64_t> lastReadObservedWriteFrameIndex { 0 };
    std::atomic<std::uint64_t> reprimeAfterWriteFrameIndex { 0 };
    std::atomic<bool> readNeedsReprime { true };
    double readPositionFrames = 0.0;
    double lastReadRatio = 1.0;
    int recoveryFadeSamples = 0;

    juce::String requestedDeviceId;
    std::atomic<WasapiSourceKind> requestedKind { WasapiSourceKind::renderLoopback };
    double requestedSampleRate = 0.0;
    std::atomic<double> requestedTargetLatencyMs { 40.0 };
    std::atomic<double> effectiveTargetLatencyMs { 40.0 };
    std::atomic<double> requestedOutputCallbackMs { 0.0 };

    mutable juce::CriticalSection diagnosticsLock;
    juce::String currentDeviceName;
    juce::String lastErrorMessage;
    std::atomic<bool> requested { false };
    // Odd while live. Publish availability and a new generation together so
    // a stop/restart at the same channel count still invalidates a restore.
    std::atomic<std::uint32_t> formatGeneration { 0 };
    bool captureRunning() const noexcept { return (getFormatGeneration() & 1u) != 0u; }
    void setCaptureRunning (bool) noexcept;
    std::atomic<double> runningSampleRate { 0.0 };
    std::atomic<int> sourceChannelCount { 0 };
    std::atomic<int> lastKnownSourceChannelCount { 0 };
    std::atomic<std::uint64_t> capturedFrameCount { 0 };
    std::atomic<std::uint64_t> underrunFrameCount { 0 };
    std::atomic<std::uint64_t> underrunEventCount { 0 };
    std::atomic<std::uint64_t> resyncCounter { 0 };
    std::atomic<bool> priming { false };
    std::atomic<bool> idle { false };
    std::atomic<bool> selfProcessExcluded { false };
    std::atomic<float> latestPeakLeft { 0.0f };
    std::atomic<float> latestPeakRight { 0.0f };
    float externalPeakLeft = 0.0f;
    float externalPeakRight = 0.0f;
    std::atomic<double> latestBufferFillMs { 0.0 };
    std::atomic<double> latestPlaybackTargetLatencyMs { 0.0 };
    std::atomic<double> latestReadRatio { 1.0 };
    std::atomic<std::uint64_t> measurementDiscontinuities { 0 };
    std::atomic<bool> measurementReadReady { false };
    std::atomic<std::uint64_t> measurementReadyContinuity { 0 };
    std::atomic<std::uint64_t> measurementValidFromFrame { 0 };
};
} // namespace xtc
