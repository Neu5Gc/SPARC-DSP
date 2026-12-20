#pragma once

#include "AppStateStore.h"

namespace xtc::persistence
{
juce::String serialiseFormulaPresets (const std::vector<FormulaPreset>& presets);
std::vector<FormulaPreset> deserialiseFormulaPresets (const juce::String& json);
} // namespace xtc::persistence
