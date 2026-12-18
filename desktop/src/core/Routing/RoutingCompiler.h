#pragma once

#include "RoutingModel.h"
#include "RoutingValidator.h"

namespace xtc
{
struct CompiledRoutingPlan
{
    int activeInputCount = 0;
    int activeOutputCount = 0;
    double inputPreampDb = 0.0;
    InputToneConfig inputTone;
    std::vector<InputChannelConfig> inputChannels;
    std::vector<OutputChannelConfig> outputChannels;
    std::vector<LinkGroup> linkGroups;
    double atmosGainDb = 0.0;
    float atmosGainLinear = 1.f;

    RoutingState toRoutingState() const
    {
        RoutingState state;
        state.inputPreampDb = inputPreampDb;
        state.inputTone = inputTone;
        state.atmosGainDb = atmosGainDb;
        state.inputChannels = inputChannels;
        state.outputChannels = outputChannels;
        state.linkGroups = linkGroups;
        return state;
    }
};

struct RoutingCompileResult
{
    CompiledRoutingPlan plan;
    RoutingValidationResult validation;
};

RoutingCompileResult compileRoutingPlan (const RoutingState& source,
                                         int activeInputCount,
                                         int activeOutputCount);
} // namespace xtc
