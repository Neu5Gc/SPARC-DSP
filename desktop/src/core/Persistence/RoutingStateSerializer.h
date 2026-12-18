#pragma once

#include "Routing/RoutingModel.h"

namespace xtc::persistence
{
juce::String serialiseRoutingState (const RoutingState& state);
RoutingState deserialiseRoutingState (const juce::String& json);
} // namespace xtc::persistence
