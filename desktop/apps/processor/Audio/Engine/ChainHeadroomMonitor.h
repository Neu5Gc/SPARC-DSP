#pragma once
#include "RuntimePeakMonitor.h"
#include <array>
namespace xtc
{
struct ChainHeadroomSnapshot
{
    RuntimePeakSnapshot peak;
    // All stages share one configuration/reset epoch. Internal float peaks
    // above 0 dBFS are diagnostic; finalPeak is before the output sample guard.
    std::array<RuntimePeakSnapshot,10> stages;
    RuntimePeakSnapshot finalPeak;
    int limitingStage=0;
    std::uint64_t epoch=0;
};
class ChainHeadroomMonitor
{
public:
    static constexpr int count=10;
    static const char* name(int stage) noexcept
    {
        constexpr const char* names[]{"Source volume","Scene mapping","Renderer / field","Renderer transfer","Headphone correction","Speaker XTC","Endpoint publication","Output EQ / delay","Output FIR","TR / final output"};
        return names[std::clamp(stage,0,count-1)];
    }
    void reset() noexcept {resetRequested.store(true);}
    void publish(const std::array<RuntimePeakBlock,count>& stages,
        const std::array<std::uintptr_t,5>& key,bool valid,double seconds,std::uint32_t now) noexcept
    {
        sequence.fetch_add(1,std::memory_order_acq_rel);
        const bool requested=resetRequested.exchange(false);
        if(key!=previousKey||requested||!valid)
        {
            previousKey=key;maximum=0;limiting=0;++epoch;monitor.requestReset();
            for(auto& stage:stageMonitors)stage.requestReset();
        }
        RuntimePeakBlock block;
        for(int i=0;valid&&i<count;++i)
        {
            const auto& s=stages[(size_t)i];block.peak=std::max(block.peak,s.peak);
            block.nonFiniteSamples+=s.nonFiniteSamples;
            if(s.peak>maximum){maximum=s.peak;limiting=i;}
            stageMonitors[(size_t)i].publish(s,seconds,now);
        }
        if(valid)monitor.publish(block,seconds,now);
        available.store(valid);shownStage.store(limiting);shownEpoch.store(epoch);
        sequence.fetch_add(1,std::memory_order_release);
    }
    ChainHeadroomSnapshot snapshot() const noexcept
    {
        ChainHeadroomSnapshot result;
        const auto before=sequence.load(std::memory_order_acquire);
        if((before&1)||!available.load()||resetRequested.load())return result;
        result.peak=monitor.snapshot();result.limitingStage=shownStage.load();result.epoch=shownEpoch.load();
        for(size_t i=0;i<result.stages.size();++i)result.stages[i]=stageMonitors[i].snapshot();
        result.finalPeak=result.stages.back();
        if(before!=sequence.load(std::memory_order_acquire))return {};
        return result;
    }
private:
    RuntimePeakMonitor monitor;
    std::array<RuntimePeakMonitor,count> stageMonitors;
    std::array<std::uintptr_t,5> previousKey{};
    float maximum=0;
    int limiting=0;
    std::uint64_t epoch=0;
    std::atomic<bool> resetRequested{false},available{false};
    std::atomic<int> shownStage{0};
    std::atomic<std::uint64_t> sequence{0},shownEpoch{0};
};
}
