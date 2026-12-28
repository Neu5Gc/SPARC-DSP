#pragma once

#include <cmath>
#include <cstddef>
#include <limits>
#include <vector>

namespace xtc::dsp
{
namespace detail
{
inline int fractionalDelayGuardSamples (std::size_t length, double delaySamples)
{
    if (length == 0 || ! std::isfinite (delaySamples) || std::abs (delaySamples) < 1.0e-9)
        return 0;

    // The padded length must round up to a power of two representable by int.
    constexpr int maxFftSize = 1 << (std::numeric_limits<int>::digits - 1);
    const auto guard = std::ceil (std::abs (delaySamples)) + 8.0;
    if (length > maxFftSize || guard > (maxFftSize - length) / 2)
        return 0;

    return static_cast<int> (guard);
}
}

std::vector<float> applyFractionalDelaySamples (const std::vector<float>& signal, double delaySamples);
std::vector<float> applyFractionalDelaySeconds (const std::vector<float>& signal, double sampleRate, double delaySeconds);
}
