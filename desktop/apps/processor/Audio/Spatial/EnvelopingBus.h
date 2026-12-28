#pragma once
#include "Spatialization/Enveloping21chUpmixer.h"
#include "Spatialization/SpatialLayout.h"

namespace xtc::spatial
{
// Expand the rendered front pair. Delay all other bed/object contributions,
// including LFE, by exactly the transform latency plus one callback adapter hop.
class EnvelopingBus
{
    static constexpr int hop=128;
    Enveloping21chUpmixer core;
    float history[maximumVirtualChannels][1024]{};
    float pair[2][hop]{}, expanded[21*hop]{};
    int destinations[21]{}, cursor=0, channels=0;
public:
    static constexpr int delay=hop+Enveloping21chUpmixer::latencySamples;
    bool prepare(const SpatialLayout& layout,const ListeningPlan& plan) noexcept
    {
        constexpr const char* names[]={"FL","FC","FR","SL","SR","BL","BR","HFL","HFR","HFC",
            "HSL","HSR","TFL","TFR","TML","TMR","TBL","TBR","TC","FWL","FWR"};
        if(layout.channels.size()>maximumVirtualChannels)return false;
        channels=int(layout.channels.size());
        for(int j=0;j<21;++j)
        {
            destinations[j]=-1;
            for(int c=0;c<channels;++c)
                if((layout.channels[c].id==names[j]||layout.channels[c].label==names[j])&&!layout.channels[c].isLfe)destinations[j]=c;
        }
        if(destinations[0]<0||destinations[2]<0)return false;
        // Sparse layouts retain the front anchor and fold missing directions
        // onto the nearest available speaker on the same side.
        constexpr int az[]={30,0,-30,90,-90,150,-150,30,-30,0,110,-110,45,-45,90,-90,135,-135,0,60,-60};
        for(int j=0;j<21;++j)if(destinations[j]<0&&az[j])
        {
            double best=1e9;
            for(int c=0;c<channels;++c)
            {
                const auto& ch=layout.channels[c];
                if(ch.isLfe||ch.azimuthDegrees*az[j]<=0)continue;
                const double distance=std::hypot(ch.azimuthDegrees-az[j],ch.elevationDegrees-(j>=7&&j<=17?35:0));
                if(distance<best){best=distance;destinations[j]=c;}
            }
        }
        core.setConfig(plan.immersive,plan.content,plan.sendPercent);
        reset();
        return core.prepare();
    }
    void reset() noexcept
    {
        cursor=0;
        core.reset();
        std::memset(history,0,sizeof history);
        std::memset(expanded,0,sizeof expanded);
    }
    void process(juce::AudioBuffer<float>& bus,int count) noexcept
    {
        if(channels!=bus.getNumChannels())return;
        for(int n=0;n<count;++n)
        {
            const int i=cursor%hop;
            for(int c=0;c<channels;++c)
            {
                auto& old=history[c][cursor];
                const float x=bus.getSample(c,n);
                const bool front=c==destinations[0]||c==destinations[2];
                bus.setSample(c,n,front?0.f:old);
                old=std::isfinite(x)?x:0.f;
                if(front)pair[c==destinations[2]][i]=old;
            }
            for(int j=0;j<21;++j)
            {
                const auto x=expanded[j*hop+i];
                if(destinations[j]>=0)bus.addSample(destinations[j],n,x);
                else if(j==1||j==9||j==18)
                    for(int k:{0,2})bus.addSample(destinations[k],n,x*.70710678f);
            }
            cursor=(cursor+1)%delay;
            if(i==hop-1)core.process(pair[0],pair[1],expanded);
        }
    }
};
}
