// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "BrirSourcePreparation.h"
#include "../../../../src/core/Measurements/BinauralLowBandMimo.h"

namespace xtc::spatial
{
struct BinauralPreparationStatus
{
    acoustic::BinauralMimoOutcome overall = acoustic::BinauralMimoOutcome::nothingToFit;
    std::vector<acoustic::BinauralMimoOutcome> directions; // Same order as responses, including LFE.
};

// Worker only. Receives the same retained, preprocessed responses as the renderer.
BrirSourcePreparationResult prepareBinauralBrirs(BrirSourcePreparationResult,
                                                const std::function<bool()>&);
BrirSourcePreparationResult prepareBinauralBrirs(BrirSourcePreparationResult,
                                                const std::function<bool()>&,
                                                BinauralPreparationStatus*);
// The final report line is the short receipt, retained with the prepared source.
juce::String binauralPreparationSummary(const BrirSourcePreparationResult&);
}
