#pragma once
#include "JuceIncludes.h"
#include "Audio/VirtualAvr/SceneFrames.h"

namespace xtc
{
// Programme trim after decode, before the common input gain. PCM never consumes
// this gain. Keep its ramp clock running across content changes without applying
// a fading Atmos offset to subsequent PCM. No allocation in process().
class AtmosProgrammeGain
{
public:
    void prepare(double rate) noexcept {gain.reset(rate,.020);gain.setCurrentAndTargetValue(1.f);}
    bool isSettled() const noexcept {return !gain.isSmoothing();}
    void process(juce::AudioBuffer<float>& pcm,const avr::Frame* frames,int samples,float target) noexcept
    {
        gain.setTargetValue(target);
        for(int n=0;n<samples;++n)
        {
            const float level=gain.getNextValue();
            if(!frames||!frames[n].objects||level==1.f)continue;
            for(int c=0;c<pcm.getNumChannels();++c)pcm.getWritePointer(c)[n]*=level;
        }
    }
private:
    juce::SmoothedValue<float,juce::ValueSmoothingTypes::Linear> gain{1.f};
};
}
