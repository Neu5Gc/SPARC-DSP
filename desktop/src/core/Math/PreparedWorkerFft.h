#pragma once
#include "PreparedFftButterflies.h"
#include <vector>
#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace xtc::detail
{
// Worker-only complex FFT with explicit prepared storage. Same forward/inverse
// convention as JUCE. The existing SSE2 butterflies keep bin arithmetic ordered;
// this changes no XTC target, projection tolerance, FFT grid or iteration limit.
class PreparedWorkerFft
{
public:
    explicit PreparedWorkerFft(int order):count(checkedSize(order)),reverse((size_t)count),twiddle((size_t)count)
    {
        for(int i=0;i<count;++i){unsigned source=(unsigned)i,value=0;for(int bit=0;bit<order;++bit){value=(value<<1)|(source&1);source>>=1;}reverse[(size_t)i]=(int)value;}
        for(int width=2;width<=count;width*=2)for(int k=0;k<width/2;++k)
        {const double phase=-6.2831853071795864769*k/width;twiddle[(size_t)(width/2-1+k)]={(float)std::cos(phase),(float)std::sin(phase)};}
    }
    void perform(const std::complex<float>* input,std::complex<float>* output,bool inverse,int support=0)const
    {
        if(input==output)throw std::invalid_argument("Worker FFT needs distinct input/output");
        int inverseWidth=count;
        if(inverse&&support>0&&support<count){inverseWidth=1;while(inverseWidth<support)inverseWidth*=2;}
        int initialWidth=1;
        if(!inverse&&support>0&&support<count)
        {
            int occupied=1;while(occupied<support)occupied*=2;
            initialWidth=count/occupied;
            // In a zero-padded transform each bit-reversed group initially
            // contains a single nonzero at its first index. All early stages
            // merely copy it across that group: no nonzero arithmetic omitted.
            for(int start=0;start<count;start+=initialWidth)
                std::fill_n(output+start,initialWidth,input[reverse[(size_t)start]]);
        }
        else for(int i=0;i<count;++i)output[(size_t)reverse[(size_t)i]]=input[i];
        int width=2*initialWidth;
        for(;width<=(inverse?inverseWidth:count)/2;width*=4)
        {
            // Fuse two adjacent radix-2 stages. Same twiddles and arithmetic
            // graph, but four branches remain in registers until both stages
            // finish, rather than writing/reading the entire array twice.
            const int quarter=width/2;const auto* wa=twiddle.data()+quarter-1;
            const auto* wb=twiddle.data()+width-1;
            for(int start=0;start<count;start+=2*width)
            {
                int k=0;
#if defined(_M_X64) || defined(__x86_64__)
                const auto realSign=_mm_castsi128_ps(_mm_set_epi32(0,std::numeric_limits<int>::min(),0,std::numeric_limits<int>::min()));
                const auto conjugate=_mm_castsi128_ps(_mm_set_epi32(std::numeric_limits<int>::min(),0,std::numeric_limits<int>::min(),0));
                const auto mul=[&](__m128 a,__m128 b){return _mm_add_ps(_mm_mul_ps(_mm_shuffle_ps(a,a,_MM_SHUFFLE(2,2,0,0)),b),_mm_xor_ps(_mm_mul_ps(_mm_shuffle_ps(a,a,_MM_SHUFFLE(3,3,1,1)),_mm_shuffle_ps(b,b,_MM_SHUFFLE(2,3,0,1))),realSign));};
                const auto load=[&](const std::complex<float>* v){return _mm_loadu_ps(reinterpret_cast<const float*>(v));};
                const auto store=[&](std::complex<float>* v,__m128 x){_mm_storeu_ps(reinterpret_cast<float*>(v),x);};
                for(;k+1<quarter;k+=2)
                {
                    auto a=load(wa+k),b=load(wb+k),c=load(wb+quarter+k);
                    if(inverse){a=_mm_xor_ps(a,conjugate);b=_mm_xor_ps(b,conjugate);c=_mm_xor_ps(c,conjugate);}
                    const auto x=load(output+start+k),y=mul(a,load(output+start+quarter+k));
                    const auto z=load(output+start+2*quarter+k),v=mul(a,load(output+start+3*quarter+k));
                    const auto u=_mm_add_ps(x,y),t=_mm_sub_ps(x,y),r=mul(b,_mm_add_ps(z,v)),s=mul(c,_mm_sub_ps(z,v));
                    store(output+start+k,_mm_add_ps(u,r));store(output+start+quarter+k,_mm_add_ps(t,s));
                    store(output+start+2*quarter+k,_mm_sub_ps(u,r));store(output+start+3*quarter+k,_mm_sub_ps(t,s));
                }
#endif
                for(;k<quarter;++k)
                {
                    const auto a=inverse?std::conj(wa[k]):wa[k],b=inverse?std::conj(wb[k]):wb[k],c=inverse?std::conj(wb[quarter+k]):wb[quarter+k];
                    const auto x=output[start+k],y=a*output[start+quarter+k],z=output[start+2*quarter+k],v=a*output[start+3*quarter+k];
                    const auto u=x+y,t=x-y,r=b*(z+v),s=c*(z-v);
                    output[start+k]=u+r;output[start+quarter+k]=t+s;output[start+2*quarter+k]=u-r;output[start+3*quarter+k]=t-s;
                }
            }
        }
        if(width<=(inverse?inverseWidth:count))
        {
            const int half=width/2;const auto* w=twiddle.data()+half-1;
            for(int start=0;start<count;start+=width)
            {
                int k=preparedFftButterflies(output,start,half,w,inverse,true);
                for(;k<half;++k){const auto odd=output[start+half+k]*(inverse?std::conj(w[k]):w[k]),even=output[start+k];output[start+k]=even+odd;output[start+half+k]=even-odd;}
            }
        }
        if(inverse)
        {
            // Only the fitting-window prefix is consumed by the FIR designer.
            // Above that width, retain the first prefix of each subtransform;
            // the other output branches cannot contribute to requested samples.
            for(int span=2*inverseWidth;span<=count;span*=2)
            {
                const int half=span/2;const auto* w=twiddle.data()+half-1;
                for(int start=0;start<count;start+=span)for(int k=0;k<inverseWidth;++k)
                    output[start+k]+=std::conj(w[k])*output[start+half+k];
            }
            const float scale=1.f/count;const int end=support>0?std::min(support,count):count;
            for(int i=0;i<end;++i)output[i]*=scale;
        }
    }
private:
    static int checkedSize(int order){if(order<1||order>22)throw std::invalid_argument("Unsupported worker FFT order");return 1<<order;}
    int count;
    std::vector<int> reverse;
    std::vector<std::complex<float>> twiddle;
};
}
