#pragma once
#include "SpatialBrir.h"
namespace xtc::spatial
{
// Original feature/order/energy plan on the effective (optionally EQ'd) input.
// No participant-specific filters, saved offsets, head model, or gain changes.
struct BrirCorrespondenceAlignment
{
    PreparedSpatialBrir prepared;
    std::vector<std::array<double,2>> renderedPeaks;
    juce::String report;
    explicit operator bool() const noexcept { return (bool)prepared; }
};
BrirCorrespondenceAlignment alignBrirCorrespondence(const std::vector<StereoBrir>&,
    const std::function<bool()>& cancelled = {});
// Continuous same-polarity local feature, original S11 Kaiser512 reconstruction.
// Throws when the requested lobe disappears. Offline validation, not a new detector.
double brirCorrespondingContinuousPeak(const std::vector<float>&,double expected,int polarity,
    const std::function<bool()>& cancelled = {});
}
