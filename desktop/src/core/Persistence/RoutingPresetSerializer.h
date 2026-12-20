#pragma once

#include "AppStateStore.h"

namespace xtc::persistence
{
juce::String serialiseRoutingPresets (const std::vector<RoutingPreset>& presets);
std::vector<RoutingPreset> deserialiseRoutingPresets (const juce::String& json);
} // namespace xtc::persistence
