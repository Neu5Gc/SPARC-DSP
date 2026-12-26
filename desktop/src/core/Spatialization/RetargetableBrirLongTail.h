#pragma once
#include "RetargetableBrirConvolver.h"
#include "RetargetableBrirSimd.h"
#include "Math/PreparedFftButterflies.h"
#include <algorithm>
#include <cmath>
#include <complex>
#include <memory>

namespace xtc::spatial::retarget_detail
{
// Live-only two-slot nonuniform decoder. The owner claims/releases coefficient
// slots; this helper never owns a thread or changes publication eligibility.
class LongTail final
{
    using Z=std::complex<float>;
public:
    static constexpr int block=512,offset=1024,bins=block+1,size=2*block;
    using Accumulate=void(*)(Z*,Z*,const Z*,const Z*,const Z*,int,bool)noexcept;
private:
    struct Transform
    {
        std::array<int,size> reverse{};std::array<Z,size/2> twiddle{};std::array<Z,size> stage{};
        Transform()
        {
            for(int i=0;i<size;++i){int x=i,r=0;for(int b=size;b>1;b>>=1){r=(r<<1)|(x&1);x>>=1;}reverse[(size_t)i]=r;}
            for(int i=0;i<size/2;++i){const double a=-2.*3.14159265358979323846*i/size;twiddle[(size_t)i]={(float)std::cos(a),(float)std::sin(a)};}
            for(int w=2;w<=size;w*=2)for(int k=0;k<w/2;++k)stage[(size_t)(w/2-1+k)]=twiddle[(size_t)(k*size/w)];
        }
        void perform(Z* x,bool inverse)const noexcept
        {
            for(int i=0;i<size;++i)if(i<reverse[(size_t)i])std::swap(x[i],x[reverse[(size_t)i]]);
            for(int w=2;w<=size;w*=2)for(int start=0;start<size;start+=w)
            {
                const int half=w/2,first=xtc::detail::preparedFftButterflies(x,start,half,stage.data()+half-1,inverse,true);
                for(int k=first;k<half;++k){auto h=twiddle[(size_t)(k*size/w)];if(inverse)h=std::conj(h);const auto a=x[start+k],b=x[start+k+half]*h;x[start+k]=a+b;x[start+k+half]=a-b;}
            }
            if(inverse)for(int i=0;i<size;++i)x[i]*=1.f/size;
        }
    } fft;
    using StereoTime=std::array<std::array<float,block>,2>;
    using StereoSpectrum=std::array<std::array<Z,bins>,2>;
    int inputs=0,parts=0,ring=0,fill=0,tick=0,forwardDone=0;
    int baseHead=0,newHead=-1;bool wide=false,working=false,captured=false,decision=false;
    std::uint64_t sequence=0,job=0,sample=0;
    size_t productDone=0,allocated=0,peakMacs=0;
    Accumulate accumulate=nullptr;
    std::vector<Z> coefficients,history;std::vector<float> inputGroups;
    std::vector<std::uint32_t> nonzero;
    std::array<Z,size> scratch{};
    StereoSpectrum baseSpectrum{},newSpectrum{},previousSpectrum{};
    std::array<StereoTime,2> oldReady{},newReady{},overlap{};
    StereoTime previousTail{};
    struct Ready{std::uint64_t sequence=std::numeric_limits<std::uint64_t>::max();bool blend=false;};
    std::array<Ready,2> ready{};
    size_t coefficient(int head,int p,int input,int ear)const noexcept
    {return ((((size_t)head*parts+p)*inputs+input)*2+ear)*bins;}
    size_t excitation(int slot,int input)const noexcept{return ((size_t)slot*inputs+input)*bins;}
    int slot(int age)const noexcept{return ((int)(job%(std::uint64_t)ring)+ring-age)%ring;}
    bool product(int p,int input)noexcept
    {
        const int at=slot(p),previousAt=slot(p+1);
        const bool current=(std::uint64_t)p<=job&&(nonzero[(size_t)at]&(std::uint32_t{1}<<input));
        const bool previous=newHead>=0&&(std::uint64_t)p<job&&(nonzero[(size_t)previousAt]&(std::uint32_t{1}<<input));
        const auto* x=history.data()+excitation(at,input);const auto* xp=history.data()+excitation(previousAt,input);
        const auto* bl=coefficients.data()+coefficient(baseHead,p,input,0);const auto* br=coefficients.data()+coefficient(baseHead,p,input,1);
        if(newHead<0){if(current)accumulate(baseSpectrum[0].data(),baseSpectrum[1].data(),x,bl,br,bins,wide);return true;}
        const auto* nl=coefficients.data()+coefficient(newHead,p,input,0);const auto* nr=coefficients.data()+coefficient(newHead,p,input,1);
        if(current)
        {
#if defined(_M_X64) || defined(__x86_64__) || defined(__aarch64__)
            if(wide)
            {
                if(previous)fadeWide<true>(newSpectrum[0].data(),newSpectrum[1].data(),baseSpectrum[0].data(),baseSpectrum[1].data(),previousSpectrum[0].data(),previousSpectrum[1].data(),x,xp,nl,nr,bl,br,bins);
                else fadeWide<false>(newSpectrum[0].data(),newSpectrum[1].data(),baseSpectrum[0].data(),baseSpectrum[1].data(),previousSpectrum[0].data(),previousSpectrum[1].data(),x,nullptr,nl,nr,bl,br,bins);
            }
            else
#endif
            {
#if defined(_M_X64) || defined(__x86_64__)
                if(previous)fadeNarrow<true>(newSpectrum[0].data(),newSpectrum[1].data(),baseSpectrum[0].data(),baseSpectrum[1].data(),previousSpectrum[0].data(),previousSpectrum[1].data(),x,xp,nl,nr,bl,br,bins);
                else fadeNarrow<false>(newSpectrum[0].data(),newSpectrum[1].data(),baseSpectrum[0].data(),baseSpectrum[1].data(),previousSpectrum[0].data(),previousSpectrum[1].data(),x,nullptr,nl,nr,bl,br,bins);
#else
                accumulate(baseSpectrum[0].data(),baseSpectrum[1].data(),x,bl,br,bins,false);
                accumulate(newSpectrum[0].data(),newSpectrum[1].data(),x,nl,nr,bins,false);
                if(previous)accumulate(previousSpectrum[0].data(),previousSpectrum[1].data(),xp,nl,nr,bins,false);
#endif
            }
        }
        else if(previous)accumulate(previousSpectrum[0].data(),previousSpectrum[1].data(),xp,nl,nr,bins,wide);
        return true;
    }
    bool forward(int input)noexcept
    {
        const auto* source=inputGroups.data()+((size_t)(job%2)*inputs+input)*block;
        if(std::all_of(source,source+block,[](float x){return x==0.f;}))return product(0,input);
        for(int n=0;n<block;++n)scratch[(size_t)n]={source[n],0};std::fill(scratch.begin()+block,scratch.end(),Z{});fft.perform(scratch.data(),false);
        for(int k=0;k<bins;++k)if(!std::isfinite(scratch[(size_t)k].real())||!std::isfinite(scratch[(size_t)k].imag()))return false;
        const int at=slot(0);std::copy_n(scratch.data(),bins,history.data()+excitation(at,input));nonzero[(size_t)at]|=std::uint32_t{1}<<input;
        return product(0,input);
    }
    bool inverse(int which,int ear)noexcept
    {
        const auto& source=which==0?baseSpectrum:which==1?previousSpectrum:newSpectrum;
        std::copy(source[(size_t)ear].begin(),source[(size_t)ear].end(),scratch.begin());scratch[0].imag(0);scratch[block].imag(0);
        for(int k=1;k<block;++k)scratch[(size_t)(size-k)]=std::conj(scratch[(size_t)k]);fft.perform(scratch.data(),true);
        for(int n=0;n<block;++n)
        {
            const float first=scratch[(size_t)n].real(),second=scratch[(size_t)(block+n)].real();
            if(!std::isfinite(first)||!std::isfinite(second))return false;
            if(which==1){previousTail[(size_t)ear][(size_t)n]=second;continue;}
            const float previous=which==0?(job?overlap[(size_t)baseHead][(size_t)ear][(size_t)n]:0.f):previousTail[(size_t)ear][(size_t)n];
            const float value=first+previous;if(!std::isfinite(value))return false;
            (which==0?oldReady:newReady)[(size_t)(job%2)][(size_t)ear][(size_t)n]=value;
            overlap[(size_t)(which==0?baseHead:newHead)][(size_t)ear][(size_t)n]=second;
        }
        return true;
    }
    bool advance()noexcept
    {
        ++tick;
        if(tick<=4)
        {
            const int end=(inputs*tick+3)/4;
            for(;forwardDone<end;++forwardDone)if(!forward(forwardDone))return false;
        }
        const size_t count=(size_t)(parts-1)*inputs,end=(count*(size_t)std::min(tick,6)+5)/6;
        for(;productDone<end;++productDone)
            if(!product(1+(int)(productDone/(size_t)inputs),(int)(productDone%(size_t)inputs)))return false;
        // No boundary FFT burst: at most ceil(inputs/4) forward transforms in
        // the first four checkpoints, at most three inverses in the last two.
        if(tick==7)
        {if(!inverse(0,0))return false;if(newHead>=0&&(!inverse(0,1)||!inverse(1,0)))return false;}
        if(tick==8)
        {
            if(newHead>=0){if(!inverse(1,1)||!inverse(2,0)||!inverse(2,1))return false;}
            else if(!inverse(0,1))return false;
            working=false;decision=true;
        }
        return true;
    }
public:
    static std::unique_ptr<LongTail> create(const std::vector<RetargetableBrirConvolver::Response>& filters,size_t budget,Accumulate add,bool vectorized)
    {
        if(filters.empty()||filters.size()>32)return {};
        int longest=0;for(const auto& response:filters)for(const auto& ear:response.ears)
        {if(ear.empty()||ear.size()>RetargetableBrirConvolver::maximumTaps)return {};for(float x:ear)if(!std::isfinite(x))return {};longest=std::max(longest,(int)ear.size());}
        if(longest<=offset)return {};
        const int in=(int)filters.size(),p=(longest-offset+block-1)/block,r=p+1;
        const size_t macs=(size_t)in*p*bins*2*3;
        const size_t bytes=sizeof(LongTail)+(2u*(size_t)p*in*2*bins+(size_t)r*in*bins)*sizeof(Z)
            +2u*(size_t)in*block*sizeof(float)+(size_t)r*sizeof(std::uint32_t);
        if(bytes>budget||macs>RetargetableBrirConvolver::maximumComplexMacs)return {};
        auto result=std::make_unique<LongTail>();auto& s=*result;
        s.inputs=in;s.parts=p;s.ring=r;s.allocated=bytes;s.peakMacs=macs;s.accumulate=add;s.wide=vectorized;
        s.coefficients.resize(2u*(size_t)p*in*2*bins);s.history.resize((size_t)r*in*bins);s.inputGroups.resize(2u*(size_t)in*block);s.nonzero.resize((size_t)r);
        if(!s.publish(0,filters)||!s.publish(1,filters))return {};s.reset();return result;
    }
    // Publishing producer only; its claimed coefficient slot is disjoint from
    // both banks currently used by the process owner. FFT tables are immutable.
    bool publish(int head,const std::vector<RetargetableBrirConvolver::Response>& filters)noexcept
    {
        std::array<Z,size> local{};
        for(int p=0;p<parts;++p)for(int input=0;input<inputs;++input)for(int ear=0;ear<2;++ear)
        {
            local.fill({});const auto& h=filters[(size_t)input].ears[(size_t)ear];const int start=offset+p*block;
            for(int n=0;n<block&&start+n<(int)h.size();++n)local[(size_t)n]=h[(size_t)(start+n)];fft.perform(local.data(),false);
            for(int k=0;k<bins;++k)if(!std::isfinite(local[(size_t)k].real())||!std::isfinite(local[(size_t)k].imag()))return false;
            std::copy_n(local.data(),bins,coefficients.data()+coefficient(head,p,input,ear));
        }
        return true;
    }
    void reset()noexcept
    {fill=tick=forwardDone=0;sequence=job=sample=0;productDone=0;working=captured=decision=false;newHead=-1;ready={};}
    bool needsJob()const noexcept{return captured;}
    bool hasDecision()const noexcept{return decision;}
    int candidate()const noexcept{return newHead;}
    void decide(bool accept)noexcept
    {ready[(size_t)(job%2)]={job,accept&&newHead>=0};decision=false;newHead=-1;}
    void begin(int base,int candidateHead)noexcept
    {
        job=sequence++;baseHead=base;newHead=candidateHead;fill=tick=forwardDone=0;productDone=0;captured=false;working=true;
        nonzero[(size_t)slot(0)]=0;
        for(auto* spectra:{&baseSpectrum,&newSpectrum,&previousSpectrum})for(auto& ear:*spectra)ear.fill({});
    }
    bool mix(float* output)const noexcept
    {
        if(sample<(std::uint64_t)(offset+128))return true;
        const auto position=sample-offset-128,group=position/block;const int index=(int)(position%block);
        const auto& prepared=ready[(size_t)(group%2)];if(prepared.sequence!=group)return false;
        for(int ear=0;ear<2;++ear)
        {
            float value=oldReady[(size_t)(group%2)][(size_t)ear][(size_t)index];
            if(prepared.blend)
            {
                const float next=newReady[(size_t)(group%2)][(size_t)ear][(size_t)index];
                if(index<128){const float t=(float)(index+1)/128;value=(1-t)*value+t*next;}else value=next;
            }
            value+=output[ear];if(!std::isfinite(value))return false;output[ear]=value;
        }
        return true;
    }
    bool capture(const float* pending,int stride,int at)noexcept
    {
        for(int input=0;input<inputs;++input)inputGroups[((size_t)(sequence%2)*inputs+input)*block+fill]=pending[(size_t)input*stride+at];
        ++fill;++sample;
        if(fill%64==0&&working&&!advance())return false;
        if(fill==block){if(working)return false;captured=true;}
        return true;
    }
    size_t bytes()const noexcept{return allocated;}
    size_t maximumMacs()const noexcept{return peakMacs;}
    int partitions()const noexcept{return parts;}
};
}
