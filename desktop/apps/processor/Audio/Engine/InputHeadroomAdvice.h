#pragma once
#include <algorithm>
#include <cmath>

namespace xtc
{
// Observed final sample peaks, not a guarantee for future programme/true peaks.
// Suggest attenuation only; never automatically raise the source level.
inline double inputVolumeForObservedPeak(double currentDb,double peakDb) noexcept
{
    if(!std::isfinite(currentDb)||!std::isfinite(peakDb))return currentDb;
    const double reduction=std::min(0.0,-1.0-peakDb);
    return std::clamp(std::floor((currentDb+reduction)*10.0+1e-8)/10.0,-60.0,12.0);
}
}
