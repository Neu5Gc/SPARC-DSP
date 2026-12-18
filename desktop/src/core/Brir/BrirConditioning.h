#pragma once

#include "JuceIncludes.h"
#include "Brir/BrirData.h"

#include <functional>
#include <memory>
#include <vector>

namespace xtc
{
enum class BrirConditioningMode
{
    original = 0,
    fdw,
    timeWindow
};

struct BrirConditioningOptions
{
    BrirConditioningMode mode = BrirConditioningMode::original;
    double fdwCycles = 6.0;
    double timeWindowMs = 10.0;

    bool usesFdw() const noexcept
    {
        return mode == BrirConditioningMode::fdw;
    }

    bool usesTimeWindow() const noexcept
    {
        return mode == BrirConditioningMode::timeWindow;
    }
};

int conditioningModeComboId (BrirConditioningMode mode) noexcept;
BrirConditioningMode conditioningModeFromComboId (int comboId) noexcept;
juce::String describeConditioningMode (const BrirConditioningOptions& options);
int findPeakIndex (const std::vector<float>& samples);
std::vector<float> applyFdwToImpulse (const std::vector<float>& input,
                                      double sampleRate,
                                      int centerSample,
                                      double cycles);
std::vector<float> applyFdwToImpulseCancellable (
    const std::vector<float>& input,
    double sampleRate,
    int centerSample,
    double cycles,
    const std::function<bool()>& shouldCancel);
std::vector<float> applyTimeWindowToImpulse (const std::vector<float>& input,
                                             double sampleRate,
                                             int centerSample,
                                             double windowMs);
std::shared_ptr<BrirData> conditionMeasurementForDesign (const BrirData& measurement,
                                                                const BrirConditioningOptions& options,
                                                                juce::String sourceName = {});
} // namespace xtc
