#pragma once
#include "JuceIncludes.h"
#include "EnvelopingBus.h"
#include "Spatialization/DualPathUpmixer.h"
#include "Spatialization/Fine32DynamicRenderer.h"
#include "Spatialization/SphericalHrtfBank.h"

namespace xtc::spatial
{
// Graph-owned history. Each stage trades one extra hop for invariant timing
// across arbitrary driver splits. Keep the original graph warm during fades.
class NextGenSpatial
{
    using Fine = Fine32DynamicRenderer;
    static constexpr int hop = Fine::blockSize;
    static_assert(hop == DualPathUpmixer::blockSize);
    struct Stream
    {
        int cursor=0, priming=0;
        float mix=0;
        bool running=false;

        bool start(bool enable, int latency) noexcept
        {
            if(!enable && mix==0) running=false;
            if(!running && enable) { cursor=0; priming=latency; running=true; }
            return running;
        }
        float ramp(bool enable) noexcept
        {
            if(priming>0) { --priming; return 0; }
            mix=std::clamp(mix+(enable?1.f:-1.f)/384.f,0.f,1.f);
            return mix;
        }
    };
    Stream up, ears;
    std::unique_ptr<EnvelopingBus> enveloping;
    DualPathUpmixer mixer;
    std::vector<Fine> voices;
    std::vector<std::array<double,3>> directions;
    std::shared_ptr<const Fine32PackedBank> bank;
    ListenerRotation rotation;
    int channels=0;
    bool canUpmix=false, useUpmix=false, useFine=false;
    float input[2][hop]{}, expanded[maximumVirtualChannels*hop]{};
    float mono[maximumVirtualChannels][hop]{}, stereo[2*hop]{};

    void renderHop() noexcept
    {
        std::fill_n(stereo,2*hop,0.f);
        for(size_t c=0;c<voices.size();++c)
        {
            const auto v=rotation.inverse().apply(directions[c]);
            Fine::Config poses;
            poses.fill({juce::radiansToDegrees(std::atan2(v[1],v[0])),
                        juce::radiansToDegrees(std::atan2(v[2],std::hypot(v[0],v[1])))});
            if(!voices[c].setConfig(poses))continue;
            float pair[2*hop];
            voices[c].process(mono[c],pair);
            for(int i=0;i<2*hop;++i)stereo[i]+=pair[i];
        }
    }
public:
    bool prepare(const SpatialLayout& layout,bool stereoInput,ListeningPlan plan={})
    {
        if(layout.channels.empty()||layout.channels.size()>maximumVirtualChannels)return !plan.upmix();
        channels=int(layout.channels.size());
        if(plan.upmix())
        {
            enveloping=std::make_unique<EnvelopingBus>();
            if(!enveloping->prepare(layout,plan)){enveloping.reset();return false;}
        }
        canUpmix=plan.output==ListeningPlan::inherited&&stereoInput&&mixer.prepare(48000,layout);
        voices.resize(layout.channels.size());
        for(const auto& d:layout.channels)
        {
            const double a=juce::degreesToRadians(d.azimuthDegrees), e=juce::degreesToRadians(d.elevationDegrees);
            directions.push_back({std::cos(a)*std::cos(e),std::sin(a)*std::cos(e),std::sin(e)});
        }
        return true;
    }
    // Control thread, once per graph while callback ownership is held.
    void install(const std::shared_ptr<const Fine32PackedBank>& prepared) noexcept
    {
        if(bank||!prepared)return;
        bank=prepared;
        for(auto& v:voices)v.prepare(*bank,48000,hop,Fine::Tracking::sparseSensor);
    }
    void configure(bool dual,bool fine,ListenerRotation listener) noexcept
    {
        useUpmix=dual; useFine=fine; rotation=listener;
    }
    bool expandsBed() const noexcept {return enveloping!=nullptr;}
    void reset() noexcept { if(enveloping)enveloping->reset(); up={}; ears={}; }

    void upmix(const juce::AudioBuffer<float>& source,juce::AudioBuffer<float>& bus,int count) noexcept
    {
        if(enveloping){enveloping->process(bus,count);return;}
        if(!canUpmix||source.getNumChannels()<2||bus.getNumChannels()!=channels)return;
        if(!up.running&&useUpmix)mixer.reset();
        if(!up.start(useUpmix,hop+DualPathUpmixer::latencySamples))return;
        for(int n=0;n<count;++n)
        {
            const auto gain=up.ramp(useUpmix);
            for(int c=0;c<2;++c)input[c][up.cursor]=source.getSample(c,n);
            if(gain>0)for(int c=0;c<channels;++c)
            {
                const auto dry=bus.getSample(c,n);
                bus.setSample(c,n,dry+gain*(expanded[c*hop+up.cursor]-dry));
            }
            if(++up.cursor==hop)
            {
                mixer.process(input[0],input[1],expanded);
                up.cursor=0;
            }
        }
    }
    void binaural(const juce::AudioBuffer<float>& bus,juce::AudioBuffer<float>& out,int count) noexcept
    {
        if(!bank||bus.getNumChannels()!=channels||out.getNumChannels()<2)return;
        if(!ears.running&&useFine)for(auto& v:voices)v.reset();
        if(!ears.start(useFine,hop+128))return;
        for(int n=0;n<count;++n)
        {
            for(int c=0;c<channels;++c)mono[c][ears.cursor]=bus.getSample(c,n);
            const auto gain=ears.ramp(useFine);
            if(gain>0)for(int e=0;e<2;++e)
            {
                const auto dry=out.getSample(e,n);
                out.setSample(e,n,dry+gain*(stereo[2*ears.cursor+e]-dry));
            }
            if(++ears.cursor==hop){renderHop();ears.cursor=0;}
        }
    }
};
}
