#pragma once
#include "AvrDecode.h"
#include "DriftClock.h"
#include <atomic>
#include <algorithm>
#include <cmath>
#include <numbers>
#include <vector>
#if defined(_MSC_VER) && defined(_M_X64) && !defined(_M_ARM64EC)
#include <intrin.h>
#include <immintrin.h>
#endif

namespace xtc::avr
{
// One receiver producer, one audio consumer. Reset requires both to be stopped.
// Only decoded PCM is filtered; metadata follows the same fractional source clock.
class PcmQueue
{
public:
    static constexpr std::uint64_t capacity=32768;
    static constexpr int maximumBlockSize=8192;
    static constexpr unsigned taps=128, phases=1024, half=taps/2;
    static constexpr double cutoff=.455; // 21.84 kHz; guarded for +/-1000 ppm.
    PcmQueue():storage(capacity),filter(phases+1)
    {
        for(unsigned phase=0;phase<=phases;++phase)
        {
            double sum=0;
            for(unsigned j=0;j<taps;++j)
            {
                const double x=int(j)-int(half-1)-double(phase)/phases;
                const double v=std::abs(x)<1.e-12?2*cutoff:std::sin(2*cutoff*std::numbers::pi*x)/(std::numbers::pi*x);
                const double w=.42+.5*std::cos(std::numbers::pi*x/half)+.08*std::cos(2*std::numbers::pi*x/half);
                filter[phase][j]=v*w; sum+=v*w;
            }
            for(auto& v:filter[phase])v/=sum;
        }
    }
    void reset() noexcept
    {
        write=0; read=0; epochStart=0; epoch.fetch_add(1,std::memory_order_release);
        position=0; start=0; primed=stalled=false; fade=0; ended=false;
        clock.reset(); latestRatio=1; underruns=overruns=0; periodFrames=0;
        haveSourceLayout=false;
    }
    // Receiver control path, before publishing the next epoch. A transport
    // period can contain several decoded units or split IPC packets.
    void setTransportPeriodFrames(std::uint32_t frames) noexcept
    { periodFrames.store(frames,std::memory_order_release); }
    void discontinuity() noexcept
    {
        haveSourceLayout=false;
        ended.store(false,std::memory_order_relaxed);
        epochStart.store(write.load(std::memory_order_relaxed),std::memory_order_relaxed);
        epoch.fetch_add(1,std::memory_order_release);
    }
    void finish() noexcept { ended.store(true,std::memory_order_release); }
    bool hasSpace(size_t count) const noexcept
    {
        const auto w=write.load(std::memory_order_relaxed),r=read.load(std::memory_order_acquire);
        return !ended.load(std::memory_order_acquire) && count<=capacity && w-r<=capacity-count;
    }
    bool push(std::span<const Frame> frames) noexcept
    {
        if(frames.empty())return true;
        const bool mat=frames.front().mat.version!=0;
        if(haveSourceLayout&&mat!=sourceMat)return false;
        for(const auto& f:frames)if(!validMatFrame(f)||bool(f.mat.version)!=mat)return false;
        if(!hasSpace(frames.size())){++overruns; return false;}
        const auto w=write.load(std::memory_order_relaxed);
        // A single invalid PCM sample would contaminate all 128 sinc taps.
        // Sanitize once on enqueue, before publishing the frame to the reader.
        for(size_t i=0;i<frames.size();++i)
        {
            auto& frame=storage[(w+i)%capacity];
            frame=frames[i];
            for(auto& sample:frame.pcm)if(!std::isfinite(sample))sample=0.f;
        }
        sourceMat=mat;haveSourceLayout=true;
        write.store(w+frames.size(),std::memory_order_release); return true;
    }
    // Producer and consumer report the same queue generation to the meters.
    // Only a complete, admitted pull owns an epoch. Priming, gaps and partial
    // underruns must not relabel history as the next input.
    std::uint64_t sourceEpoch() const noexcept { return epoch.load(std::memory_order_acquire); }
    std::uint64_t pull(float* const* dst,int channels,int samples,Frame* scene=nullptr) noexcept
    {
        if(samples<=0)return 0;
        for(int ch=0;ch<channels;++ch)if(dst[ch])std::fill_n(dst[ch],samples,0.f);
        if(samples>maximumBlockSize)return 0;
        const auto clearScene=[&]{if(scene)for(int n=0;n<samples;++n){
            scene[n]={};scene[n].epoch=renderEpoch;
            if(renderMat){scene[n].mat.version=1;scene[n].objects=true;}
        }};
        const auto e=epoch.load(std::memory_order_acquire);
        if(e!=observedEpoch)
        {
            start=epochStart.load(std::memory_order_acquire);
            if(epoch.load(std::memory_order_acquire)!=e){clearScene();return 0;}
            position=double(start);read.store(start,std::memory_order_release);
            observedEpoch=e;primed=stalled=renderMat=false;clock.reset();++renderEpoch;
        }
        clearScene();
        const bool ending=ended.load(std::memory_order_acquire);
        const auto w=write.load(std::memory_order_acquire);
        // An unexplained underrun is a discontinuity, not delayed end-of-stream.
        // Never replay a decoder tail after the consumer has already gone silent.
        if(stalled&&ending){discardStalledEnd(e,w);return 0;}
        const auto target=std::max(4800,samples*2+int(taps));
        const auto prime=std::max<std::uint64_t>(target,
            std::uint64_t(periodFrames.load(std::memory_order_acquire))+taps+samples*2);
        const double available=double(w)-position;
        if(!primed)
        {
            // A complete period alone is insufficient: the sinc needs future
            // samples and the next receiver delivery has scheduling jitter.
            if(available<=0||(!ending&&available<double(prime)))return 0;
            // Pre-roll had no format. Publish a fresh epoch when MAT starts
            // and keep silent padding in the same layout as its audio.
            if(!renderMat && storage[std::uint64_t(position)%capacity].mat.version){
                renderMat=true;++renderEpoch;clearScene();
            }
            primed=true;stalled=false;fade=128;
        }
        const double ratio=ending?1.:clock.advance(available,target,samples);
        latestRatio.store(ratio,std::memory_order_relaxed);
        for(int n=0;n<samples;++n)
        {
            const auto i=std::uint64_t(position);
            if(i>=w||(!ending&&i+half>=w))
            {
                if(!ending){++underruns;stalled=true;start=w;position=double(w);clock.reset();++renderEpoch;}
                primed=false;break;
            }
            const double fraction=position-double(i);
            const auto phase=std::min(phases-1,unsigned(fraction*phases));
            const auto& a=storage[i%capacity];const auto& b=storage[std::min(i+1,w-1)%capacity];
            const float gain=fade>0?float(128-fade--)/128.f:1.f;
            const auto count=a.mat.version?sceneChannels:16u;
            std::array<double,sceneChannels> values{};
            const double part=fraction*phases-phase;
#if defined(_MSC_VER) && defined(_M_X64) && !defined(_M_ARM64EC)
            if (hasWideSinc && i >= start + half - 1 && i + half < w)
            {
                const auto first = i - (half - 1);
                if (count == 16)
                    wideSinc<16>(first, phase, part, values.data());
                else
                    wideSinc<32>(first, phase, part, values.data());
            }
            else
#endif
            for(unsigned j=0;j<taps;++j)
            {
                const auto at=std::int64_t(i)+int(j)-int(half-1);
                if(at<std::int64_t(start)||at>=std::int64_t(w))continue;
                const auto& f=storage[std::uint64_t(at)%capacity];
                const auto weight=filter[phase][j]+(filter[phase+1][j]-filter[phase][j])*part;
                for(unsigned ch=0;ch<count;++ch)values[ch]+=f[ch]*weight;
            }
            for(int ch=0;ch<std::min(channels,int(count));++ch)if(dst[ch])dst[ch][n]=float(values[ch])*gain;
            if(scene)
            {
                auto& f=scene[n];f.objects=a.objects;f.trim=a.trim;f.pcmChannels=a.pcmChannels;f.trueHd=a.trueHd;
                f.bed=a.bed;f.bedMask=a.bedMask;f.mat=a.mat;
                if(a.objects)for(unsigned ch=0;ch<count;++ch)
                {
                    const auto& p=a.points[ch];const auto& q=b.points[ch];const float k=float(fraction);
                    f.points[ch]={p.x+(q.x-p.x)*k,p.y+(q.y-p.y)*k,p.z+(q.z-p.z)*k,p.gain+(q.gain-p.gain)*k};
                }
            }
            position+=ratio;
        }
        if(epoch.load(std::memory_order_acquire)!=e)
        {
            ++renderEpoch;renderMat=false;
            for(int ch=0;ch<channels;++ch)if(dst[ch])std::fill_n(dst[ch],samples,0.f);
            clearScene();return 0;
        }
        const auto consumed=std::uint64_t(position);
        const auto keep=(stalled||(ending&&consumed>=w))?consumed:(consumed>half?consumed-half:start);
        read.store(std::max(start,keep),std::memory_order_release);
        return primed ? e : 0;
    }
    double bufferedMs() const noexcept
    {const auto r=read.load(std::memory_order_acquire),w=write.load(std::memory_order_acquire);return double(w>=r?w-r:0)/48.;}
    std::atomic<std::uint64_t> underruns{0},overruns{0};
    std::atomic<double> latestRatio{1};
private:
#if defined(_MSC_VER) && defined(_M_X64) && !defined(_M_ARM64EC)
    // Detect once outside pull. Keep the original loop for partial windows
    // and machines without OS support for the full ZMM register state.
    inline static const bool hasWideSinc = []() noexcept {
        int regs[4]{};
        __cpuid(regs, 0);
        if (regs[0] < 7) return false;
        __cpuidex(regs, 1, 0);
        constexpr int avxOs = (1 << 27) | (1 << 28);
        if ((regs[2] & avxOs) != avxOs || (_xgetbv(0) & 0xe6) != 0xe6) return false;
        __cpuidex(regs, 7, 0);
        return (regs[1] & (1 << 16)) != 0;
    }();

    // Vectorize channels only. Each lane sees the same double operations
    // in tap order, including interpolation between adjacent phase rows.
    template<unsigned Channels>
    __declspec(noinline) void wideSinc(std::uint64_t first, unsigned phase,
                                       double part, double* dst) const noexcept
    {
        static_assert(sceneChannels == 32 && (Channels == 16 || Channels == 32));
        const auto& lo = filter[phase];
        const auto& hi = filter[phase + 1];
        auto a = _mm512_setzero_pd(), b = a, c = a, d = a;
        for (unsigned j = 0; j < taps; ++j)
        {
            const auto* x = storage[(first + j) % capacity].pcm.data();
            const auto weight = _mm512_set1_pd(lo[j] + (hi[j] - lo[j]) * part);
            a = _mm512_add_pd(a, _mm512_mul_pd(_mm512_cvtps_pd(_mm256_loadu_ps(x)), weight));
            b = _mm512_add_pd(b, _mm512_mul_pd(_mm512_cvtps_pd(_mm256_loadu_ps(x + 8)), weight));
            if constexpr (Channels == 32)
            {
                c = _mm512_add_pd(c, _mm512_mul_pd(_mm512_cvtps_pd(_mm256_loadu_ps(x + 16)), weight));
                d = _mm512_add_pd(d, _mm512_mul_pd(_mm512_cvtps_pd(_mm256_loadu_ps(x + 24)), weight));
            }
        }
        _mm512_storeu_pd(dst, a);
        _mm512_storeu_pd(dst + 8, b);
        if constexpr (Channels == 32)
        {
            _mm512_storeu_pd(dst + 16, c);
            _mm512_storeu_pd(dst + 24, d);
        }
    }
#endif
    friend struct PcmQueueTestAccess;
    void discardStalledEnd(std::uint64_t snapshotEpoch,std::uint64_t snapshotWrite) noexcept
    {
        // Write may already include the new producer epoch. Never release those
        // slots using an EOF observed before discontinuity().
        if(epoch.load(std::memory_order_acquire)!=snapshotEpoch)return;
        position=double(snapshotWrite);read.store(snapshotWrite,std::memory_order_release);
    }
    std::vector<Frame> storage;
    std::vector<std::array<double,taps>> filter;
    std::atomic<std::uint64_t> write{0},read{0},epoch{0},epochStart{0};
    std::atomic<std::uint32_t> periodFrames{0};
    std::atomic<bool> ended{false};
    std::uint64_t observedEpoch=0,start=0,renderEpoch=1;
    double position=0;bool primed=false,stalled=false,renderMat=false;int fade=0;
    bool sourceMat=false,haveSourceLayout=false; // Receiver producer only; layout changes require an epoch.
    DriftClock clock;
};
}
