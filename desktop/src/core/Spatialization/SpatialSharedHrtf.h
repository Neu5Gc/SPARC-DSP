#pragma once

#include "SpatialBrir.h"
#include "SpatialLayout.h"
#include "Xtc/SharedDummyHead/SharedDummyHeadTypes.h"
#include <optional>

namespace xtc::spatial
{
struct SpatialSharedHrtfSettings
{
    double earSpacingCm = 17.5;
    // Empty retains each layout direction's distance. Explicit value applies
    // one physical head-centre range to the complete layout, without gain trim.
    std::optional<double> commonDistanceMetres;
    int earReference = 1; // 1: mirror measured left ear; 2: mirror right ear.
    int templateTiming = 1; // Existing model-assumed timing, not recovered absolute measurement time.
};

// Supported bundled elevation rings are -30,0,+30 degrees. Unsupported45/90
// degree height directions fail explicitly, even if a similar supported ring
// exists. Downmix to a supported listening layout before calling this builder,
// or supply measured BRIRs. No pure-sphere or nearest-elevation fallback.
//
// 48kHz/4096samples; the existing geometry-linked 5128 evaluator supplies measured
// pinna residual, listener ear spacing, stored SOFA delay and ONE relative
// propagation/gain. Adds one fixed 512 sample computational guard and existing
// 20–24 kHz cosine taper; checks -60 dB edge energy without edge-windowing.
//
// LFE is explicitly non-positional: unity delta in both ears at the guard, no
// HRTF, distance gain, or implicit +10 dB gain. IDs/order are retained. The owner
// chooses headphone folding and/or the separate physical LFE feed.
// commonHeadCentreSample reports the computational guard, not a recovered
// physical absolute arrival. Generated timing reports are marked unmeasured.
PreparedSpatialBrir buildSpatialSharedHrtfs (
    const SpatialLayout&, const SpatialSharedHrtfSettings& = {},
    const std::function<bool()>& shouldCancel = {});

// Dependency injection for audited/test sources; identical rendering policy.
PreparedSpatialBrir buildSpatialSharedHrtfs (
    std::shared_ptr<const shared_dummy_head::SofaSource>,
    const SpatialLayout&, const SpatialSharedHrtfSettings& = {},
    const std::function<bool()>& shouldCancel = {});
} // namespace xtc::spatial
