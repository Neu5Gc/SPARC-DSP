// SPDX-License-Identifier: AGPL-3.0-only
#pragma once

#include "RuntimePeakMonitor.h"
#include "Routing/RoutingModel.h"
#include <array>

namespace xtc
{
// Single writer: the audio callback, or a lifecycle owner with callbacks
// paused. A slot number alone cannot identify an input (PCM FL vs MAT LFE).
class InputPeakBank
{
public:
    // A held or synthetic block has no programme meters. Retire the envelope
    // once, including when the next source happens to have the same width.
    void clear() noexcept
    {
        if (width.load (std::memory_order_relaxed) == 0) return;
        width.store (0, std::memory_order_release);
        epoch.store (0, std::memory_order_release);
        // If a UI reader sees any of the next segment's relaxed peak
        // stores, its final epoch check must also see this retirement.
        std::atomic_thread_fence (std::memory_order_release);
        for (auto& monitor : monitors) monitor.requestReset();
    }

    void publish (const float* const* data, int channels, int samples,
                  double seconds, std::uint32_t now, std::uint64_t receiverEpoch) noexcept
    {
        const int count = juce::jlimit (0, maximumProcessorInputChannels, channels);
        if (count != width.load (std::memory_order_relaxed)
            || receiverEpoch != epoch.load (std::memory_order_relaxed))
            clear();

        for (int channel = 0; channel < count; ++channel)
        {
            RuntimePeakBlock block;
            if (data && data[channel])
                for (int sample = 0; sample < samples; ++sample) block.observe (data[channel][sample]);
            monitors[(size_t) channel].publish (block, seconds, now);
        }
        epoch.store (receiverEpoch, std::memory_order_release);
        width.store (count, std::memory_order_release);
    }

    RuntimePeakSnapshot snapshot (int channel) const noexcept
    {
        if (! juce::isPositiveAndBelow (channel, width.load (std::memory_order_acquire))) return {};
        return monitors[(size_t) channel].snapshot();
    }

    // Zero is reserved for local sources and unprimed receiver blocks.
    bool matchesReceiver (std::uint64_t source) const noexcept
    {
        std::atomic_thread_fence (std::memory_order_acquire);
        return source != 0 && epoch.load (std::memory_order_acquire) == source;
    }

private:
    std::array<RuntimePeakMonitor, maximumProcessorInputChannels> monitors;
    std::atomic<int> width { 0 };
    std::atomic<std::uint64_t> epoch { 0 };
};
}
