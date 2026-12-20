#pragma once

#include "RoutingModel.h"

namespace xtc
{
struct RoutingValidationResult
{
    std::vector<juce::String> warnings;

    bool hasWarnings() const noexcept
    {
        return ! warnings.empty();
    }
};

RoutingValidationResult validateRoutingState (const RoutingState& state,
                                             int activeInputCount,
                                             int activeOutputCount);
} // namespace xtc
