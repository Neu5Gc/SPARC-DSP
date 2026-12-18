#include "DirectionalLateNetwork.h"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <stdexcept>

namespace xtc::spatial
{
namespace
{
constexpr int count=8;
constexpr double rate=48000,pi=3.14159265358979323846;
std::uint32_t next(std::uint32_t& state) noexcept
{state^=state<<13;state^=state>>17;state^=state<<5;return state;}
int parity(unsigned bits) noexcept{return (int)((bits^(bits>>1)^(bits>>2))&1);}
struct Shelf
{
    double b0=1,b1=0,a1=0,previousInput=0,previousOutput=0;
    Shelf()=default;
    Shelf(double gain,double hz)
    {
        if(gain==1)return;
        const double t=std::tan(pi*hz/rate),root=std::sqrt(gain),den=t+root;
        b0=(gain*t+root)/den;b1=(gain*t-root)/den;a1=(t-root)/den;
    }
    double process(double x) noexcept
    {const double y=b0*x+b1*previousInput-a1*previousOutput;previousInput=x;previousOutput=y;return y;}
};
}
bool validDirectionalLateRecipe(const DirectionalLateRecipe& s) noexcept
{
    if((s.damping!=DirectionalLateRecipe::Damping::convexLowpass&&s.damping!=DirectionalLateRecipe::Damping::shelvingCascade)
        ||(s.scattering!=DirectionalLateRecipe::Scattering::none&&s.scattering!=DirectionalLateRecipe::Scattering::paraunitary)
        ||s.seed<0||s.seed>1000000||s.taps<1024||s.taps>131072
        ||!std::isfinite(s.lowCrossoverHz)||!std::isfinite(s.highCrossoverHz)
        ||s.lowCrossoverHz<20||s.lowCrossoverHz>2000||s.highCrossoverHz<200
        ||s.highCrossoverHz>12000||s.lowCrossoverHz>=s.highCrossoverHz)return false;
    for(const auto& rt:s.rtSeconds)
        if(!std::all_of(rt.begin(),rt.end(),[](double x){return std::isfinite(x)&&x>=.05&&x<=3;})
            ||(s.damping==DirectionalLateRecipe::Damping::convexLowpass&&(rt[0]<rt[1]||rt[1]<rt[2])))return false;
    return true;
}
DirectionalLateDesign compileDirectionalLate(const DirectionalLateRecipe& s,const std::function<bool()>& cancelled)
{
    DirectionalLateDesign result;
    try
    {
        if(!validDirectionalLateRecipe(s))throw std::runtime_error("Invalid experimental directional Late recipe.");
        const auto checkpoint=[&]{if(cancelled&&cancelled())throw std::runtime_error("Directional Late preparation superseded.");};
        checkpoint();
        std::vector<int> primes;
        for(int n=601;n<2200;n+=2)
        {bool prime=true;for(int k=3;k*k<=n;k+=2)if(n%k==0){prime=false;break;}if(prime)primes.push_back(n);}
        std::uint32_t random=(std::uint32_t)s.seed+1u;
        std::array<double,count> signs{};for(auto& sign:signs)sign=(next(random)&1)?1.:-1.;
        const double unit=1/std::sqrt((double)count);
        for(int group=0;group<count;++group)for(int q=0;q<count;++q)
        {
            const size_t pick=next(random)%primes.size();result.delays[(size_t)group][(size_t)q]=primes[pick];
            primes[pick]=primes.back();primes.pop_back();
            const double h=(parity((unsigned)(group&q))?-1:1)*unit;
            result.mixing[(size_t)group][(size_t)q]=h*signs[(size_t)group]*signs[(size_t)q];
            result.injection[(size_t)group][(size_t)q]=h;
        }
        const bool scattering=s.scattering==DirectionalLateRecipe::Scattering::paraunitary;
        std::array<std::array<double,count>,count> left{};
        if(scattering)
        {
            result.scatteringDelays={0,3,7,13,23,37,61,89};
            if(s.meanDelayLossCompensation)
            {for(int delay:result.scatteringDelays)result.meanScatteringLossSamples+=delay;result.meanScatteringLossSamples/=count;}
            // A U D(z) U^T. Keep the transform inside each world direction.
            for(int i=0;i<count;++i)for(int k=0;k<count;++k)for(int j=0;j<count;++j)
                left[(size_t)i][(size_t)k]+=result.mixing[(size_t)i][(size_t)j]*(parity((unsigned)(j&k))?-unit:unit);
        }
        const double al=1-std::exp(-2*pi*s.lowCrossoverHz/rate),ah=1-std::exp(-2*pi*s.highCrossoverHz/rate);
        for(int q=0;q<count;++q)
        {
            checkpoint();
            std::array<std::vector<double>,count> ring;
            std::array<std::vector<double>,count> micro;
            std::array<std::array<double,3>,count> loss;
            std::array<Shelf,count> lowShelf,highShelf;
            std::array<double,count> slow{},fast{};
            size_t workspace=0;
            for(int group=0;group<count;++group)
            {
                const int length=result.delays[(size_t)group][(size_t)q];
                ring[(size_t)group].resize((size_t)length);workspace+=(size_t)length*sizeof(double);
                micro[(size_t)group].resize((size_t)result.scatteringDelays[(size_t)group]);
                workspace+=micro[(size_t)group].size()*sizeof(double);
                auto& gains=loss[(size_t)group];
                for(int band=0;band<3;++band)gains[(size_t)band]=std::pow(10.,-3*(length+result.meanScatteringLossSamples)/(rate*s.rtSeconds[(size_t)q][(size_t)band]));
                result.maximumLossBound=std::max(result.maximumLossBound,*std::max_element(gains.begin(),gains.end()));
                lowShelf[(size_t)group]=Shelf(gains[0]/gains[1],s.lowCrossoverHz);
                highShelf[(size_t)group]=Shelf(gains[1]/gains[2],s.highCrossoverHz);
            }
            result.workspaceBytes=std::max(result.workspaceBytes,workspace);
            auto& h=result.responses[(size_t)q];h.resize((size_t)s.taps);
            for(int n=0;n<s.taps;++n)
            {
                if(n%1024==0)checkpoint();
                std::array<double,count> damped{};double output=0;
                for(int group=0;group<count;++group)
                {
                    const double y=ring[(size_t)group][(size_t)(n%result.delays[(size_t)group][(size_t)q])];output+=unit*y;
                    const auto& gains=loss[(size_t)group];
                    if(s.damping==DirectionalLateRecipe::Damping::convexLowpass)
                    {
                        slow[(size_t)group]+=al*(y-slow[(size_t)group]);fast[(size_t)group]+=ah*(y-fast[(size_t)group]);
                        damped[(size_t)group]=gains[2]*y+(gains[1]-gains[2])*fast[(size_t)group]+(gains[0]-gains[1])*slow[(size_t)group];
                    }
                    else damped[(size_t)group]=gains[2]*lowShelf[(size_t)group].process(highShelf[(size_t)group].process(y));
                }
                h[(size_t)n]=(float)output;
                if(!std::isfinite(h[(size_t)n]))throw std::runtime_error("Nonfinite directional Late coefficient.");
                std::array<double,count> dispersed{};
                if(scattering)
                {
                    for(int k=0;k<count;++k)
                    {
                        double projection=0;for(int j=0;j<count;++j)projection+=(parity((unsigned)(j&k))?-unit:unit)*damped[(size_t)j];
                        const int delay=result.scatteringDelays[(size_t)k];
                        if(delay==0)dispersed[(size_t)k]=projection;
                        else
                        {auto& history=micro[(size_t)k];const auto at=(size_t)(n%delay);dispersed[(size_t)k]=history[at];history[at]=projection;}
                    }
                }
                for(int group=0;group<count;++group)
                {
                    double feedback=0;
                    if(scattering)for(int j=0;j<count;++j)feedback+=left[(size_t)group][(size_t)j]*dispersed[(size_t)j];
                    else for(int j=0;j<count;++j)feedback+=result.mixing[(size_t)group][(size_t)j]*damped[(size_t)j];
                    ring[(size_t)group][(size_t)(n%result.delays[(size_t)group][(size_t)q])]=feedback+(n==0?result.injection[(size_t)group][(size_t)q]:0.);
                }
            }
            if(std::none_of(h.begin(),h.end(),[](float x){return x!=0;}))throw std::runtime_error("Selected support contains no directional Late arrival.");
        }
        checkpoint();
        // Convex LPF: ordered nonnegative weights sum to low gain. For the
        // two stable shelves put u=tan(w/2)^2 and
        // a=(tan(pi*lowFc/rate)/tan(pi*highFc/rate))^2.
        // Positive N(u)/D(u) coefficient ratios are gl^2, gh^2 and
        // R=(gm^2+a*gl*gh)/(1+a*gm^2/(gl*gh)). For0<a<1, R lies between
        // gm^2 and gl*gh. Thus ||G||inf<=max(gl,gm,gh)<1 for ANY band order.
        // A tensor I_Q and causal U D U^T have norm1. Extra delay changes
        // decay; mean correction is approximate. No loss/RT is reordered.
        if(!(result.maximumLossBound>0&&result.maximumLossBound<1))throw std::runtime_error("Directional Late loss bound is not contractive.");
    }
    catch(const std::exception& e){result={};result.error=e.what();}
    return result;
}
}
