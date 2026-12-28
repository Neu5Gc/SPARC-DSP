#pragma once
#include <algorithm>
#include <cmath>
#include <complex>
#include <cstring>

// One owner, planar 128-frame hops, fixed order in EnvelopingBus.
// A periodic Hann squared sums to 3 at 87.5% overlap.
#include "ListeningPlan.h"
namespace xtc::spatial {
class Enveloping21chUpmixer {
    using C=std::complex<float>;
    static constexpr int N=1024,H=128;
    static constexpr float pi=3.14159265359f;
    C roots[N/2], buses[22][N], route[2][9][N/2+1];
    int rev[N];
    float win[N], band[N/2+1], hist[2][N], ola[22][N];
    float target=.82f, amount=.82f;
    float lateral[9][N/2+1];
    bool ready=false;
    static constexpr int dest[2][9]={{19,3,5,7,12,14,10,16,9},
                                      {20,4,6,8,13,15,11,17,18}};
    void fft(C* x,bool inverse) const noexcept {
        for(int i=0;i<N;i++) if(i<rev[i]) std::swap(x[i],x[rev[i]]);
        for(int h=1;h<N;h*=2)
            for(int i=0;i<N;i+=2*h)
                for(int j=0;j<h;j++){
                    C w=roots[j*(N/(2*h))];
                    C a=x[i+j], b=x[i+j+h]*(inverse?std::conj(w):w);
                    x[i+j]=a+b; x[i+j+h]=a-b;
                }
    }
    static float clean(float v) noexcept {
        return std::isfinite(v)?std::clamp(v,-16.f,16.f):0.f;
    }
public:
    static constexpr int latencySamples=N-H;
    bool prepare(int rate=48000) noexcept {
        ready=false;
        if(rate!=48000)return false;
        for(int i=0;i<N;i++){
            rev[i]=0;
            for(int j=0;j<10;j++) rev[i]=2*rev[i]+((i>>j)&1);
            win[i]=.5f-.5f*cosf(2*pi*i/N);
            if(i<N/2)roots[i]=std::polar(1.f,-2*pi*i/N);
        }
        // Analytic steering prior, independent of any personal BRIR bank.
        for(int k=0;k<=N/2;k++){
            C weights[9];
            float energy=0;
            const float t=std::log2(1.f+.09f*k);
            for(int j=0;j<9;++j){
                float a=(j<3?1.f:.61f)*(.85f+.25f*std::cos(t*(3.6f+.3f*j)+j*2.4f));
                a*=j==0?1.3f:j==1?1.6f:1.f;
                float phase=(1-2*(j%2))*(1.55f+1.42f*std::sin(t*(2+j*.61f)+j))-2*pi*k*(7+2*j)/N;
                weights[j]=std::polar(a,phase);
                energy+=a*a;
            }
            for(auto& w:weights)w/=std::sqrt(energy);
            float u=(k-27.f)/7.f;
            band[k]=std::clamp((k-3)*.20f,0.f,1.f)*(1-.57f*expf(-u*u));
            float power=0;
            for(int j=0;j<9;j++){
                float g=j==0?1.13f:j==1?1.04f:j==2?1.06f:.87f;
                lateral[j][k]=g;
                power+=g*g*std::norm(weights[j]);
                route[0][j][k]=route[1][j][k]=weights[j];
            }
            for(auto& row:lateral)row[k]=row[k]/sqrtf(power)-1;
        }
        ready=true; reset(); return true;
    }
    bool setConfig(bool immersive,int content=0,int sendPercent=100) noexcept {
        target=(std::clamp(sendPercent,50,100)*.01f)*(immersive?.82f:.735f)*(content==1?.82f:content==2?.68f:1.f); return true;
    }
    void reset() noexcept {
        amount=target;
        std::memset(hist,0,sizeof hist); std::memset(ola,0,sizeof ola);
    }
    bool process(const float* l,const float* r,float* out) noexcept {
        if(!ready||!l||!r||!out)return false;
        amount+=.12f*(target-amount);
        float tilt=.28f+.72f*std::clamp((.82f-amount)*(1.f/.085f),0.f,1.f);
        float peak=0, total=0;
        for(int s=0;s<2;s++){
            float* x=hist[s];
            std::memmove(x,x+H,(N-H)*sizeof(float));
            for(int i=0;i<H;i++) x[N-H+i]=clean((s?r:l)[i]);
            for(int i=0;i<N;i++){
                float v=x[i]*win[i];
                buses[s][i]=v;
                peak=std::max(peak,v*v); total+=v*v;
            }
            fft(buses[s],false);
        }
        // A sparse transient stays on the front pair to prevent pre-echo.
        float sustain=std::clamp((.32f-peak/(total+1e-24f))/.24f,0.f,1.f);
        for(int k=0;k<=N/2;k++){
            C a=buses[0][k], b=buses[1][k];
            C mid=(a+b)*.5f, side=(a-b)*.5f;
            float m=std::norm(mid), d=std::norm(side);
            float ratio=d/(m+d+1e-24f);
            float mask=std::clamp((sqrtf(ratio)-.09f)*5.2f,0.f,1.f);
            float send=sustain*amount*mask*band[k]*(1-.48f*std::clamp((k-90)*.01f,0.f,1.f));
            // Limit steering of a common image when a weak bed shares its bin.
            float share=std::min(1.f,1.48f*sqrtf(d/(m+1e-24f)));
            C lateralMid=mid*share;
            float keep=sqrtf(1-send*send*(d+m*share*share)/(m+d+1e-24f));
            float center=sustain*.28f*(1-.35f*mask)*std::clamp((k-2)*.5f,0.f,1.f);
            C anchor=mid*sqrtf(1-center*center);
            buses[0][k]=(anchor+side)*keep;
            buses[2][k]=(anchor-side)*keep;
            buses[1][k]=mid*(1.41421356f*center*keep);
            for(int j=0;j<9;j++){
                float g=send*(1+tilt*lateral[j][k]);
                C x=(lateralMid+side)*g*route[0][j][k], y=(lateralMid-side)*g*route[1][j][k];
                // Orthogonal sum/difference for the two median heights.
                buses[dest[0][j]][k]=j==8?(x+y)*.70710678f:x;
                buses[dest[1][j]][k]=j==8?(x-y)*.70710678f:y;
            }
            buses[21][k]=0;
        }
        // Two real syntheses per complex inverse FFT.
        for(int c=0;c<22;c+=2){
            auto x=buses[c], y=buses[c+1];
            for(int k=0;k<=N/2;k++){
                C iy(-y[k].imag(),y[k].real());
                if(k&&k<N/2)x[N-k]=std::conj(x[k]-iy);
                x[k]+=iy;
            }
            fft(x,true);
            for(int i=0;i<N;i++){
                C v=x[i]*(win[i]*(1.f/(3*N)));
                ola[c][i]+=v.real(); ola[c+1][i]+=v.imag();
            }
            for(int j=c;j<c+2;j++){
                if(j<21)std::copy_n(ola[j],H,out+j*H);
                std::memmove(ola[j],ola[j]+H,(N-H)*sizeof(float));
                std::fill_n(ola[j]+N-H,H,0.f);
            }
        }
        return true;
    }
};
}
