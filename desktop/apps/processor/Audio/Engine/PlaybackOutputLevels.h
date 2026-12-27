#pragma once
#include "JuceIncludes.h"
#include <array>
#include <atomic>

namespace xtc
{
// Reuses prepared callback storage. Profiles control32 logical lanes, but a
// media hold must also silence every wider legacy/aux hardware lane. Those
// unsupported lanes keep their existing behavior when playback is not held.
inline void applyPlaybackOutputLevels(juce::AudioBuffer<float>& block,int samples,
    const std::array<std::atomic<float>,32>& targets,std::array<float,32>& current,bool held) noexcept
{
    const int controlled=std::min(block.getNumChannels(),(int)current.size());
    for(int channel=0;channel<controlled;++channel)
    {
        const float target=held?0.f:targets[(size_t)channel].load(std::memory_order_acquire);
        // A hard mute must not leak the previous block through a fade.
        if (!held && target==0.f) block.clear(channel,0,samples);
        else block.applyGainRamp(channel,0,samples,current[(size_t)channel],target);
        current[(size_t)channel]=target;
    }
    if(held)for(int channel=controlled;channel<block.getNumChannels();++channel)
        block.clear(channel,0,samples);
}
}
