#pragma once
#include "JuceIncludes.h"
#include <atomic>
#include <cstdint>
#include <cmath>
#include <limits>

namespace xtc
{
// One callback's final logical outputs, after all DSP and before output protection.
struct RuntimePeakBlock
{
    float peak = 0.0f;
    std::uint64_t clippedSamples = 0, protectedSamples = 0, nonFiniteSamples = 0;
    void observe (float value, float protectionThreshold = std::numeric_limits<float>::infinity()) noexcept
    {
        if (! std::isfinite (value))
        {
            ++nonFiniteSamples;
            if (std::isfinite (protectionThreshold)) ++protectedSamples;
            return;
        }
        const auto magnitude = std::abs (value);
        peak = juce::jmax (peak, magnitude);
        if (magnitude >= 1.0f) ++clippedSamples;
        if (magnitude > protectionThreshold) ++protectedSamples;
    }
};

struct RuntimePeakSnapshot
{
    float peakDb = -160.0f, maximumDb = -160.0f;
    std::uint64_t clippedSamples = 0, protectedSamples = 0, nonFiniteSamples = 0;
    std::uint32_t updatedMs = 0, lastClipMs = 0;
    bool hasData = false;
};

// One audio writer. UI reads atomics; reset is consumed at a block boundary.
// No callback allocation, lock, retry loop, or UI polling dependency. History
// survives hidden pages and device stops; only explicit Reset clears it.
class RuntimePeakMonitor
{
public:
    void publish (const RuntimePeakBlock& block, double blockSeconds, std::uint32_t nowMs) noexcept
    {
        if (resetRequested.exchange (false, std::memory_order_acq_rel))
        {
            maximum = envelope = -160.0f;
            clips = protectedCount = invalids = 0;
            lastClip = 0;
        }
        // After a stopped/disconnected stream, the first new block owns the live
        // level. Do not replay the old envelope; session history remains latched.
        if (published && static_cast<std::uint32_t> (nowMs - lastPublish) >= 500)
            envelope = -160.0f;
        lastPublish = nowMs;
        published = true;
        const auto db = juce::Decibels::gainToDecibels (block.peak, -160.0f);
        maximum = juce::jmax (maximum, db);
        // Instant attack and 36 dB/s release keep the bar live. Session maximum
        // and overload history are independent; neither can hold this envelope.
        envelope = juce::jmax (db, envelope - (float) (36.0 * blockSeconds));
        clips += block.clippedSamples;
        protectedCount += block.protectedSamples;
        invalids += block.nonFiniteSamples;
        if (block.clippedSamples != 0 || block.nonFiniteSamples != 0) lastClip = nowMs;
        shownPeak.store (envelope, std::memory_order_relaxed);
        shownMaximum.store (maximum, std::memory_order_relaxed);
        shownClips.store (clips, std::memory_order_relaxed);
        shownProtected.store (protectedCount, std::memory_order_relaxed);
        shownInvalids.store (invalids, std::memory_order_relaxed);
        shownLastClip.store (lastClip, std::memory_order_relaxed);
        shownUpdated.store (nowMs, std::memory_order_relaxed);
        hasData.store (true, std::memory_order_release);
    }
    RuntimePeakSnapshot snapshot() const noexcept
    {
        if (resetRequested.load (std::memory_order_acquire)) return {};
        RuntimePeakSnapshot result;
        result.hasData = hasData.load (std::memory_order_acquire);
        result.peakDb = shownPeak.load (std::memory_order_relaxed);
        result.maximumDb = shownMaximum.load (std::memory_order_relaxed);
        result.clippedSamples = shownClips.load (std::memory_order_relaxed);
        result.protectedSamples = shownProtected.load (std::memory_order_relaxed);
        result.nonFiniteSamples = shownInvalids.load (std::memory_order_relaxed);
        result.updatedMs = shownUpdated.load (std::memory_order_relaxed);
        result.lastClipMs = shownLastClip.load (std::memory_order_relaxed);
        return result;
    }
    void requestReset() noexcept { resetRequested.store (true, std::memory_order_release); }
private:
    static_assert (std::atomic<float>::is_always_lock_free && std::atomic<std::uint64_t>::is_always_lock_free);
    float maximum = -160.0f, envelope = -160.0f;
    std::uint64_t clips = 0, protectedCount = 0, invalids = 0;
    std::uint32_t lastClip = 0, lastPublish = 0;
    bool published = false;
    std::atomic<bool> resetRequested { false }, hasData { false };
    std::atomic<float> shownPeak { -160.0f }, shownMaximum { -160.0f };
    std::atomic<std::uint64_t> shownClips { 0 }, shownProtected { 0 }, shownInvalids { 0 };
    std::atomic<std::uint32_t> shownLastClip { 0 }, shownUpdated { 0 };
};
}
