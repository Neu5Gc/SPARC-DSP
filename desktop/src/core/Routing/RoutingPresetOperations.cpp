#include "RoutingPresetOperations.h"

#include <algorithm>

namespace xtc
{
juce::String makeDefaultRoutingPresetName (const std::vector<RoutingPreset>& presets)
{
    return "Routing Preset " + juce::String ((int) presets.size() + 1);
}

RoutingPreset makeRoutingPreset (juce::String name, const RoutingState& state)
{
    RoutingPreset preset;
    preset.name = std::move (name);
    preset.inputPreampDb = state.inputPreampDb;
    preset.inputTone = state.inputTone;
    preset.atmosGainDb = state.atmosGainDb;
    preset.inputChannels = state.inputChannels;
    preset.outputChannels = state.outputChannels;
    preset.linkGroups = state.linkGroups;
    return preset;
}

RoutingPreset* findRoutingPresetByName (std::vector<RoutingPreset>& presets, const juce::String& name)
{
    auto it = std::find_if (presets.begin(), presets.end(), [&name] (const RoutingPreset& preset) { return preset.name == name; });
    return it != presets.end() ? &*it : nullptr;
}

const RoutingPreset* findRoutingPresetByName (const std::vector<RoutingPreset>& presets, const juce::String& name)
{
    auto it = std::find_if (presets.begin(), presets.end(), [&name] (const RoutingPreset& preset) { return preset.name == name; });
    return it != presets.end() ? &*it : nullptr;
}

bool deleteRoutingPresetByName (std::vector<RoutingPreset>& presets, const juce::String& name)
{
    const auto originalSize = presets.size();
    presets.erase (std::remove_if (presets.begin(), presets.end(),
                                   [&name] (const RoutingPreset& preset) { return preset.name == name; }),
                   presets.end());
    return presets.size() != originalSize;
}
} // namespace xtc
