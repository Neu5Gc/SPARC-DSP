// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "WasapiLoopbackCapture.h"

#if JUCE_MAC
#include <CoreAudio/CoreAudio.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>

namespace xtc::capture_tap
{
constexpr int lanes = WasapiLoopbackCapture::maximumCapturedChannels;
struct Block
{
    std::array<const float*, lanes> data{};
    std::array<int, lanes> stride{};
    int channels = 0, frames = 0;
};

struct Health
{
    bool active, alive, sameSource, formatValid;
    double aggregateRate, expectedRate;
    double selectedRate = 0;
};

inline int tapCount(AudioObjectID self, bool global, int streams) noexcept
{
    if (self == kAudioObjectUnknown) return 0;
    return global ? 1 : std::clamp(streams, 0, lanes);
}

inline bool healthy(Health h) noexcept
{
    return h.active && h.alive && h.sameSource && h.formatValid && h.expectedRate > 0
        && std::abs(h.aggregateRate - h.expectedRate) < 1.
        && (h.selectedRate == 0 || std::abs(h.selectedRate - h.expectedRate) < 1.);
}

inline bool accepted(const AudioStreamBasicDescription& f, double rate) noexcept
{
    const auto width = f.mChannelsPerFrame;
    const auto flags = f.mFormatFlags;
    const auto bytes = (flags & kAudioFormatFlagIsNonInterleaved) ? sizeof(float) : sizeof(float) * width;
    return f.mFormatID == kAudioFormatLinearPCM && (flags & kAudioFormatFlagIsFloat)
        && (flags & kAudioFormatFlagIsBigEndian) == kAudioFormatFlagsNativeEndian
        && !(flags & kAudioFormatFlagIsSignedInteger)
        && width > 0 && width <= 256 && f.mBitsPerChannel == 32
        && f.mFramesPerPacket == 1 && f.mBytesPerFrame == bytes && f.mBytesPerPacket == bytes
        && rate > 0 && std::abs(f.mSampleRate - rate) < 1.;
}

// Buffers may each carry a different number of interleaved lanes.
inline Block map(const AudioBufferList& input, int expected) noexcept
{
    Block b;
    if (expected < 1 || input.mNumberBuffers > 256) return {};
    int total = 0;
    for (UInt32 i = 0; i < input.mNumberBuffers; ++i)
    {
        const auto& buf = input.mBuffers[i];
        const auto width = buf.mNumberChannels;
        if (!buf.mData || reinterpret_cast<std::uintptr_t>(buf.mData) % alignof(float)
            || width == 0 || width > 256) return {};
        const auto bytes = sizeof(float) * width;
        const auto frames = buf.mDataByteSize / bytes;
        if (buf.mDataByteSize % bytes || frames == 0 || frames > 65536
            || (i != 0 && b.frames != (int) frames)) return {};
        b.frames = (int) frames;
        for (UInt32 ch = 0; ch < width && b.channels < lanes; ++ch)
        {
            b.data[(size_t)b.channels] = static_cast<const float*>(buf.mData) + ch;
            b.stride[(size_t)b.channels++] = (int) width;
        }
        total += (int) width;
    }
    return total == expected ? b : Block{};
}

// Only the control worker waits. A retired IO block can never enter a later session.
class Gate
{
public:
    bool enter() noexcept
    {
        unsigned idle = 0;
        return state.compare_exchange_strong(idle, busy, std::memory_order_acquire);
    }
    void leave() noexcept { state.fetch_and(~busy, std::memory_order_release); }
    void close() noexcept { state.fetch_or(closed, std::memory_order_acq_rel); }
    bool drained() const noexcept { return state.load(std::memory_order_acquire) == closed; }
private:
    static constexpr unsigned busy = 1, closed = 2;
    std::atomic<unsigned> state{0};
};
}
#endif
