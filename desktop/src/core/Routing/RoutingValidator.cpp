#include "RoutingValidator.h"

namespace xtc
{
RoutingValidationResult validateRoutingState (const RoutingState& state,
                                             int activeInputCount,
                                             int activeOutputCount)
{
    RoutingValidationResult result;

    for (const auto& group : state.linkGroups)
    {
        const auto layerCount = group.layer == ChannelLayer::inputSource
                                    ? activeInputCount
                                    : activeOutputCount;

        if (! juce::isPositiveAndBelow (group.hostChannel, layerCount))
        {
            result.warnings.push_back ("Ignored "
                                       + toDisplayString (group.layer)
                                       + " link group: host channel "
                                       + juce::String (group.hostChannel + 1)
                                       + " is outside the active range 1-"
                                       + juce::String (layerCount) + ".");
            continue;
        }

        for (const auto memberChannel : group.memberChannels)
        {
            if (! juce::isPositiveAndBelow (memberChannel, layerCount))
            {
                result.warnings.push_back ("Ignored member channel "
                                           + juce::String (memberChannel + 1)
                                           + " in "
                                           + toDisplayString (group.layer)
                                           + " link group hosted by channel "
                                           + juce::String (group.hostChannel + 1)
                                           + ": active range is 1-"
                                           + juce::String (layerCount) + ".");
            }
        }
    }

    return result;
}
} // namespace xtc
