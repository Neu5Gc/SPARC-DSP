// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <cmath>

namespace xtc
{
// Scrub before updating histories. Finite samples, including subnormals,
// retain their original value and no level limiting is applied.
inline float finiteSample(float value) noexcept
{
    return std::isfinite(value) ? value : 0.f;
}

inline void copyFiniteSamples(float* dest, const float* source, int count) noexcept
{
    for (int i = 0; i < count; ++i)
        dest[i] = finiteSample(source[i]);
}
}
