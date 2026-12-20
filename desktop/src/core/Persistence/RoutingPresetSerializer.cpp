#include "RoutingPresetSerializer.h"

#include "RoutingStateSerializer.h"

namespace xtc::persistence
{
juce::String serialiseRoutingPresets (const std::vector<RoutingPreset>& presets)
{
    juce::Array<juce::var> array;
    for (const auto& preset : presets)
    {
        auto object = std::make_unique<juce::DynamicObject>();
        object->setProperty ("name", preset.name);
        RoutingState state;
        state.inputPreampDb = preset.inputPreampDb;
        state.inputTone = preset.inputTone;
        state.atmosGainDb = preset.atmosGainDb;
        state.inputChannels = preset.inputChannels;
        state.outputChannels = preset.outputChannels;
        state.linkGroups = preset.linkGroups;
        object->setProperty ("state", juce::JSON::parse (serialiseRoutingState (state)));
        array.add (juce::var (object.release()));
    }
    return juce::JSON::toString (juce::var (array));
}

std::vector<RoutingPreset> deserialiseRoutingPresets (const juce::String& json)
{
    std::vector<RoutingPreset> presets;

    if (json.isEmpty())
        return presets;

    const auto parsed = juce::JSON::parse (json);
    if (const auto* array = parsed.getArray())
    {
        for (const auto& entry : *array)
        {
            if (auto* object = entry.getDynamicObject())
            {
                RoutingPreset preset;
                preset.name = object->getProperty ("name").toString().trim();
                const auto state = deserialiseRoutingState (juce::JSON::toString (object->getProperty ("state")));
                preset.inputPreampDb = state.inputPreampDb;
                preset.inputTone = state.inputTone;
                preset.atmosGainDb = state.atmosGainDb;
                preset.inputChannels = state.inputChannels;
                preset.outputChannels = state.outputChannels;
                preset.linkGroups = state.linkGroups;
                if (preset.isValid())
                    presets.push_back (std::move (preset));
            }
        }
    }

    return presets;
}
} // namespace xtc::persistence
