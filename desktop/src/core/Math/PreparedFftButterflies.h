#pragma once
#include <complex>
#include <limits>
#if defined(_M_X64) || defined(__x86_64__)
#include <emmintrin.h>
#elif defined(__aarch64__)
#include <arm_neon.h>
#endif
// GCC contracts across statements by default. Clang is told in the function
// itself: its pragma is lexical, so it covers a*b+c*d on NEON vectors but not
// vmulq/vaddq, whose arithmetic sits in arm_neon.h. Clang ignores the pragma
// under -ffp-contract=fast and -ffast-math; do not build this with either.
#if defined(__GNUC__) && !defined(__clang__) && defined(__aarch64__)
 #pragma GCC push_options
 #pragma GCC optimize("fp-contract=off")
#endif

namespace xtc::detail
{
// Two independent radix-2 butterflies; no reassociation between bins, no FMA,
// no lazy FFT plan or temporary allocation. Twiddles are stage-contiguous.
// Returns the first butterfly left to the caller's scalar loop: SSE2 leaves an
// odd last one (the whole half==1 stage), NEON none.
inline int preparedFftButterflies(std::complex<float>* data,int start,int half,
    const std::complex<float>* twiddles,bool inverse,bool enabled)noexcept
{
#if defined(__clang__) && defined(__aarch64__)
    #pragma clang fp contract(off)
#endif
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
#elif defined(__aarch64__)
    if(enabled)
    {
        // (wr*v)+(wi*swap(v)) with wi negated in its real lane, or in its
        // imaginary lane for conj(w): (-a)*b rounds exactly like -(a*b).
        const auto sign=vreinterpretq_u32_u64(vdupq_n_u64(inverse?0x8000000000000000u:0x80000000u));
        for(;k+1<half;k+=2)
        {
            auto* first=reinterpret_cast<float*>(data+start+k);auto* second=reinterpret_cast<float*>(data+start+half+k);
            const auto w=vld1q_f32(reinterpret_cast<const float*>(twiddles+k)),value=vld1q_f32(second),even=vld1q_f32(first);
            const auto wi=vreinterpretq_f32_u32(veorq_u32(vreinterpretq_u32_f32(vtrn2q_f32(w,w)),sign));
            const float32x4_t odd=vtrn1q_f32(w,w)*value+wi*vrev64q_f32(value);
            vst1q_f32(first,even+odd);vst1q_f32(second,even-odd);
        }
        for(;k<half;++k)
        {
            auto* first=reinterpret_cast<float*>(data+start+k);auto* second=reinterpret_cast<float*>(data+start+half+k);
            const auto w=vld1_f32(reinterpret_cast<const float*>(twiddles+k)),value=vld1_f32(second),even=vld1_f32(first);
            const auto wi=vreinterpret_f32_u32(veor_u32(vreinterpret_u32_f32(vdup_lane_f32(w,1)),vget_low_u32(sign)));
            const float32x2_t odd=vdup_lane_f32(w,0)*value+wi*vrev64_f32(value);
            vst1_f32(first,even+odd);vst1_f32(second,even-odd);
        }
    }
#else
    (void)data;(void)start;(void)half;(void)twiddles;(void)inverse;(void)enabled;
#endif
    return k;
}
}
#if defined(__GNUC__) && !defined(__clang__) && defined(__aarch64__)
 #pragma GCC pop_options
#endif
