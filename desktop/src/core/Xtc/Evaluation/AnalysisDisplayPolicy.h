#pragma once

#include "JuceIncludes.h"

#include <algorithm>
#include <cmath>
#include <vector>

namespace xtc::analysis_display
{
inline juce::Colour leftPrimaryColour() noexcept   { return juce::Colour (0xff1f5f99); }
inline juce::Colour leftSecondaryColour() noexcept { return juce::Colour (0xff79b8df); }
inline juce::Colour leftEnvelopeColour() noexcept  { return juce::Colour (0xff3d8fc4); }
inline juce::Colour rightPrimaryColour() noexcept  { return juce::Colour (0xffa62932); }
inline juce::Colour rightSecondaryColour() noexcept { return juce::Colour (0xffe58d94); }
inline juce::Colour rightEnvelopeColour() noexcept { return juce::Colour (0xffca5059); }

inline bool alignSmoothedBranchesToEnvelope (std::vector<double>& firstBranchDb,
                                              std::vector<double>& secondBranchDb,
                                              const std::vector<double>& envelopeDb)
{
    if (firstBranchDb.size() != secondBranchDb.size()
        || firstBranchDb.size() != envelopeDb.size())
    {
        return false;
    }

    for (size_t index = 0; index < envelopeDb.size(); ++index)
    {
        if (! std::isfinite (firstBranchDb[index])
            || ! std::isfinite (secondBranchDb[index])
            || ! std::isfinite (envelopeDb[index]))
        {
            return false;
        }
    }

    // Independent smoothing does not preserve max(a, b). A common dB offset keeps
    // the displayed branch separation intact while restoring the solver envelope.
    for (size_t index = 0; index < envelopeDb.size(); ++index)
    {
        auto& first = firstBranchDb[index];
        auto& second = secondBranchDb[index];
        const auto currentEnvelope = std::max (first, second);
        const auto offsetDb = envelopeDb[index] - currentEnvelope;

        if (first >= second)
        {
            first = envelopeDb[index];
            second += offsetDb;
        }
        else
        {
            first += offsetDb;
            second = envelopeDb[index];
        }
    }

    return true;
}
} // namespace xtc::analysis_display
