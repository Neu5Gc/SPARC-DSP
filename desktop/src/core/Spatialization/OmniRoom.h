#pragma once
#include "ListeningPlan.h"
#include <algorithm>
#include <cmath>
#include <vector>

namespace xtc::spatial
{
// Control-thread only. One common correction for both ears preserves ITD/ILD.
// Levels are gated direct-response SPL from the same seat, 125 Hz to 8 kHz.
struct OmniRoom
{
    static bool measure(ListeningPlan& plan,const std::vector<std::pair<double,double>>& response)
    {
        std::array<float,7> levels{};
        for(int i=0;i<7;++i)
        {
            double sum=0;
            int count=0;
            for(auto [hz,db]:response)
            {
                if(!std::isfinite(hz)||!std::isfinite(db)||hz<=0)return false;
                if(std::abs(std::log2(hz/(125<<i)))<=.25){sum+=db;++count;}
            }
            if(!count)return false;
            levels[i]=float(sum/count);
        }
        const float reference=levels[3];
        for(auto& db:levels){db-=reference;if(!(std::abs(db)<=120))return false;}
        plan.omniDb=levels;
        plan.calibrated=true;
        return true;
    }

    // Cascaded octave peaking filters. Limit inversion of deep seat nulls.
    static void equalise(std::vector<float>& ir,const ListeningPlan& plan,float slope)
    {
        constexpr double pi=3.141592653589793;
        for(int i=0;i<7;++i)
        {
            const double gain=std::clamp(-.72*plan.omniDb[i]-slope*std::max(0,i-3),-6.,2.);
            if(std::abs(gain)<1e-6)continue;
            const double w=2*pi*(125<<i)/48000., A=std::pow(10.,gain/40.);
            const double alpha=std::sin(w)/2.8, norm=1/(1+alpha/A);
            const double b0=(1+alpha*A)*norm,b1=-2*std::cos(w)*norm,b2=(1-alpha*A)*norm,a2=(1-alpha/A)*norm;
            double z1=0,z2=0;
            for(auto& x:ir)
            {
                const double y=x*b0+z1;
                z1=b1*(x-y)+z2;
                z2=b2*x-a2*y;
                x=float(y);
            }
        }
    }

    // Unlabelled measured BRIRs use the same crossfades as the room EQ.
    static void shape(std::vector<float>& ir,const ListeningPlan& plan,int onset,
                      std::array<std::vector<float>,3>* split=nullptr)
    {
        if(plan.room==ListeningPlan::original||!plan.calibrated||!plan.valid()||ir.empty())return;
        constexpr float early[]={.55f,.84f,1.f},late[]={.32f,.72f,1.08f};
        constexpr float slope[]={1.5f,1.f,.65f};
        if(split)for(auto& part:*split)part.resize(ir.size());
        auto diffuse=ir;
        equalise(ir,plan,0);
        equalise(diffuse,plan,slope[plan.preset]);
        for(int n=0;n<int(ir.size());++n)
        {
            const float ms=(n-onset)/48.f;
            const float a=std::clamp((ms-3)/3,0.f,1.f);
            const float b=std::clamp((ms-55)/25,0.f,1.f);
            const float gain=(1-b)*early[plan.preset]+b*late[plan.preset];
            if(split)
            {
                (*split)[0][n]=ir[n]*(1-a);
                (*split)[1][n]=diffuse[n]*(a*(1-b)*early[plan.preset]);
                (*split)[2][n]=diffuse[n]*(a*b*late[plan.preset]);
            }
            ir[n]=ir[n]*(1-a)+diffuse[n]*(a*gain);
        }
    }

    static void join(std::vector<float>& designed,const std::vector<float>& measured,int onset)
    {
        designed.resize(std::max(designed.size(),measured.size()));
        for(int n=0;n<int(designed.size());++n)
        {
            const float blend=std::clamp((n-onset-1440)/960.f,0.f,1.f);
            designed[n]=designed[n]*(1-blend)+(n<int(measured.size())?measured[n]:0.f)*blend;
        }
    }
};
}
