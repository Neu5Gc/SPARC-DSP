#include "RoutingCompiler.h"

#include "RoutingValidator.h"

namespace xtc
{
RoutingCompileResult compileRoutingPlan (const RoutingState& source,
                                         int activeInputCount,
                                         int activeOutputCount)
{
    RoutingCompileResult result;
    auto& compiled = result.plan;

    compiled.activeInputCount = juce::jmax (0, activeInputCount);
    compiled.activeOutputCount = juce::jmax (0, activeOutputCount);
    compiled.inputPreampDb = source.inputPreampDb;
    compiled.inputTone = source.inputTone;
    compiled.atmosGainDb = source.atmosGainDb;
    compiled.atmosGainLinear = juce::Decibels::decibelsToGain((float)source.atmosGainDb);
    compiled.inputChannels = source.inputChannels;
    compiled.outputChannels = source.outputChannels;
    compiled.linkGroups = source.linkGroups;

    compiled.inputChannels.resize ((size_t) compiled.activeInputCount);
    compiled.outputChannels.resize ((size_t) compiled.activeOutputCount);

    result.validation = validateRoutingState (source, compiled.activeInputCount, compiled.activeOutputCount);

    compiled.linkGroups.erase (std::remove_if (compiled.linkGroups.begin(),
                                               compiled.linkGroups.end(),
                                               [&compiled] (const LinkGroup& group)
                                               {
                                                   const auto layerCount = group.layer == ChannelLayer::inputSource
                                                                               ? compiled.activeInputCount
                                                                               : compiled.activeOutputCount;
                                                   return ! juce::isPositiveAndBelow (group.hostChannel, layerCount);
                                               }),
                              compiled.linkGroups.end());

    for (auto& group : compiled.linkGroups)
    {
        const auto layerCount = group.layer == ChannelLayer::inputSource
                                    ? compiled.activeInputCount
                                    : compiled.activeOutputCount;

        group.memberChannels.erase (std::remove_if (group.memberChannels.begin(),
                                                    group.memberChannels.end(),
                                                    [layerCount] (int memberChannel)
                                                    {
                                                        return ! juce::isPositiveAndBelow (memberChannel, layerCount);
                                                    }),
                                   group.memberChannels.end());

        if (std::find (group.memberChannels.begin(), group.memberChannels.end(), group.hostChannel) == group.memberChannels.end())
            group.memberChannels.insert (group.memberChannels.begin(), group.hostChannel);
    }

    return result;
}
} // namespace xtc
