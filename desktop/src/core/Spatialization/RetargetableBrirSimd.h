#pragma once
// Private, OS-aware SIMD dispatch. No FMA/reassociation: each bin retains the
// exact existing complex multiply then add. Feature probing is preparation-only.
#include <complex>
#include <limits>
#if defined(_M_X64) || defined(__x86_64__)
 #include <immintrin.h>
 #if defined(_MSC_VER)
  #include <intrin.h>
  #define SPARC_RETARGET_AVX __declspec(noinline)
  #define SPARC_RETARGET_AVX_INLINE __forceinline
 #else
  #define SPARC_RETARGET_AVX __attribute__((target("avx"),noinline))
  #define SPARC_RETARGET_AVX_INLINE __attribute__((target("avx"),always_inline)) inline
 #endif
#elif defined(__aarch64__)
 #include <arm_neon.h>
#endif

// GCC contracts across statements by default. Clang's pragma is lexical and sits
// next to the arithmetic it protects; -ffp-contract=fast and -ffast-math ignore it.
#if defined(__GNUC__) && !defined(__clang__)
 #pragma GCC push_options
 #pragma GCC optimize("fp-contract=off")
#endif

namespace xtc::spatial::retarget_detail
{
using Z=std::complex<float>;
// The bins after the last whole vector (Nyquist). Written out because a pragma
// here cannot reach the products inside std::complex's operator*.
inline void tailAdd(Z& output,Z x,Z h)noexcept
{
 #if defined(__clang__)
    #pragma clang fp contract(off)
 #endif
    const float real=x.real()*h.real()-x.imag()*h.imag(),imaginary=x.real()*h.imag()+x.imag()*h.real();
    output={output.real()+real,output.imag()+imaginary};
}
inline bool supportsWide()noexcept
{
 #if defined(_MSC_VER) && defined(_M_X64)
    int info[4]{};__cpuid(info,1);
    if((info[2]&((1<<27)|(1<<28)))!=((1<<27)|(1<<28)))return false;
    return (_xgetbv(0)&6)==6; // OS saves both XMM and YMM state.
 #elif defined(__GNUC__) && defined(__x86_64__)
    return __builtin_cpu_supports("avx");
 #elif defined(__aarch64__)
    return true; // Advanced SIMD is part of the AArch64 baseline.
 #else
    return false;
 #endif
}
#if defined(_M_X64) || defined(__x86_64__)
SPARC_RETARGET_AVX_INLINE __m256 wideSign()noexcept
{return _mm256_castsi256_ps(_mm256_setr_epi32(std::numeric_limits<int>::min(),0,std::numeric_limits<int>::min(),0,std::numeric_limits<int>::min(),0,std::numeric_limits<int>::min(),0));}
SPARC_RETARGET_AVX_INLINE __m256 wideMultiply(__m256 real,__m256 imaginary,__m256 h,__m256 sign)noexcept
{return _mm256_add_ps(_mm256_mul_ps(real,h),_mm256_xor_ps(_mm256_mul_ps(imaginary,_mm256_permute_ps(h,_MM_SHUFFLE(2,3,0,1))),sign));}
SPARC_RETARGET_AVX_INLINE void wideAdd(Z* output,int k,__m256 value)noexcept
{auto* target=reinterpret_cast<float*>(output+k);_mm256_storeu_ps(target,_mm256_add_ps(_mm256_loadu_ps(target),value));}
SPARC_RETARGET_AVX inline void stereoWide(Z* left,Z* right,const Z* x,const Z* hl,const Z* hr,int count)noexcept
{
    const auto sign=wideSign();
    int k=0;
    for(;k+3<count;k+=4)
    {
        const auto a=_mm256_loadu_ps(reinterpret_cast<const float*>(x+k));
        const auto re=_mm256_permute_ps(a,_MM_SHUFFLE(2,2,0,0)),im=_mm256_permute_ps(a,_MM_SHUFFLE(3,3,1,1));
        const auto l=_mm256_loadu_ps(reinterpret_cast<const float*>(hl+k)),r=_mm256_loadu_ps(reinterpret_cast<const float*>(hr+k));
        const auto lp=_mm256_add_ps(_mm256_mul_ps(re,l),_mm256_xor_ps(_mm256_mul_ps(im,_mm256_permute_ps(l,_MM_SHUFFLE(2,3,0,1))),sign));
        const auto rp=_mm256_add_ps(_mm256_mul_ps(re,r),_mm256_xor_ps(_mm256_mul_ps(im,_mm256_permute_ps(r,_MM_SHUFFLE(2,3,0,1))),sign));
        auto* lo=reinterpret_cast<float*>(left+k);auto* ro=reinterpret_cast<float*>(right+k);
        _mm256_storeu_ps(lo,_mm256_add_ps(_mm256_loadu_ps(lo),lp));
        _mm256_storeu_ps(ro,_mm256_add_ps(_mm256_loadu_ps(ro),rp));
    }
    _mm256_zeroupper();
    for(;k<count;++k){tailAdd(left[k],x[k],hl[k]);tailAdd(right[k],x[k],hr[k]);}
}

template<bool previous>
SPARC_RETARGET_AVX inline void fadeWide(Z* nl,Z* nr,Z* ol,Z* oright,Z* pl,Z* pr,
    const Z* x,const Z* xp,const Z* hl,const Z* hr,const Z* oldl,const Z* oldr,int count)noexcept
{
    const auto sign=wideSign();
    int k=0;
    for(;k+3<count;k+=4)
    {
        const auto a=_mm256_loadu_ps(reinterpret_cast<const float*>(x+k));
        const auto re=_mm256_permute_ps(a,_MM_SHUFFLE(2,2,0,0)),im=_mm256_permute_ps(a,_MM_SHUFFLE(3,3,1,1));
        const auto l=_mm256_loadu_ps(reinterpret_cast<const float*>(hl+k)),r=_mm256_loadu_ps(reinterpret_cast<const float*>(hr+k));
        const auto oldL=_mm256_loadu_ps(reinterpret_cast<const float*>(oldl+k)),oldR=_mm256_loadu_ps(reinterpret_cast<const float*>(oldr+k));
        wideAdd(nl,k,wideMultiply(re,im,l,sign));wideAdd(nr,k,wideMultiply(re,im,r,sign));
        wideAdd(ol,k,wideMultiply(re,im,oldL,sign));wideAdd(oright,k,wideMultiply(re,im,oldR,sign));
        if constexpr(previous)
        {
            const auto aPrevious=_mm256_loadu_ps(reinterpret_cast<const float*>(xp+k));
            const auto real=_mm256_permute_ps(aPrevious,_MM_SHUFFLE(2,2,0,0));
            const auto imag=_mm256_permute_ps(aPrevious,_MM_SHUFFLE(3,3,1,1));
            wideAdd(pl,k,wideMultiply(real,imag,l,sign));wideAdd(pr,k,wideMultiply(real,imag,r,sign));
        }
    }
    _mm256_zeroupper();
    for(;k<count;++k)
    {
        tailAdd(nl[k],x[k],hl[k]);tailAdd(nr[k],x[k],hr[k]);tailAdd(ol[k],x[k],oldl[k]);tailAdd(oright[k],x[k],oldr[k]);
        if constexpr(previous){tailAdd(pl[k],xp[k],hl[k]);tailAdd(pr[k],xp[k],hr[k]);}
    }
}

template<bool previous>
inline void fadeNarrow(Z* nl,Z* nr,Z* ol,Z* oright,Z* pl,Z* pr,
    const Z* x,const Z* xp,const Z* hl,const Z* hr,const Z* oldl,const Z* oldr,int count)noexcept
{
    const auto sign=_mm_castsi128_ps(_mm_set_epi32(0,std::numeric_limits<int>::min(),0,std::numeric_limits<int>::min()));
    int k=0;
    for(;k+1<count;k+=2)
    {
        const auto a=_mm_loadu_ps(reinterpret_cast<const float*>(x+k));
        const auto re=_mm_shuffle_ps(a,a,_MM_SHUFFLE(2,2,0,0)),im=_mm_shuffle_ps(a,a,_MM_SHUFFLE(3,3,1,1));
        const auto l=_mm_loadu_ps(reinterpret_cast<const float*>(hl+k)),r=_mm_loadu_ps(reinterpret_cast<const float*>(hr+k));
        const auto oldL=_mm_loadu_ps(reinterpret_cast<const float*>(oldl+k)),oldR=_mm_loadu_ps(reinterpret_cast<const float*>(oldr+k));
        const auto multiply=[&](__m128 real,__m128 imaginary,__m128 h)
        {return _mm_add_ps(_mm_mul_ps(real,h),_mm_xor_ps(_mm_mul_ps(imaginary,_mm_shuffle_ps(h,h,_MM_SHUFFLE(2,3,0,1))),sign));};
        const auto add=[&](Z* output,__m128 value)
        {auto* target=reinterpret_cast<float*>(output+k);_mm_storeu_ps(target,_mm_add_ps(_mm_loadu_ps(target),value));};
        add(nl,multiply(re,im,l));add(nr,multiply(re,im,r));add(ol,multiply(re,im,oldL));add(oright,multiply(re,im,oldR));
        if constexpr(previous)
        {
            const auto aPrevious=_mm_loadu_ps(reinterpret_cast<const float*>(xp+k));
            const auto real=_mm_shuffle_ps(aPrevious,aPrevious,_MM_SHUFFLE(2,2,0,0));
            const auto imag=_mm_shuffle_ps(aPrevious,aPrevious,_MM_SHUFFLE(3,3,1,1));
            add(pl,multiply(real,imag,l));add(pr,multiply(real,imag,r));
        }
    }
    for(;k<count;++k)
    {
        tailAdd(nl[k],x[k],hl[k]);tailAdd(nr[k],x[k],hr[k]);tailAdd(ol[k],x[k],oldl[k]);tailAdd(oright[k],x[k],oldr[k]);
        if constexpr(previous){tailAdd(pl[k],xp[k],hl[k]);tailAdd(pr[k],xp[k],hr[k]);}
    }
}
#elif defined(__aarch64__)
// One excitation pair, split once and shared by every response it drives.
// imaginary holds {-im,im} per bin: (-a)*b rounds exactly like -(a*b).
struct WideInput{float32x4_t real,imaginary;};
inline float32x4_t wideLoad(const Z* source)noexcept{return vld1q_f32(reinterpret_cast<const float*>(source));}
inline WideInput wideSplit(const Z* source)noexcept
{
    const auto a=wideLoad(source);
    const auto sign=vreinterpretq_u32_u64(vdupq_n_u64(0x80000000u));
    return {vtrn1q_f32(a,a),vreinterpretq_f32_u32(veorq_u32(vreinterpretq_u32_f32(vtrn2q_f32(a,a)),sign))};
}
// Vector operators, not vmulq/vaddq: those are functions of arm_neon.h, out of
// the pragma's reach (they fuse under -ffp-contract=fast-honor-pragmas).
inline void wideAdd(Z* output,const WideInput& x,float32x4_t h)noexcept
{
 #if defined(__clang__)
    #pragma clang fp contract(off)
 #endif
    const float32x4_t product=x.real*h+x.imaginary*vrev64q_f32(h);
    vst1q_f32(reinterpret_cast<float*>(output),wideLoad(output)+product);
}
inline void stereoWide(Z* left,Z* right,const Z* x,const Z* hl,const Z* hr,int count)noexcept
{
    int k=0;
    for(;k+1<count;k+=2)
    {
        const auto a=wideSplit(x+k);
        wideAdd(left+k,a,wideLoad(hl+k));wideAdd(right+k,a,wideLoad(hr+k));
    }
    for(;k<count;++k){tailAdd(left[k],x[k],hl[k]);tailAdd(right[k],x[k],hr[k]);}
}

template<bool previous>
inline void fadeWide(Z* nl,Z* nr,Z* ol,Z* oright,Z* pl,Z* pr,
    const Z* x,const Z* xp,const Z* hl,const Z* hr,const Z* oldl,const Z* oldr,int count)noexcept
{
    int k=0;
    for(;k+1<count;k+=2)
    {
        const auto a=wideSplit(x+k);
        const auto l=wideLoad(hl+k),r=wideLoad(hr+k);
        wideAdd(nl+k,a,l);wideAdd(nr+k,a,r);
        wideAdd(ol+k,a,wideLoad(oldl+k));wideAdd(oright+k,a,wideLoad(oldr+k));
        if constexpr(previous){const auto b=wideSplit(xp+k);wideAdd(pl+k,b,l);wideAdd(pr+k,b,r);}
    }
    for(;k<count;++k)
    {
        tailAdd(nl[k],x[k],hl[k]);tailAdd(nr[k],x[k],hr[k]);tailAdd(ol[k],x[k],oldl[k]);tailAdd(oright[k],x[k],oldr[k]);
        if constexpr(previous){tailAdd(pl[k],xp[k],hl[k]);tailAdd(pr[k],xp[k],hr[k]);}
    }
}
#endif
}
#if defined(__GNUC__) && !defined(__clang__)
 #pragma GCC pop_options
#endif
#if defined(SPARC_RETARGET_AVX)
 #undef SPARC_RETARGET_AVX
 #undef SPARC_RETARGET_AVX_INLINE
#endif
