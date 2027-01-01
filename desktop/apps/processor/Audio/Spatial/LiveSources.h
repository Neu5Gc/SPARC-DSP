// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>

namespace xtc::spatial
{
// A slot identifies one source for the duration of a stream. Polar coordinates
// follow ScenePose (degrees, metres). No pointers into the graph cross threads.
struct LiveSources
{
    struct Source
    {
        double azimuth=0, elevation=0, distance=1;
        float rms=0;
        bool object=false;
    };
    std::array<Source,32> slots{};
    std::uint64_t epoch=0;

    void set(unsigned id,double az,double el,double metres,double power,int samples,bool object=false) noexcept
    {
        if(id>=slots.size()||samples<=0||!(power>0)||!std::isfinite(power)
           ||!std::isfinite(az)||!std::isfinite(el)||!std::isfinite(metres)||metres<0)return;
        slots[id]={az,el,metres,float(std::sqrt(power/samples)),object};
    }
};

// SPSC latest value. Only the middle slot changes hands. Release returns
// ownership after the last access, acquire precedes any access by the new owner.
class LiveSourcePort
{
    static_assert(std::atomic<unsigned>::is_always_lock_free);
    static constexpr unsigned fresh=4;
    std::array<LiveSources,3> buffers{};
    std::atomic<unsigned> middle{1};
    unsigned writer=0,reader=2;
public:
    void publish(const LiveSources& frame) noexcept
    {
        buffers[writer]=frame;
        writer=middle.exchange(writer|fresh,std::memory_order_acq_rel)&~fresh;
    }
    bool take(LiveSources& frame) noexcept
    {
        if(!(middle.load(std::memory_order_acquire)&fresh))return false;
        reader=middle.exchange(reader,std::memory_order_acq_rel)&~fresh;
        frame=buffers[reader];
        return true;
    }
};
}
