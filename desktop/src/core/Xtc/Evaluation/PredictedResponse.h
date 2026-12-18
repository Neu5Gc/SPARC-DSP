#pragma once

#include "JuceIncludes.h"

#include "Xtc/Design/FilterDesignTypes.h"
#include "Brir/BrirData.h"

namespace xtc
{
struct PredictedResponseResult
{
    std::shared_ptr<BrirData> data;
    juce::String error;

    explicit operator bool() const noexcept
    {
        return data != nullptr;
    }
};

PredictedResponseResult predictEffectiveResponse (const BrirData& measurement,
                                                  const DesignedFilterSet& filters,
                                                  juce::String sourceName = "predicted-xtc-brir");
} // namespace xtc
