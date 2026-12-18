#pragma once
#include "SpatialGraph.h"

namespace xtc::spatial
{
// A dry stereo selection has no scene or virtual loudspeaker measurement.
// Leave the user's measured set attached but dormant on that route.
inline bool usesMeasuredYaw(const SpatialConfiguration& c) noexcept
{
    return !c.measuredYawPoses.empty() && !c.spatialBypassed && c.rendererMode==RendererMode::spatial
        && c.destination==RenderDestination::headphones && (!c.stereoListening||isVirtualXtc(c));
}

inline bool measuredYawEndpoints(const SpatialGraphDesign& g,std::array<int,2>& pair)
{
    pair={-1,-1};
    if(!g.sceneGraph||g.physicalOutputs!=(int)g.outputBindings.size()||g.physicalXtc
       ||g.trackedStereo||g.trackedField||g.monoProfile||!g.configuration.customOutputRoutes.empty())return false;
    for(int i=0;i<g.physicalOutputs;++i)
    {
        const auto& o=g.outputBindings[(size_t)i];
        if(o.role!=OutputRole::headphone)continue;
        const int ear=o.speakerPosition=="HPL"?0:o.speakerPosition=="HPR"?1:-1;
        if(ear<0||pair[(size_t)ear]!=-1)return false;
        pair[(size_t)ear]=i;
    }
    return pair[0]>=0&&pair[1]>=0;
}

// Validate both the live plan and a restored archive against the exact
// neutral matrix used for analysis, output calibration and fixed RMS.
inline bool measuredYawMatches(const SpatialGraphDesign& g)
{
    if(!usesMeasuredYaw(g.configuration))return !g.measuredYaw;
    std::array<int,2> pair;
    if(!g.measuredYaw||!measuredYawEndpoints(g,pair)||pair!=g.trackedEars)return false;
    const auto& d=*g.measuredYaw;
    const auto& poses=g.configuration.measuredYawPoses;
    const auto& b=d.bank;
    if(poses.size()<2||poses.size()>13||b.listenerStates!=(int)poses.size()
       ||d.yawDegrees.size()!=poses.size()||d.neutral<0||d.neutral>=b.listenerStates
       ||b.sourceStates!=g.virtualChannels||b.sourceStates<1||b.sourceStates>32
       ||b.responses.size()!=poses.size()*(size_t)b.sourceStates)return false;
    for(size_t i=0;i<poses.size();++i)
        if(std::abs(d.yawDegrees[i]-poses[i].yawDegrees)>1.e-6||!std::isfinite(d.yawDegrees[i])
           ||(poses[i].targetYawDegrees==0)!=((int)i==d.neutral))return false;
    for(const auto& path:g.outputs)
        if(path.output!=pair[0]&&path.output!=pair[1])return false;
    for(int src=0;src<b.sourceStates;++src)for(size_t ear=0;ear<2;++ear)
    {
        const auto it=std::find_if(g.outputs.begin(),g.outputs.end(),[&](const auto& p)
            {return p.input==src&&p.output==pair[ear];});
        const auto& taps=b.responses[(size_t)(src*b.listenerStates+d.neutral)].ears[ear];
        if(it!=g.outputs.end()){if(taps!=it->taps)return false;}
        else if(taps.size()!=1||taps[0]!=0||src>=(int)g.sceneBasis.channels.size()
                ||!g.sceneBasis.channels[(size_t)src].isLfe)return false;
    }
    return true;
}
}
