// SPDX-License-Identifier: AGPL-3.0-only
#pragma once

#include "JuceIncludes.h"

#include <cmath>

namespace xtc::ui
{
// Rounds first, so that -0.04 reads "0.0" and never "-0.0".
inline juce::String decibelText (double value, int decimals = 1)
{
    const auto scale = std::pow (10.0, decimals);
    const auto rounded = std::round (value * scale) / scale;
    return juce::String (rounded == 0.0 ? 0.0 : rounded, decimals);
}
}
