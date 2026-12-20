#pragma once
#include "SpatialBrir.h"

namespace xtc::spatial
{
// Playback preparation has no consumer for the original smoothed display curve.
// Analysis callers retain applyOmniCorrection's complete diagnostic contract.
SpatialOmniCorrectionResult applySourceOmniCorrection(const PreparedSpatialBrir&,
    const SpatialOmniCorrectionSettings&,const std::function<bool()>& shouldCancel={});
}
