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
        result.error=juce::String::fromUTF8 ("표식 신호를 넣은 측정음을 만들지 못했습니다.");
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
    {result.error=juce::String::fromUTF8 ("양 귀 녹음이 불완전합니다. 마이크 연결을 확인하고 다시 측정하세요.");return result;}
    auto solved=recoverIndependentAcousticTiming(native[(size_t)ipsilateral],sequence.markerSweep,target,sequence.schedule);
    if(!solved){result.error=juce::String::fromUTF8 ("표식 신호로 시간 차이를 보정하지 못했습니다. 마이크 연결과 레벨을 확인하고 다시 측정하세요. 원인: ")+solved.error;return result;}
    if(solved.timing.status!=AcousticTimingStatus::valid)
    {result.error=juce::String::fromUTF8 ("직접음의 도착 시간을 확인하지 못했습니다. 마이크 연결과 레벨을 확인하고 다시 측정하세요.");return result;}
    // Both ears share ONE ADC clock and ONE affine map. Never independently
    // align ear arrivals: their signed physical ITD must survive deconvolution.
    auto companion=applyIndependentClockToCompanion(native[(size_t)(1-ipsilateral)],solved);
    if(companion.empty()){result.error=juce::String::fromUTF8 ("반대쪽 귀 녹음의 시간을 맞추지 못했습니다. 다시 측정하세요.");return result;}
    result.targets[(size_t)ipsilateral]=extractAcousticTimingTargetRecording(solved.recording,solved.schedule);
    result.targets[(size_t)(1-ipsilateral)]=extractAcousticTimingTargetRecording(companion,solved.schedule);
    result.timing=solved.timing;
    if(result.targets[0].empty()||result.targets[0].size()!=result.targets[1].size())
        result.error=juce::String::fromUTF8 ("양 귀 녹음이 불완전합니다. 마이크 연결을 확인하고 다시 측정하세요.");
    return result;
}
}
