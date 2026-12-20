#pragma once
#include "Spatialization/SpatialConfiguration.h"
#include <array>
#include <cmath>
#include <cstdint>

namespace xtc::spatial
{
// C and D are memoryless matrices; compile their product on the control path.
// The callback owns only a fixed-size coefficient fade and never a container.
class SpatialOutputRouter
{
public:
    using Coefficients=std::array<float,32*outputRoutingWidth>;
    static bool compile(const SpatialConfiguration& configuration,Coefficients& result,juce::String& error)
    {
        SpatialConfiguration checked;
        if(!deserialise(serialise(configuration),checked,error))return false;
        for(const auto& route:checked.spatialToVirtual)
            if(route.impulseFile.isNotEmpty())
            {error="BUS1 to BUS2 FIR needs a prepared convolution stage.";return false;}
        for(const auto& route:checked.virtualToHardware)
            if(route.impulseFile.isNotEmpty())
            {error="BUS2 to Hardware FIR needs a prepared convolution stage.";return false;}
        result.fill(0);
        for(const auto& d:checked.virtualToHardware)
            for(const auto& c:checked.spatialToVirtual)
                if(c.output==d.input)result[(size_t)d.output*outputRoutingWidth+(size_t)c.input]+=d.gain*c.gain;
        for(float value:result)if(!std::isfinite(value)){error="Output matrix gain overflowed.";return false;}
        error.clear();return true;
    }
    void install(const Coefficients& next,bool fade) noexcept
    {
        for(size_t i=0;i<target.size();++i)previous[i]=previous[i]*(1-mix)+target[i]*mix;
        target=next;mix=enabled&&fade?0.0f:1.0f;enabled=true;
        activeCount=0;
        for(size_t i=0;i<target.size();++i)
            if(previous[i]!=0.0f||target[i]!=0.0f)active[activeCount++]=(std::uint16_t)i;
    }
    bool isEnabled() const noexcept {return enabled;}
    void disable() noexcept {enabled=false;}
    void render(const std::array<float,outputRoutingWidth>& source,float* const* output,int channels,int sample,float step) noexcept
    {
        mix=std::min(1.0f,mix+step);
        const auto outputs=std::min(32,channels);
        for(int o=0;o<outputs;++o)output[o][sample]=0.0f;
        for(size_t route=0;route<activeCount;++route)
        {
            const auto index=(size_t)active[route];
            const int o=(int)(index/outputRoutingWidth);
            if(o>=outputs)continue;
            const auto i=index%outputRoutingWidth;
            const auto gain=mix>=1?target[index]:previous[index]*(1-mix)+target[index]*mix;
            output[o][sample]+=source[i]*gain;
        }
    }
private:
    Coefficients previous{},target{};
    std::array<std::uint16_t,32*outputRoutingWidth> active{};
    size_t activeCount=0;
    float mix=1;
    bool enabled=false;
};
}
