#pragma once

#include "SpatialConfiguration.h"
#include "Routing/RoutingModel.h"

namespace xtc::spatial
{
// A measured bed role addresses its own response, while objects retain their
// world position and interpolate over the actual measurement geometry.
inline void bindMeasuredBedPorts(std::vector<SceneSource>& sources,const SpatialLayout& basis,
    const std::vector<BrirAssignment>& assignments)
{
    for(auto& source:sources)if(source.kind==SceneSourceKind::bed)
        for(const auto& entry:assignments)if(entry.hasMeasuredDirection&&source.id==juce::String(entry.channelId))
        {const int at=findChannel(basis,entry.channelId);if(at>=0&&!basis.channels[(size_t)at].isLfe)source.directPort=at;break;}
}
// Prepared AVR identity is derived from named output roles, never from a nominal angle.
// Shared by generation and exact-archive validation so a forged/stale port is rejected.
inline bool bindDirectBedPorts(std::vector<SceneSource>& sources,const std::vector<OutputChannelConfig>& outputs,
    bool avr,juce::String& error)
{
    for(auto& source:sources)
    {
        source.directPort=-1;if(!avr||source.kind!=SceneSourceKind::bed)continue;
        int port=0;
        for(const auto& output:outputs)
        {
            if(output.role!=OutputRole::speaker||(!output.endpoint.positioned&&output.speakerPosition.isEmpty()))continue;
            if(source.id==output.speakerPosition||source.id==output.endpoint.id)
            {
                if(source.directPort>=0){error="AVR BED identity has multiple output destinations; assign unique speaker roles.";return false;}
                source.directPort=port;
            }
            ++port;
        }
    }
    error.clear();return true;
}

// Control-path migration only. Explicitly disconnected matrices are deliberate
// state and must never be filled automatically when a preset is restored.
inline void initialiseOutputRouting(SpatialConfiguration& configuration,const RoutingState& routing)
{
    if(configuration.rendererMode!=RendererMode::legacy)
    {
        configuration.explicitOutputRouting=true;configuration.spatialToVirtual.clear();configuration.virtualToHardware.clear();
        for(int out=0;out<(int)routing.outputChannels.size()&&out<32;++out)
        {configuration.spatialToVirtual.push_back({out,out,1});configuration.virtualToHardware.push_back({out,out,1});}
        return;
    }
    if(configuration.explicitOutputRouting)return;

    configuration.spatialToVirtual.clear();
    configuration.virtualToHardware.clear();
    for(int lane=0;lane<18;++lane)
        configuration.spatialToVirtual.push_back({lane,lane,1.0f});

    const auto count=std::min(32,(int)routing.outputChannels.size());
    int left=-1,right=-1;
    for(int output=0;output<count;++output)
    {
        const auto& channel=routing.outputChannels[(size_t)output];
        if(channel.role!=OutputRole::headphone)continue;
        const auto mask=outputSourceInputMask(channel.source);
        if(mask==1&&left<0)left=output;
        if(mask==2&&right<0)right=output;
    }
    if(left<0||right<0)
    {
        left=right=-1;
        for(int output=0;output<count;++output)
        {
            const auto& channel=routing.outputChannels[(size_t)output];
            if(channel.role!=OutputRole::speaker)continue;
            if(channel.speakerPosition=="FL"&&left<0)left=output;
            if(channel.speakerPosition=="FR"&&right<0)right=output;
        }
    }
    if(left<0||right<0)
    {
        left=right=-1;
        for(int output=0;output<count;++output)
        {
            const auto role=routing.outputChannels[(size_t)output].role;
            if(role!=OutputRole::speaker&&role!=OutputRole::headphone)continue;
            if(left<0)left=output;
            else {right=output;break;}
        }
    }
    if(left>=0)configuration.virtualToHardware.push_back({0,left,1.0f});
    if(right>=0)configuration.virtualToHardware.push_back({1,right,1.0f});

    // The original input lanes remain independent of BRIR, ear EQ and XTC.
    // In particular SUB/TR retain their original feed sets, while correction,
    // FIR, output gains and roles remain solely in the unchanged routing state.
    for(int output=0;output<count;++output)
    {
        if(output==left||output==right||routing.outputChannels[(size_t)output].role==OutputRole::none)continue;
        const auto mask=outputSourceInputMask(routing.outputChannels[(size_t)output].source);
        for(int input=0;input<maximumProcessorInputChannels;++input)
            if((mask&(1u<<input))!=0)
                configuration.virtualToHardware.push_back({input+2,output,1.0f});
    }
    configuration.explicitOutputRouting=true;
}
// Native producer IDs are endpoint indices, never original input channels.
inline std::vector<int> activeRendererOutputLanes(const SpatialConfiguration& c,const RoutingState* routing=nullptr)
{
    if(c.rendererMode!=RendererMode::legacy&&routing)
    {
        std::vector<int> lanes;
        const bool ears=c.destination==RenderDestination::headphones||rendererUsesXtc(c)||c.stereoListening;
        const auto has=[&](OutputRole role,const juce::String& position){return std::any_of(routing->outputChannels.begin(),routing->outputChannels.end(),[&](const auto& o){return o.role==role&&o.speakerPosition==position;});};
        const bool phones=c.destination==RenderDestination::headphones&&has(OutputRole::headphone,"HPL")&&has(OutputRole::headphone,"HPR");
        const bool bass=c.scene.redirectBass&&std::any_of(routing->outputChannels.begin(),routing->outputChannels.end(),[](const auto& o){return o.role==OutputRole::lfe||(o.role==OutputRole::speaker&&o.endpoint.bassSupport);});
        for(int out=0;out<(int)routing->outputChannels.size()&&out<32;++out)
        {
            const auto& o=routing->outputChannels[(size_t)out];
            const bool active=o.role==OutputRole::lfe||o.role==OutputRole::tr
                ||(o.role==OutputRole::headphone&&phones&&(o.speakerPosition=="HPL"||o.speakerPosition=="HPR"))
                ||(o.role==OutputRole::speaker&&((!ears&&(o.endpoint.positioned||o.speakerPosition.isNotEmpty()))
                    ||(ears&&!phones&&(o.speakerPosition=="FL"||o.speakerPosition=="FR"))||(bass&&o.endpoint.bassSupport)));
            if(active)lanes.push_back(out);
        }
        return lanes;
    }
    std::vector<int> lanes{0,1};
    if(c.rendererMode==RendererMode::direct&&!c.stereoListening)
        for(int input=2;input<std::clamp(c.inputCount,0,16);++input)lanes.push_back(input+2);
    return lanes;
}

// Control path only. Custom keeps authored connections from active endpoints.
inline bool updateRoleManagedOutputs(SpatialConfiguration& c,const RoutingState& routing)
{
    if(!c.roleManagedOutputs)return false;
    if(c.rendererMode!=RendererMode::legacy)
    {
        const auto identity=[&](const auto& paths){if(paths.size()!=std::min<size_t>(32,routing.outputChannels.size()))return false;
            for(size_t i=0;i<paths.size();++i)if(paths[i].input!=(int)i||paths[i].output!=(int)i||paths[i].gain!=1||paths[i].impulseFile.isNotEmpty())return false;return true;};
        const bool changed=!c.customRoutesInitialised||!c.explicitOutputRouting||c.spatialBypassGainDb!=0
            ||!identity(c.spatialToVirtual)||!identity(c.virtualToHardware);
        const auto count=c.customOutputRoutes.size();
        c.customRoutesInitialised=true;
        const auto active=activeRendererOutputLanes(c,&routing);
        std::erase_if(c.customOutputRoutes,[&](const auto& route){return route.output<0||route.output>=(int)routing.outputChannels.size()
            ||routing.outputChannels[(size_t)route.output].role!=OutputRole::custom||std::find(active.begin(),active.end(),route.input)==active.end();});
        initialiseOutputRouting(c,routing);c.spatialBypassGainDb=0;
        return changed||count!=c.customOutputRoutes.size();
    }
    if(!c.customRoutesInitialised)
    {
        for(const auto& r:c.virtualToHardware)if(juce::isPositiveAndBelow(r.output,(int)routing.outputChannels.size())
            &&routing.outputChannels[(size_t)r.output].role==OutputRole::custom)c.customOutputRoutes.push_back(r);
        c.customRoutesInitialised=true;
    }
    std::vector<SpatialOutputRoute> routes;
    const auto active=activeRendererOutputLanes(c);
    const auto add=[&](int in,int out){if(in>=0&&in<c.inputCount+2)routes.push_back({in,out,1.f});};
    // Windows PCM speaker order for the current input contract. Atmos objects
    // will supply Scene metadata, not reinterpret these physical output IDs.
    const juce::StringArray pcm=c.directPcmSideSurround?juce::StringArray{"FL","FR","FC","LFE","SL","SR","BL","BR"}:juce::StringArray{"FL","FR","FC","LFE","BL","BR","SL","SR"};
    const bool phones=c.destination==RenderDestination::headphones;
    const bool dedicatedPhones=phones&&std::any_of(routing.outputChannels.begin(),routing.outputChannels.end(),
        [](const auto& o){return o.role==OutputRole::headphone&&o.speakerPosition=="HPL";})
        &&std::any_of(routing.outputChannels.begin(),routing.outputChannels.end(),
        [](const auto& o){return o.role==OutputRole::headphone&&o.speakerPosition=="HPR";});
    // Removed producers/outputs/roles are deleted, never retained as dormant FIRs.
    std::erase_if(c.customOutputRoutes,[&](const auto& route){return route.output<0
        ||route.output>=(int)routing.outputChannels.size()
        ||routing.outputChannels[(size_t)route.output].role!=OutputRole::custom
        ||std::find(active.begin(),active.end(),route.input)==active.end();});
    for(int out=0;out<std::min(32,(int)routing.outputChannels.size());++out)
    {
        const auto& o=routing.outputChannels[(size_t)out];
        if(o.role==OutputRole::custom)
        {
            for(const auto& r:c.customOutputRoutes)if(r.output==out&&std::find(active.begin(),active.end(),r.input)!=active.end())routes.push_back(r);
        }
        else if(o.role==OutputRole::tr||o.role==OutputRole::lfe)
        {
            const auto mask=outputSourceInputMask(o.source);
            for(int i=0;i<c.inputCount;++i)if(mask&(1u<<i))add(i+2,out);
        }
        else if(o.role==OutputRole::headphone)
        {
            if(phones){if(o.speakerPosition=="HPL")add(0,out);else if(o.speakerPosition=="HPR")add(1,out);}
        }
        else if(o.role==OutputRole::speaker&&!dedicatedPhones)
        {
            if(o.speakerPosition=="FL")add(0,out);
            else if(o.speakerPosition=="FR")add(1,out);
            else if(!phones&&c.rendererMode==RendererMode::direct&&!c.stereoListening)
            {const int in=pcm.indexOf(o.speakerPosition);if(in>=2)add(in+2,out);}
        }
    }
    std::vector<SpatialOutputRoute> identity;
    for(int lane=0;lane<std::clamp(c.inputCount,0,16)+2;++lane)identity.push_back({lane,lane,1.f});
    const auto same=[](const auto& a,const auto& b){if(a.size()!=b.size())return false;for(size_t i=0;i<a.size();++i)
        if(a[i].input!=b[i].input||a[i].output!=b[i].output||a[i].gain!=b[i].gain||a[i].impulseFile!=b[i].impulseFile||a[i].impulseChannel!=b[i].impulseChannel)return false;return true;};
    if(c.explicitOutputRouting&&same(c.spatialToVirtual,identity)&&same(c.virtualToHardware,routes))return false;
    c.explicitOutputRouting=true;c.spatialToVirtual=std::move(identity);c.virtualToHardware=std::move(routes);c.spatialBypassGainDb=0;
    return true;
}

}
