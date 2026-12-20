#pragma once

#include <cstdint>

namespace xtc::hybrid_brtf_detail
{
constexpr std::int64_t maximumAlignmentFftSamples = std::int64_t { 1 } << 22;

constexpr bool hasSafeAlignmentCapacity (
    int outputSamples,
    std::int64_t roundedAbsoluteDelaySamples) noexcept
{
    if (outputSamples < 1 || roundedAbsoluteDelaySamples < 0)
        return false;

    constexpr std::int64_t fractionalDelayOverhead = 48;
    const auto availableForDelay = maximumAlignmentFftSamples
                                 - fractionalDelayOverhead
                                 - (std::int64_t) outputSamples;
    return availableForDelay >= 0
        && roundedAbsoluteDelaySamples <= availableForDelay / 4;
}
} // namespace xtc::hybrid_brtf_detail
