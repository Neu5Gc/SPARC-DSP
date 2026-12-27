#include "Fine32DynamicRenderer.h"
#include <algorithm>
#include <cmath>
#include <complex>
#include <cstring>
#include <numeric>
#ifdef __AVX2__
#include <immintrin.h>
#endif

namespace xtc::spatial
{
#ifdef _MSC_VER
#pragma float_control(precise,on,push)
#endif
namespace
{
constexpr int taps=Fine32PackedBank::taps;
constexpr double pi=3.14159265358979323846;
// 2 * firwin(65, .5, Kaiser(8)). Even phase has just one nonzero tap.
constexpr float centre=1.000017224f;
constexpr float odd[32]={
    -0.0001083018025f,0.0003431424990f,-0.0008045884032f,0.001613337166f,
    -0.002923764618f,0.004927940241f,-0.007862649689f,0.01202419585f,
    -0.01780068353f,0.02574276387f,-0.03672303113f,0.05232152413f,
    -0.07588631730f,0.1161516876f,-0.2053325419f,0.6343086753f,
    0.6343086753f,-0.2053325419f,0.1161516876f,-0.07588631730f,
    0.05232152413f,-0.03672303113f,0.02574276387f,-0.01780068353f,
    0.01202419585f,-0.007862649689f,0.004927940241f,-0.002923764618f,
    0.001613337166f,-0.0008045884032f,0.0003431424990f,-0.0001083018025f
};

std::uint16_t pack(float x) noexcept
{
    // Finite, range-checked binary32 -> binary16, round ties to even.
    std::uint32_t bits;
    std::memcpy(&bits,&x,4);
    const unsigned sign=(bits>>16)&0x8000;
    bits&=0x7fffffff;
    if(bits<0x38800000)
    {
        const float shifted=std::abs(x)+.5f;
        std::memcpy(&bits,&shifted,4);
        return std::uint16_t(sign|(bits-0x3f000000));
    }
    return std::uint16_t(sign|((bits-0x38000000+4095+((bits>>13)&1))>>13));
}

#ifndef __AVX2__
// One shared table, built before rendering. No per-instance FP32 bank.
const auto decoded=[]()
{
    std::array<float,65536> result{};
    for(unsigned h=0;h<0x7c00;++h)
    {
        const unsigned bits=(h<<13)+0x38000000U;
        float x;
        std::memcpy(&x,&bits,4);
        if(h<1024)x=h*0x1p-24f;
        result[h]=x;
        result[h+32768]=-x;
    }
    return result;
}();
#else
float sum(__m256 v) noexcept
{
    auto t=_mm_add_ps(_mm256_castps256_ps128(v),_mm256_extractf128_ps(v,1));
    t=_mm_hadd_ps(t,t);
    return _mm_cvtss_f32(_mm_hadd_ps(t,t));
}
#endif

// Three radix-2 transforms of length 128. Only 4..16 kHz enters the
// curvature score. Keep the FFT and all temporary storage off the audio path.
using Complex=std::complex<double>;
using Spectrum=std::array<Complex,129>;
struct Curvature
{
    Complex root[taps];
    Curvature()
    {
        for(int i=0;i<taps;++i)root[i]=std::polar(1.,-2*pi*i/taps);
    }
    Spectrum spectrum(const float* x) const
    {
        Spectrum result{};
        for(int r=0;r<3;++r)
        {
            Complex a[128];
            for(int i=0,j=0;i<128;++i)
            {
                a[j]=x[3*i+r];
                int bit=64;
                while(bit && (j&bit)){j^=bit;bit>>=1;}
                j^=bit;
            }
            for(int n=2;n<=128;n*=2)
                for(int base=0;base<128;base+=n)
                    for(int j=0;j<n/2;++j)
                    {
                        auto& u=a[base+j];
                        auto& v=a[base+j+n/2];
                        const auto t=v*root[j*(taps/n)];
                        v=u-t;
                        u+=t;
                    }
            for(int k=32;k<=128;++k)result[k]+=a[k%128]*root[k*r];
        }
        return result;
    }
};

int ring(double el,double step)
{
    return std::max(1,int(std::ceil(std::cos(el*pi/180)*360/step-1e-9)));
}

double wrap(double x) noexcept {return x-360*std::floor((x+180)/360);}
double limit(double x) noexcept {return std::clamp(x,-.28,.28);}

// Keep fractional-delay rounding identical across scalar and FMA builds.
float interpolateDelay(float a,float b,float f) noexcept
{
    return (1-f)*a+f*b;
}
}

std::size_t Fine32PackedBank::bytes() const noexcept
{
    return cells.capacity()*sizeof(Cell)+map.capacity()*sizeof(Stencil);
}

std::shared_ptr<const Fine32PackedBank> Fine32PackedBank::create(const Query& query)
{
    if(!query)return {};
    auto bank=std::shared_ptr<Fine32PackedBank>(new Fine32PackedBank);
    static_assert(sizeof(Cell)==1544 && sizeof(Stencil)==24);
    std::array<int,122> coarse{};
    for(int r=0;r<121;++r)coarse[r+1]=coarse[r]+ring(1.5*r-90,1.5);
    for(int r=0;r<rows;++r)bank->offset[r+1]=bank->offset[r]+ring(.75*r-90,.75);

    std::vector<Response> base(coarse.back());
    bank->cells.reserve(base.size()+extra);
    bank->map.resize(bank->offset.back());
    auto sample=[&](double az,double el,Response& v)
    {
        if(!query(az,el,v))return false;
        for(float d:v.delay)if(!(d>=18 && d<105))return false;
        for(auto& ear:v.h)for(float x:ear)if(!(std::abs(x)<=65504))return false;
        return true;
    };
    auto encode=[](const Response& v)
    {
        Cell c;
        for(int e=0;e<2;++e)
        {
            c.delay[e]=v.delay[e];
            for(int k=0;k<taps;++k)c.h[e][k]=pack(v.h[e][taps-1-k]);
        }
        return c;
    };
    for(int r=0;r<121;++r)
    {
        const int n=coarse[r+1]-coarse[r];
        for(int i=0;i<n;++i)
        {
            auto& v=base[coarse[r]+i];
            if(!sample(360.*i/n,1.5*r-90,v))return {};
            bank->cells.push_back(encode(v));
        }
    }

    // Every virtual node starts as a four-point coarse stencil. Replace
    // the highest normalized complex residuals with exact dense responses.
    Curvature fft;
    std::vector<double> risk(bank->map.size());
    std::vector<Cell> dense;
    dense.reserve(bank->map.size());
    for(int r=0;r<rows;++r)
    {
        const int n=bank->offset[r+1]-bank->offset[r];
        for(int i=0;i<n;++i)
        {
            const int index=bank->offset[r]+i;
            auto& st=bank->map[index];
            Response v{};
            if(!sample(360.*i/n,.75*r-90,v))return {};
            const int row=std::min(119,r/2);
            const double f=r*.5-row;
            for(int a=0;a<2;++a)
            {
                const int count=coarse[row+a+1]-coarse[row+a];
                const double t=double(i)*count/n;
                for(int b=0;b<2;++b)
                {
                    st.id[2*a+b]=std::uint16_t(coarse[row+a]+(int(t)+b)%count);
                    st.weight[2*a+b]=float((a?f:1-f)*(b?t-int(t):1-(t-int(t))));
                }
            }
            for(int e=0;e<2;++e)
            {
                float residual[taps];
                for(int k=0;k<taps;++k)
                {
                    double interpolated=0;
                    for(int j=0;j<4;++j)
                        interpolated+=double(st.weight[j])*base[st.id[j]].h[e][k];
                    residual[k]=float(v.h[e][k]-interpolated);
                }
                const auto truth=fft.spectrum(v.h[e]),error=fft.spectrum(residual);
                for(int k=32;k<=128;++k)
                    risk[index]=std::max(risk[index],std::abs(error[k])/(std::abs(truth[k])+1e-9));
            }
            dense.push_back(encode(v));
        }
    }
    std::vector<int> order(risk.size());
    std::iota(order.begin(),order.end(),0);
    std::stable_sort(order.begin(),order.end(),[&](int i,int j){return risk[i]>risk[j];});
    std::sort(order.begin(),order.begin()+extra);
    for(int j=0;j<extra;++j)
    {
        const int i=order[j];
        bank->map[i]={{std::uint16_t(bank->cells.size()),0,0,0},{1,0,0,0}};
        bank->cells.push_back(dense[i]);
    }
    return bank;
}

bool Fine32DynamicRenderer::prepare(const Fine32PackedBank& b,int rate,int block,Tracking mode) noexcept
{
    if(rate!=48000 || block!=blockSize)return false;
    bank=&b;
    tracking=mode;
    config={};
    reset();
    return true;
}

bool Fine32DynamicRenderer::setConfig(const Config& poses) noexcept
{
    for(auto p:poses)
        if(!(std::abs(p.az)<=1e9 && std::abs(p.el)<=90))return false;
    config=poses;
    return true;
}

void Fine32DynamicRenderer::reset() noexcept
{
    std::memset(input,0,sizeof(input));
    std::memset(history,0,sizeof(history));
    pos=0;
    primed=false;
    filtered=velocity={};
}

void Fine32DynamicRenderer::lookup(Response& dst,Pose p,int ear) const noexcept
{
    const double row=(p.el+90)/.75;
    const int j=std::min(int(row),Fine32PackedBank::rows-2);
    const double frac=p.az/360-std::floor(p.az/360);
    const Fine32PackedBank::Cell* ptr[16];
    float g[16];
    int used=0;
    for(int a=0;a<2;++a)
    {
        const int start=bank->offset[j+a],n=bank->offset[j+a+1]-start;
        const double t=frac*n;
        const int i=std::min(int(t),n-1);
        for(int b=0;b<2;++b)
        {
            const auto& st=bank->map[start+(i+b)%n];
            const float w=float((a?row-j:1-(row-j))*(b?t-i:1-(t-i)));
            for(int l=0;l<4;++l)
            {
                const float weight=w*st.weight[l];
                if(weight==0)continue;
                const auto* cell=&bank->cells[st.id[l]];
                int m=0;
                while(m<used && ptr[m]!=cell)++m;
                if(m<used)g[m]+=weight;
                else {ptr[used]=cell;g[used++]=weight;}
            }
        }
    }
    if(ear<0)
    {
        for(int e=0;e<2;++e)
        {
            float d=0;
            for(int i=0;i<used;++i)d+=ptr[i]->delay[e]*g[i];
            dst.delay[e]=d;
        }
        return;
    }
#ifdef __AVX2__
    for(int k=0;k<taps;k+=8)
    {
        auto v=_mm256_setzero_ps();
        for(int i=0;i<used;++i)
        {
            auto h=_mm_loadu_si128(reinterpret_cast<const __m128i*>(ptr[i]->h[ear]+k));
            v=_mm256_fmadd_ps(_mm256_set1_ps(g[i]),_mm256_cvtph_ps(h),v);
        }
        _mm256_storeu_ps(dst.h[ear]+k,v);
    }
#else
    std::fill_n(dst.h[ear],taps,0.f);
    for(int i=0;i<used;++i)
        for(int k=0;k<taps;++k)dst.h[ear][k]+=g[i]*decoded[ptr[i]->h[ear][k]];
#endif
}

#ifdef _MSC_VER
#pragma float_control(pop)
#pragma float_control(precise,off,push)
#endif

float Fine32DynamicRenderer::delayed(int ear,float delay) const noexcept
{
    float x=2*delay; int k=int(x);float t=x-k;
    const float w[]={-t*(1-t)*(2-t)/6,(1+t)*(1-t)*(2-t)/2,
                     (1+t)*t*(2-t)/2,-(1+t)*t*(1-t)/6};
    // Even branch of this halfband filter is a single central tap.
    int even=(k-1)&1;
    unsigned u=pos-unsigned((k+even-1)/2);
    float y=centre*(w[even]*history[ear][u&127u]+w[even+2]*history[ear][(u-1)&127u]);
    int a=1-even;
    // Mirrored history gives two contiguous windows (lag decreases with i).
    unsigned first=(pos-unsigned((k+a-1+63-32)/2)-1)&127u;
    const float* q=history[ear]+first;
#ifdef __AVX2__
    __m256 X=_mm256_setzero_ps(),Y=X;
    for(int i=0;i<32;i+=8){
        auto c=_mm256_loadu_ps(odd+i);
        X=_mm256_fmadd_ps(c,_mm256_loadu_ps(q+1+i),X);
        Y=_mm256_fmadd_ps(c,_mm256_loadu_ps(q+i),Y);
    }
    return y+w[a]*sum(X)+w[a+2]*sum(Y);
#else
    float x0=0,x1=0;
    for(int i=0;i<32;++i)
    {
        x0+=odd[i]*q[i+1];
        x1+=odd[i]*q[i];
    }
    return y+w[a]*x0+w[a+2]*x1;
#endif
}

void Fine32DynamicRenderer::fetch(Response& dst,Pose now,Pose before) noexcept
{
    if(tracking==Tracking::sparseSensor)
    {
        if(!primed)filtered=now;
        velocity.az=.8*velocity.az+.2*limit(.14*wrap(now.az-filtered.az));
        velocity.el=.8*velocity.el+.2*limit(.14*(now.el-filtered.el));
        filtered.az=wrap(filtered.az+velocity.az);
        filtered.el=std::clamp(filtered.el+velocity.el,-90.,90.);
        now=filtered;
    }
    else
    {
        const double az=limit(wrap(now.az-before.az)),el=limit(now.el-before.el);
        velocity.az=primed?.3*velocity.az+.7*az:az;
        velocity.el=primed?.3*velocity.el+.7*el:el;
    }
    primed=true;
    // Keep physical delay at the current pose. Predict only the aligned body.
    lookup(dst,now,-1);
    for(int ear=0;ear<2;++ear)
    {
        const double steps=dst.delay[ear]/step;
        lookup(dst,{now.az+steps*velocity.az,
                    std::clamp(now.el+steps*velocity.el,-90.,90.)},ear);
    }
}

void Fine32DynamicRenderer::process(const float* mono,float* stereo) noexcept
{
    if(!bank){std::fill_n(stereo,2*blockSize,0.f);return;}
    std::memcpy(input+taps,mono,blockSize*sizeof(float));
    if(!primed)fetch(edge[0],config[0],{2*config[0].az-config[1].az,2*config[0].el-config[1].el});
    for(int j=0;j<4;++j)
    {
        auto& a=edge[j&1];
        auto& b=edge[(j+1)&1];
        fetch(b,config[j+1],config[j]);
#ifndef __AVX2__
        alignas(64) float values[2][step];
        for(int e=0;e<2;++e)
        {
            alignas(64) float u[step]{},v[step]{};
            for(int k=0;k<taps;k+=4)
            {
                const float* x=input+j*step+1+k;
                const float* l=a.h[e]+k;
                const float* r=b.h[e]+k;
                for(int i=0;i<step;++i)
                {
                    u[i]+=(x[i]*l[0]+x[i+1]*l[1])+(x[i+2]*l[2]+x[i+3]*l[3]);
                    v[i]+=(x[i]*r[0]+x[i+1]*r[1])+(x[i+2]*r[2]+x[i+3]*r[3]);
                }
            }
            for(int i=0;i<step;++i)
            {
                const float f=float(i)/step;
                values[e][i]=(1-f)*u[i]+f*v[i];
            }
        }
#endif
        for(int i=0;i<step;++i,++pos)
        {
            const int n=j*step+i;
            const float f=float(i)/step;
            for(int ear=0;ear<2;++ear)
            {
#ifdef __AVX2__
                __m256 u=_mm256_setzero_ps(),v=u,x=u,y=u;
                for(int k=0;k<taps;k+=16)
                {
                    const auto z=_mm256_loadu_ps(input+n+1+k);
                    const auto r=_mm256_loadu_ps(input+n+9+k);
                    u=_mm256_fmadd_ps(z,_mm256_loadu_ps(a.h[ear]+k),u);
                    v=_mm256_fmadd_ps(z,_mm256_loadu_ps(b.h[ear]+k),v);
                    x=_mm256_fmadd_ps(r,_mm256_loadu_ps(a.h[ear]+k+8),x);
                    y=_mm256_fmadd_ps(r,_mm256_loadu_ps(b.h[ear]+k+8),y);
                }
                const float value=(1-f)*sum(_mm256_add_ps(u,x))+f*sum(_mm256_add_ps(v,y));
#else
                const float value=values[ear][i];
#endif
                const unsigned p=pos&127u;
                history[ear][p]=history[ear][p+128]=value;
                stereo[2*n+ear]=delayed(ear,interpolateDelay(a.delay[ear],b.delay[ear],f));
            }
        }
    }
    std::memmove(input,input+blockSize,taps*sizeof(float));
}
#ifdef _MSC_VER
#pragma float_control(pop)
#endif
}
