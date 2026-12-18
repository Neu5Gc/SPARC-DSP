#pragma once

#include "Spatialization/SpatialOutputRouting.h"

namespace xtc::ui
{
// Control-thread ownership: installing a Project adopts its exact saved state.
// The resulting routing notification is not an authored Renderer edit.
class RendererRoutingSync
{
public:
    void setProjectLoading(bool loading)
    {
        projectLoading=loading;
    }

    void adoptInstalledRouting(const RoutingState& routing)
    {lastRoleBindings=routing.outputChannels;}

    bool synchronise(spatial::SpatialConfiguration& configuration,const RoutingState& routing,int inputCount,bool acceptedBindingsMatch=false)
    {
        if(projectLoading)return false;
        const auto count=std::clamp(inputCount,1,16);
        bool changed=configuration.inputCount!=count;
        configuration.inputCount=count;
        changed=spatial::updateRoleManagedOutputs(configuration,routing)||changed;
        if(configuration.roleManagedOutputs)
        {
            bool bindingsChanged=lastRoleBindings.size()!=routing.outputChannels.size();
            if(!bindingsChanged)for(size_t i=0;i<lastRoleBindings.size();++i)
                if(!sameRenderedEndpoint(lastRoleBindings[i],routing.outputChannels[i])){bindingsChanged=true;break;}
            // A delayed notification can describe an exact Project graph that
            // already uses these bindings. Refresh the observer without making
            // another authored edit or rebuilding the same accepted graph.
            if(bindingsChanged&&!acceptedBindingsMatch)changed=true;
            lastRoleBindings=routing.outputChannels;
        }
        return changed;
    }

private:
    bool projectLoading=false;
    std::vector<OutputChannelConfig> lastRoleBindings;
};
}
