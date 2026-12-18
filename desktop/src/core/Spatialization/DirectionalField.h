#pragma once
#include "Scene.h"
#include "PerceptualField.h"
#include "MimoConvolver.h"

namespace xtc::spatial
{
struct DirectionalField
{
    // Direct, Early and Late, with directional PCM ports rather than ear signals.
    std::array<std::vector<MimoConvolver::Path>,3> components;
    double maximumLoopGain=0;
    juce::String report,error;
    explicit operator bool() const noexcept{return error.isEmpty()&&!components[0].empty();}
};
DirectionalField prepareDirectionalField(const SpatialLayout& basis,const PerceptualFieldSettings&,
    const std::function<bool()>& cancelled={},bool lateNetworkPorts=false);
}
