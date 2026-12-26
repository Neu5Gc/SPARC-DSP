#pragma once

#include "Routing/RoutingModel.h"
#include <vector>

namespace xtc
{
TrSlopeShapingConfig sanitiseTrSlopeShapingConfig (TrSlopeShapingConfig config) noexcept;

bool isTrSlopeShapingActive (const TrSlopeShapingConfig& config) noexcept;

double evaluateTrSlopeGainDbAtFrequency (const TrSlopeShapingConfig& config,
                                         double frequencyHz,
                                         double sampleRate) noexcept;

struct TrSlopeResponse
{
    struct Section { double b0, b1, b2, a1, a2; };
    std::vector<Section> sections;
    double gain = 1.0;
    double sampleRate = 48000.0;
    double gainDbAtFrequency(double hz) const noexcept;
};

// Control or design thread. Playback, plotting and headroom use the same sections.
TrSlopeResponse makeTrSlopeResponse(const TrSlopeShapingConfig&, double sampleRate);

TrCompressorConfig sanitiseTrCompressorConfig(TrCompressorConfig) noexcept;
// Feed-forward downward compression, dB domain, continuous quadratic soft knee.
double trCompressorReductionDb(double inputDb, const TrCompressorConfig&) noexcept;
} // namespace xtc
