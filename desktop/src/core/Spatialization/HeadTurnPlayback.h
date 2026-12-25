#pragma once
#include "RetargetableBrirConvolver.h"
#include "SpatialConfiguration.h"
#include <algorithm>
#include <cmath>

namespace xtc::spatial
{
// Memory of one head-turn bank: every take of every port (LFE included) plus the
// convolver that keeps all of them ready. The importer, the preparation status, the
// design and the graph all decide with this formula.
struct HeadTurnBank
{
    int ports=0,poses=0,longest=1;
    std::size_t samples=0; // stored coefficients of all takes
};
inline constexpr std::size_t sceneMemoryLimit=192u*1024u*1024u;
inline constexpr int maximumSceneBlock=8192;
inline constexpr int shortestHeadTurnTaps=32768;
inline HeadTurnBank headTurnBank(const RetargetableBrirConvolver::Bank& bank)
{
    HeadTurnBank size{bank.sourceStates,bank.listenerStates};
    for(const auto& response:bank.responses)for(const auto& ear:response.ears)
    {size.longest=std::max(size.longest,(int)ear.size());size.samples+=ear.capacity();}
    return size;
}
inline std::size_t headTurnBytes(const HeadTurnBank& bank,int block=maximumSceneBlock)
{
    constexpr std::size_t objects=1024; // renderer object and angle table
    return RetargetableBrirConvolver::requirement(bank.ports,bank.ports,bank.poses,bank.longest).allocatedBytes
        +bank.samples*sizeof(float)+(std::size_t)(bank.ports+2)*(std::size_t)block*sizeof(float)+objects;
}
inline bool headTurnFits(const HeadTurnBank& bank,int block=maximumSceneBlock)
{
    return RetargetableBrirConvolver::requirement(bank.ports,bank.ports,bank.poses,bank.longest).maximumComplexMacsPerPartition
            <=RetargetableBrirConvolver::maximumComplexMacs
        &&headTurnBytes(bank,block)<=sceneMemoryLimit;
}
// The next allowed playback limit below this length. Zero when there is none left.
inline int shorterHeadTurnTaps(int longest)
{
    for(int taps=131072;taps>=shortestHeadTurnTaps;taps/=2)if(taps<longest)return taps;
    return 0;
}

struct HeadTurnLength
{
    int directions=0,poses=0;
    int original=0,played=0; // samples of a response before and after shortening; played 0: refused
    explicit operator bool()const noexcept{return poses>0;}
    static juce::String milliseconds(int samples){return juce::String(samples/48.0,1)+" ms";}
    juce::String text()const
    {
        if(!*this)return {};
        if(played>0)return juce::String::fromUTF8("재생 길이 ")+milliseconds(played)
            +(played<original?juce::String::fromUTF8(" · 자세 ")+juce::String(poses)+juce::String::fromUTF8("개와 방향 ")+juce::String(directions)
                +juce::String::fromUTF8("개가 메모리 한도를 넘어 ")+milliseconds(original)+juce::String::fromUTF8("에서 줄임"):juce::String());
        const int least=std::min(original,shortestHeadTurnTaps);
        int most=poses-1;
        while(most>1&&!headTurnFits({directions+1,most,least,2u*(std::size_t)(directions+1)*(std::size_t)most*(std::size_t)least}))--most;
        return juce::String(poses)+juce::String::fromUTF8("개 자세 × ")+juce::String(directions)+juce::String::fromUTF8("개 방향은 재생 길이를 ")
            +milliseconds(least)+juce::String::fromUTF8("로 줄여도 메모리 한도(192 MiB)를 넘습니다. ")
            +(most>1?juce::String::fromUTF8("자세를 ")+juce::String(most)+juce::String::fromUTF8("개 이하로 줄여 다시 연결하세요.")
                :juce::String::fromUTF8("방향이 더 적은 측정을 연결하세요."));
    }
};

// The LFE port is low-passed in the scene. Its response is longer by this filter.
inline int lfeCascadeSamples(double frequency)
{return std::clamp((int)std::ceil(240000/frequency),64,48000);}

// What the design will keep of responses with this many samples.
inline HeadTurnLength headTurnLength(int directions,int poses,int samples,double lfeLowpassHz=SceneSettings{}.lfeLowpassHz)
{
    HeadTurnLength result{directions,poses,samples,0};
    if(directions<1||poses<2||samples<1)return {};
    int lfe=samples+lfeCascadeSamples(lfeLowpassHz)-1;
    for(;;)
    {
        if(headTurnFits({directions+1,poses,lfe,2u*(std::size_t)poses*((std::size_t)directions*(std::size_t)samples+(std::size_t)lfe)}))
        {result.played=samples;return result;}
        const int taps=shorterHeadTurnTaps(lfe);
        if(taps==0)return result;
        lfe=taps;samples=std::min(samples,taps);
    }
}
inline HeadTurnLength headTurnLength(const SpatialConfiguration& c,int samples)
{
    int directions=0;
    for(const auto& entry:c.virtualBrirs)directions+=entry.stereoFile.isNotEmpty();
    // Stereo listening through virtual XTC keeps only the front pair of every take.
    return headTurnLength(c.stereoListening?std::min(directions,2):directions,(int)c.measuredYawPoses.size(),samples,c.scene.lfeLowpassHz);
}
}
