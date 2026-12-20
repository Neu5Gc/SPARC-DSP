#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <string_view>

namespace xtc
{
// All values are negotiated device frames at the common sample rate. Device
// latency is the driver's estimate, not an acoustically measured DAC latency.
struct OutputTransportTiming
{
    // A control-path snapshot of the delay line which actually feeds the
    // primary device. An auxiliary device can restart (new revision) without
    // changing any of these values. Its ring must be rearmed in that case,
    // but flushing the primary delay line would create avoidable silence.
    struct InstalledShape
    {
        int presentationFrames = 0;
        int primaryDelayFrames = 0;
        int primaryChannels = 0;
        std::uint64_t timingSignature = 0;
    };

    enum class PrimaryTransition : std::uint8_t
    {
        preserveHistory,
        resetForLifecycle,
        resetForChannelWidth,
        resetForDelayChange
    };

    struct TransitionDecision
    {
        PrimaryTransition primary = PrimaryTransition::preserveHistory;
        bool publishAuxiliaryTiming = false;
        bool presentationChanged = false;

        constexpr bool resetPrimaryHistory() const noexcept
        { return primary != PrimaryTransition::preserveHistory; }
    };

    static constexpr TransitionDecision classifyTransition (
        InstalledShape installed, InstalledShape requested,
        bool primaryLifecycleReset = false) noexcept
    {
        const auto primary = primaryLifecycleReset
            ? PrimaryTransition::resetForLifecycle
            : installed.primaryChannels != requested.primaryChannels
                ? PrimaryTransition::resetForChannelWidth
                : installed.primaryDelayFrames != requested.primaryDelayFrames
                    ? PrimaryTransition::resetForDelayChange
                    : PrimaryTransition::preserveHistory;
        const bool presentationChanged = installed.presentationFrames != requested.presentationFrames;
        // A new aux revision needs publication even when the common delay is
        // unchanged. It does not, by itself, invalidate primary audio history.
        return { primary,
                 primary != PrimaryTransition::preserveHistory
                     || presentationChanged
                     || installed.timingSignature != requested.timingSignature,
                 presentationChanged };
    }

    static bool measurementMatches (std::string_view captured, std::string_view current) noexcept
    {
        constexpr std::string_view policy = "transport:common-clock-v1";
        return (captured.find (policy) == std::string_view::npos && current.find (policy) == std::string_view::npos)
            || captured == current;
    }

    static int commonPresentationFrames (int largestBlock, int largestDeviceLatency) noexcept
    { return 2 * std::max (1, largestBlock) + std::max (0, largestDeviceLatency); }

    // Per-device floor for diagnosing excess headroom in the current policy.
    // max(2*block + latency) over all devices can be lower than combining the
    // independently largest block and largest latency from different devices.
    static int devicePresentationFloor (int block, int deviceLatency) noexcept
    { return 2 * std::max (1, block) + std::max (0, deviceLatency); }

    static double readPosition (double firstFrame, double producerCallbackMs,
                                double consumerCallbackMs, double sampleRate,
                                int consumerLatency, int presentationFrames) noexcept
    {
        const auto projected = (consumerCallbackMs - producerCallbackMs) * sampleRate * 0.001;
        const auto position = firstFrame + projected + consumerLatency - presentationFrames;
        // Timestamp subtraction can put an exact integer phase just below its
        // boundary, especially when the first coherent anchor arrives late.
        // Canonicalise only roundoff-sized errors in this analytical position;
        // released ownership and epoch floors remain exact in the consumer.
        const auto roundoff = 4.0 * std::numeric_limits<double>::epsilon()
            * (std::abs(firstFrame) + std::abs(projected) + std::abs((double) consumerLatency)
               + std::abs((double) presentationFrames)
               + (std::abs(consumerCallbackMs) + std::abs(producerCallbackMs)) * std::abs(sampleRate) * 0.001);
        if (std::isfinite(position) && std::isfinite(roundoff))
        {
            const auto integer = std::round(position);
            if (std::abs(position - integer) <= std::min(roundoff, 1.0 / 1024.0))
                return integer;
        }
        return position;
    }
};

// A bounded clock follower. Phase is referenced to timestamped source frames,
// rather than queue depth (which varies with callback phase and block size).
class OutputTransportClockFollower
{
public:
    void reset() noexcept { frequency = 0.0; filteredError = 0.0; }
    double update (double errorFrames, double sampleRate, int blockSize) noexcept
    {
        constexpr double limit = 0.0015;
        const double dt = blockSize / sampleRate;
        const double smoothing = 1.0 - std::exp (-dt / 0.1);
        filteredError += smoothing * (errorFrames - filteredError);
        frequency = std::clamp (frequency + filteredError / sampleRate * dt, -limit, limit);
        return 1.0 + std::clamp (filteredError / sampleRate * 2.0 + frequency, -limit, limit);
    }
private:
    double frequency = 0.0, filteredError = 0.0;
};
} // namespace xtc
