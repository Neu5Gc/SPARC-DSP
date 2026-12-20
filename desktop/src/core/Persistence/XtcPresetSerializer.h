#pragma once

#include "AppStateStore.h"

namespace xtc::persistence
{
juce::String serialiseXtcPresets (const std::vector<XtcPreset>& presets);
std::vector<XtcPreset> deserialiseXtcPresets (const juce::String& json);
} // namespace xtc::persistence
