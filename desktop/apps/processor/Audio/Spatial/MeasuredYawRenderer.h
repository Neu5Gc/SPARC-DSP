#pragma once
#include "Spatialization/RetargetableBrirConvolver.h"
#include <algorithm>
#include <atomic>
#include <cmath>

namespace xtc::spatial
{
// Every state is a complete two-output transfer. The input ports are fixed
// in room coordinates and retain their order across all measured rotations.
struct MeasuredYawDesign
{
    RetargetableBrirConvolver::Bank bank;
    std::vector<double> yawDegrees;
    int neutral=0;
};

class MeasuredYawRenderer
{
public:
    bool prepare(const MeasuredYawDesign& design,int inputs,int block,std::string& error)
    {
        const auto& grid=design.yawDegrees;
        if(inputs!=design.bank.sourceStates||grid.size()<2||grid.size()>RetargetableBrirConvolver::maximumBankEntries
           ||design.bank.listenerStates!=(int)grid.size()||design.neutral<0||design.neutral>=(int)grid.size())
        {error="Invalid measured yaw bank geometry.";return false;}
        for(size_t i=0;i<grid.size();++i)
        {
            if(!valid(grid[i])){error="Invalid measured yaw.";return false;}
            for(size_t j=0;j<i;++j)if(distance(grid[i],grid[j])<1.e-6)
            {error="Duplicate measured yaw.";return false;}
        }
        if(!fir.prepare(inputs,block,design.bank,error))return false;
        for(int i=0;i<inputs;++i)if(!fir.setSourceState(i,i))
        {error="Invalid measured BRIR input.";return false;}
        angles=grid;
        neutral=design.neutral;
        target.store(neutral,std::memory_order_relaxed);
        reset();
        return true;
    }

    // Single control producer. A new pose supersedes any not yet rendered.
    // Angles are positive left, measured relative to the recentered tracker.
    bool enqueue(double yaw,bool trackingEnabled=true) noexcept
    {
        if(!valid(yaw)||angles.empty()){++rejected;return false;}
        const int held=target.load(std::memory_order_relaxed);
        int next=neutral; // Tracking disabled always requests the reference.
        if(trackingEnabled)
        {
            next=held;
            const double old=distance(yaw,angles[(size_t)held]);
            double best=old;
            for(size_t i=0;i<angles.size();++i)
            {
                const double d=distance(yaw,angles[i]);
                if(d<best){next=(int)i;best=d;}
            }
            // Stay up to 1 degree (or 10% of a narrow gap) past the midpoint.
            const double gap=distance(angles[(size_t)held],angles[(size_t)next]);
            if(old-best<=std::min(2.,.2*gap))return true;
        }
        if(next!=held){++requested;target.store(next,std::memory_order_release);}
        return true;
    }

    // Only the process owner touches the convolver after preparation. A pose
    // change retargets the whole retained tail at the next partition boundary.
    bool process(const float*const* input,int inputs,float*const* output,int samples) noexcept
    {
        if(!fir.setListenerState(target.load(std::memory_order_acquire))||!fir.process(input,inputs,output,samples))
        {++failures;return false;}
        const auto transitions=fir.stats().listenerTransitions;
        if(transitions!=lastTransitions)
        {
            applied.fetch_add(transitions-lastTransitions,std::memory_order_relaxed);
            lastTransitions=transitions;
        }
        return true;
    }
    void reset() noexcept
    {
        fir.setListenerState(target.load(std::memory_order_acquire));
        fir.reset();
        lastTransitions=0;
    }
    int latencySamples()const noexcept{return fir.latencySamples();}
    int warmupSamples()const noexcept{return latencySamples()+fir.resources().longestImpulse;}
    size_t memoryBytes()const noexcept{return sizeof(*this)+angles.capacity()*sizeof(double)+fir.resources().allocatedBytes;}
    struct Stats{std::uint64_t requested,applied,rejected,failures;};
    Stats stats()const noexcept{return {requested.load(),applied.load(),rejected.load(),failures.load()};}
private:
    static bool valid(double yaw)noexcept{return std::isfinite(yaw)&&std::abs(yaw)<=180.;}
    static double distance(double a,double b)noexcept{return std::abs(std::remainder(a-b,360.));}
    RetargetableBrirConvolver fir;
    std::vector<double> angles;
    int neutral=0;
    std::atomic<int> target{0};
    std::atomic<std::uint64_t> requested{0},applied{0},rejected{0},failures{0};
    std::uint64_t lastTransitions=0;
};
}
