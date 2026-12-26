// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "HeadTracking/HeadTrackingTypes.h"
#include <cstddef>
#include <vector>

namespace xtc::head_tracking
{
/** Drops poses that are no longer needed to judge the last `seconds`. The newest
    pose that is at least that old stays, so any pose rate can fill the window.
    Returns true once the remaining poses cover the whole period. */
inline bool coversStabilityWindow (std::vector<PoseSample>& samples, double seconds)
{
    if (samples.empty())
        return false;
    const auto newest = samples.back().receivedAtSeconds;
    std::size_t outdated = 0;
    while (outdated + 1 < samples.size()
           && newest - samples[outdated + 1].receivedAtSeconds >= seconds)
        ++outdated;
    samples.erase (samples.begin(), samples.begin() + (std::ptrdiff_t) outdated);
    return newest - samples.front().receivedAtSeconds >= seconds;
}
} // namespace xtc::head_tracking
