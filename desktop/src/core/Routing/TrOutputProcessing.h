#pragma once

#include "Routing/RoutingModel.h"

namespace xtc
{
TrSlopeShapingConfig sanitiseTrSlopeShapingConfig (TrSlopeShapingConfig config) noexcept;

bool isTrSlopeShapingActive (const TrSlopeShapingConfig& config) noexcept;

double evaluateTrSlopeGainDbAtFrequency (const TrSlopeShapingConfig& config,
                                         double frequencyHz,
                                         double sampleRate) noexcept;

TrCompressorConfig sanitiseTrCompressorConfig(TrCompressorConfig) noexcept;
// Feed-forward downward compression, dB domain, continuous quadratic soft knee.
double trCompressorReductionDb(double inputDb, const TrCompressorConfig&) noexcept;
} // namespace xtc
