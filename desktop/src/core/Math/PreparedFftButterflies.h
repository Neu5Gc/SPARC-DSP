#pragma once
#include <complex>
#include <limits>
#if defined(_M_X64) || defined(__x86_64__)
#include <emmintrin.h>
#endif

namespace xtc::detail
{
// Two independent radix-2 butterflies; no reassociation between bins, no FMA,
// no lazy FFT plan or temporary allocation. Twiddles are stage-contiguous.
inline int preparedFftButterflies(std::complex<float>* data,int start,int half,
    const std::complex<float>* twiddles,bool inverse,bool enabled)noexcept
{
    int k=0;
#if defined(_M_X64) || defined(__x86_64__)
    if(enabled)
    {
        const auto realSign=_mm_castsi128_ps(_mm_set_epi32(0,std::numeric_limits<int>::min(),0,std::numeric_limits<int>::min()));
        const auto conjugate=_mm_castsi128_ps(_mm_set_epi32(std::numeric_limits<int>::min(),0,std::numeric_limits<int>::min(),0));
        for(;k+1<half;k+=2)
        {
            auto w=_mm_loadu_ps(reinterpret_cast<const float*>(twiddles+k));if(inverse)w=_mm_xor_ps(w,conjugate);
            const auto value=_mm_loadu_ps(reinterpret_cast<const float*>(data+start+half+k));
            const auto wr=_mm_shuffle_ps(w,w,_MM_SHUFFLE(2,2,0,0)),wi=_mm_shuffle_ps(w,w,_MM_SHUFFLE(3,3,1,1));
            const auto odd=_mm_add_ps(_mm_mul_ps(wr,value),_mm_xor_ps(_mm_mul_ps(wi,_mm_shuffle_ps(value,value,_MM_SHUFFLE(2,3,0,1))),realSign));
            const auto even=_mm_loadu_ps(reinterpret_cast<const float*>(data+start+k));
            _mm_storeu_ps(reinterpret_cast<float*>(data+start+k),_mm_add_ps(even,odd));
            _mm_storeu_ps(reinterpret_cast<float*>(data+start+half+k),_mm_sub_ps(even,odd));
        }
    }
#else
    (void)data;(void)start;(void)half;(void)twiddles;(void)inverse;(void)enabled;
#endif
    return k;
}
}
