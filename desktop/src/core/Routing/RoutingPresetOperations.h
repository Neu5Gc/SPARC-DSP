#pragma once

#include "RoutingModel.h"

namespace xtc
{
juce::String makeDefaultRoutingPresetName (const std::vector<RoutingPreset>& presets);
RoutingPreset makeRoutingPreset (juce::String name, const RoutingState& state);
RoutingPreset* findRoutingPresetByName (std::vector<RoutingPreset>& presets, const juce::String& name);
const RoutingPreset* findRoutingPresetByName (const std::vector<RoutingPreset>& presets, const juce::String& name);
bool deleteRoutingPresetByName (std::vector<RoutingPreset>& presets, const juce::String& name);
} // namespace xtc
