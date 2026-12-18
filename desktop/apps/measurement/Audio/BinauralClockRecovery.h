#pragma once
#include "Measurements/AcousticTimingAnalysis.h"
#include <algorithm>

namespace xtc::measurements
{
struct BinauralClockExcitation
{
    AcousticTimingSequence timing;
    std::vector<float> playback;
    juce::String error;
    explicit operator bool()const noexcept{return error.isEmpty()&&timing.valid&&!playback.empty();}
};

inline BinauralClockExcitation prepareIndependentBinauralSweep (
    const BrirMeasurementProcessor::PreparedSweep& target)
{
    BinauralClockExcitation result;
    result.timing=prepareAcousticTimingSequence(target.definition.sampleRate,target);
    if(!result.timing.valid){result.error=result.timing.error;return result;}
    result.playback.assign((size_t)result.timing.schedule.totalCaptureSamples,0.f);
    const auto add=[&](const std::vector<float>& signal,int start)
    {
        if(start<0||(size_t)start+signal.size()>result.playback.size())return false;
        std::copy(signal.begin(),signal.end(),result.playback.begin()+start);return true;
    };
    if(!add(result.timing.markerSweep.playbackSignal,result.timing.schedule.preMarkerStartSample)
        ||!add(target.playbackSignal,result.timing.schedule.targetStartSample)
        ||!add(result.timing.markerSweep.playbackSignal,result.timing.schedule.postMarkerStartSample))
        result.error="Independent binaural marker/target playback timeline is invalid.";
    return result;
}

struct BinauralClockRecovery
{
    std::array<std::vector<float>,2> targets;
    AcousticTimingResult timing;
    juce::String error;
    explicit operator bool()const noexcept{return error.isEmpty()&&!targets[0].empty()&&targets[0].size()==targets[1].size();}
};

inline BinauralClockRecovery recoverIndependentBinauralSweep (
    const std::array<std::vector<float>,2>& native,int ipsilateral,
    const BrirMeasurementProcessor::PreparedSweep& target,const AcousticTimingSequence& sequence)
{
    BinauralClockRecovery result;
    if(!sequence.valid||ipsilateral<0||ipsilateral>1||native[0].empty()||native[0].size()!=native[1].size())
    {result.error="Independent binaural capture requires two complete, synchronous ADC channels and a marker timeline.";return result;}
    auto solved=recoverIndependentAcousticTiming(native[(size_t)ipsilateral],sequence.markerSweep,target,sequence.schedule);
    if(!solved){result.error="Independent binaural clock recovery failed: "+solved.error;return result;}
    if(solved.timing.status!=AcousticTimingStatus::valid)
    {result.error="Independent binaural capture has no validated direct-arrival timing.";return result;}
    // Both ears share ONE ADC clock and ONE affine map. Never independently
    // align ear arrivals: their signed physical ITD must survive deconvolution.
    auto companion=applyIndependentClockToCompanion(native[(size_t)(1-ipsilateral)],solved);
    if(companion.empty()){result.error="Independent binaural companion channel does not match the solved capture clock.";return result;}
    result.targets[(size_t)ipsilateral]=extractAcousticTimingTargetRecording(solved.recording,solved.schedule);
    result.targets[(size_t)(1-ipsilateral)]=extractAcousticTimingTargetRecording(companion,solved.schedule);
    result.timing=solved.timing;
    if(result.targets[0].empty()||result.targets[0].size()!=result.targets[1].size())
        result.error="Independent binaural target extraction returned incomplete paired input.";
    return result;
}
}
