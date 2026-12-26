#pragma once

#include "Routing/RoutingModel.h"

namespace xtc::persistence
{
juce::String serialiseRoutingState (const RoutingState& state);
RoutingState deserialiseRoutingState (const juce::String& json);
// Verify the saved representation before applying the one-time TR level migration.
bool deserialiseCanonicalRoutingState (const juce::String& json, RoutingState& result);
} // namespace xtc::persistence
