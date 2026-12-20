#pragma once

#include "JuceIncludes.h"

namespace xtc::app_identity
{
inline const juce::String processorName = "SPARC DSP";
inline const juce::String processorLegacyName = "XTC Processor";
inline const juce::String processorFullName = "Spatial Processing And Room Correction";
inline const juce::String processorDescription = "A measurement-based audio DSP platform for spatial processing and room correction.";
inline const juce::String captureName = "SPARC DSP Measurements";
// Keep the persisted application key stable while the user-facing name evolves.
inline const juce::String captureSettingsName = "SPARC DSP Measurement";
inline const juce::String captureLegacyName = "BRIR Capture";
inline const juce::String captureWindowTitle = "SPARC DSP - Measurements";
}
