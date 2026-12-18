#pragma once
#include "SpatialGraph.h"

namespace xtc::spatial
{
// Worker/control-thread file I/O. Archives contain exact float32 graph FIRs,
// configuration/plugin state and output bindings, but not referenced source
// BRIR/omni/FIR files. Those paths are needed only for subsequent regeneration.
// Load is transactional. The caller must match current outputs and replace the
// archived routing revision with a fresh installation revision before install.
// v3 embeds effective C/D cell coefficients and preserves Spatializer bypass;
// legacy v1/v2 remain readable. Installed Upmix-only graphs need no BRIR stage.
// Exact portable restoration permits asset relocation, never a new audible recipe.
// New saves retain numeric postEqFilters for older readers; nonempty filters add
// postEqFiltersExact { encoding: "ieee754-binary64-hex-v1", banks: [...] }.
// Its three banks contain <=64 stages of five 16-digit IEEE754 binary64 hex
// strings (most significant digit first, including signed zero). Current readers
// validate finite/stable exact values and their default JSON numeric projection
// against the numeric banks before transactional installation. Archives without
// the companion retain legacy numeric-only behavior; graph versions are unchanged.
bool compatibleFieldArchiveConfiguration(const SpatialConfiguration&,const SpatialConfiguration&);
// Active nonlinear mono uses outer v12 + fixed-stereo-common-v1 capability.
// Its bounded binary payload preserves exact IEEE754 profile/budget, original
// unscaled C4 and reference gain. OFF saves retain their existing v1..v11 policy.
bool saveSpatialGraph (const juce::File&, const SpatialGraphDesign&, juce::String& error);
bool loadSpatialGraph (const juce::File&, SpatialGraphDesign&, juce::String& error);
}
