#pragma once
#include "SpatialBrir.h"
namespace xtc::spatial
{
struct ItdGeometryEstimate
{
    bool reliable=false;
    int observations=0;
    double diameterCm=17.5,offsetSamples=0,residualSamples=0,minimumCm=10,maximumCm=25;
    juce::String detail;
};
// Worker only. A frequency-dependent effective acoustic diameter, not measured
// ear spacing/anatomy. Known source angles and diverse left/right anchors needed.
ItdGeometryEstimate estimateItdGeometry(const std::vector<StereoBrir>&,double directWindowMs,
    const std::function<bool()>& cancel={});
}
