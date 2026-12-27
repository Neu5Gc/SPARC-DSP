#include "Fine32DynamicRenderer.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <new>
#include <vector>
#ifdef _DEBUG
#include <crtdbg.h>
#endif

using namespace xtc::spatial;
using Renderer=Fine32DynamicRenderer;
using Bank=Fine32PackedBank;
static thread_local bool tracing=false;
static thread_local int calls=0,crtCalls=0;
void* operator new(std::size_t n)
{
    if(tracing)++calls;
    if(auto p=std::malloc(n?n:1))return p;
    throw std::bad_alloc();
}
void* operator new[](std::size_t n){return ::operator new(n);}
void operator delete(void* p) noexcept {std::free(p);}
void operator delete[](void* p) noexcept {std::free(p);}
void operator delete(void* p,std::size_t) noexcept {std::free(p);}
void operator delete[](void* p,std::size_t) noexcept {std::free(p);}
#ifdef _DEBUG
static int __cdecl countCRT(int kind,void*,std::size_t,int,long,const unsigned char*,int)
{
    if(tracing && (kind==_HOOK_ALLOC || kind==_HOOK_REALLOC))++crtCalls;
    return 1;
}
#endif

namespace
{
constexpr int blocks=750, samples=128*blocks;
constexpr double rad=3.141592653589793/180;
using Clock=std::chrono::steady_clock;

// Deterministic direction-dependent fixture, including FP16 subnormal tails.
bool field(double az,double el,Bank::Response& v)
{
    const double lateral=std::sin(az*rad)*std::cos(el*rad);
    for(int e=0;e<2;++e)
    {
        const double s=e?-lateral:lateral;
        v.delay[e]=float(64.25-14*s);
        v.h[e][0]=float(.6+.25*s);
        v.h[e][7]=float(.15*std::cos(el*rad*4));
        v.h[e][17]=float(.08*std::sin(21*s));
        float tail=float(.03+.02*s);
        for(int k=18;k<384;++k){v.h[e][k]=tail;tail*=-.976f;}
    }
    return true;
}

Renderer::Pose pose(int scenario,int i)
{
    if(scenario==1)return {90-180*std::abs(i/1500.-1),0};
    int k=i/(scenario==0?6:50);
    if(scenario==2 && k>=24 && k<33)k=23; // 30 Hz, 300 ms hold
    const double angle=.12*k*(scenario==0?6:50);
    auto jitter=[&](unsigned seed)
    {
        unsigned x=unsigned(k)*2654435761u+seed;
        x=(x^(x>>16))*2246822519u;
        return scenario==0?double(x>>8)/16777216.-.5:0.;
    };
    return {135+angle+jitter(23),35*std::sin(rad*angle)+jitter(47)};
}

int clicks(const std::vector<float>& y)
{
    double power=0;
    for(std::size_t i=2;i<y.size();++i)
    {
        const double d=double(y[i])-y[i-2];
        power+=d*d;
    }
    if(!(power>0 && std::isfinite(power)))return -1;
    const double threshold=8*std::sqrt(power/(y.size()-2));
    int hits=0;
    for(std::size_t i=64;i<y.size();i+=64)
        for(int e=0;e<2;++e)hits+=std::abs(y[i+e]-y[i+e-2])>threshold;
    return hits;
}
}

int main()
{
    const auto bank=Bank::create(field);
    if(!bank || bank->directions()!=49396 || bank->bytes()!=78030368)return 1;
    if(Bank::create([](double,double,Bank::Response&){return true;}))return 2;
    Renderer rt;
    Renderer::Config invalid{};
    invalid[3].el=91;
    if(rt.prepare(*bank,44100,128) || rt.prepare(*bank,48000,64) || rt.setConfig(invalid))return 3;
    invalid[3]={std::numeric_limits<double>::quiet_NaN(),0};
    if(rt.setConfig(invalid))return 10;
    // A source on the left has delays 50.25 and 78.25. Check causal tap
    // order, channel order, and mirrored history independently of SIMD parity.
    Renderer::Config left{};
    left.fill({90,0});
    float impulse[128]={1},response[256]{};
    if(!rt.prepare(*bank,48000,128) || !rt.setConfig(left))return 11;
    rt.process(impulse,response);
    for(int e=0;e<2;++e)
    {
        int peak=0;
        for(int i=1;i<128;++i)
            if(std::abs(response[2*i+e])>std::abs(response[2*peak+e]))peak=i;
        if(peak!=50+28*e || !(response[2*peak+e]>.25f))return 12;
    }
    rt.reset();
    impulse[0]=0;
    rt.process(impulse,response);
    for(float x:response)if(x!=0)return 13;
    std::vector<float> input(samples),output(2*samples),reference(2*samples);
    std::vector<Renderer::Config> config(blocks);
    unsigned seed=901;
    for(auto& x:input)
    {
        seed=1664525u*seed+1013904223u;
        x=float(seed>>8)/16777216.f-.5f;
    }
#ifdef _DEBUG
    auto oldHook=_CrtSetAllocHook(countCRT);
    constexpr int repeats=1;
#else
    constexpr int repeats=6;
#endif
#ifdef __AVX2__
    auto file=std::fopen("scalar.f32","rb");
#else
    auto file=std::fopen("scalar.f32","wb");
#endif
    if(!file)return 4;
    bool pass=true;
    const char* names[]={"jitter","reverse","occlusion"};
    for(int c=0;c<3;++c)
    {
        for(int b=0;b<blocks;++b)
            for(int i=0;i<=4;++i)config[b][i]=pose(c,4*b+i);
        tracing=true;
        if(!rt.prepare(*bank,48000,128,c==1?Renderer::Tracking::continuous:
                                            Renderer::Tracking::sparseSensor))return 5;
        double elapsed=0;
        for(int r=-1;r<repeats;++r)
        {
            rt.reset();
            const auto start=Clock::now();
            for(int b=0;b<blocks;++b)
            {
                if(!rt.setConfig(config[b]))return 6;
                rt.process(input.data()+128*b,output.data()+256*b);
            }
            if(r>=0)elapsed+=std::chrono::duration<double,std::micro>(Clock::now()-start).count();
        }
        tracing=false;
        const double mean=elapsed/(blocks*repeats);
        const int hits=clicks(output);
        std::printf("%s %.3f us, clicks=%d, new=%d",names[c],mean,hits,calls);
        pass=pass && hits==0 && calls==0 && crtCalls==0;
#ifdef _DEBUG
        std::printf(", CRT=%d",crtCalls);
#else
        pass=pass && mean<20;
#endif
#ifdef __AVX2__
        if(std::fread(reference.data(),sizeof(float),reference.size(),file)!=reference.size())return 7;
        double power=0,error=0;
        for(std::size_t i=0;i<output.size();++i)
        {
            const double d=double(output[i])-reference[i];
            power+=double(reference[i])*reference[i];
            error+=d*d;
        }
        const double snr=10*std::log10(power/error);
        std::printf(", SNR=%.3f dB",snr);
        pass=pass && snr>110;
#else
        if(std::fwrite(output.data(),sizeof(float),output.size(),file)!=output.size())return 8;
#endif
        std::puts("");
    }
    std::fclose(file);
#ifdef _DEBUG
    _CrtSetAllocHook(oldHook);
#endif
    return pass?0:9;
}
