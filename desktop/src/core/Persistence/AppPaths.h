#pragma once

#include "JuceIncludes.h"

namespace xtc::app_paths
{
juce::String sharedDataDirectoryName();
juce::String legacySharedDataDirectoryName();
juce::String settingsDirectoryName();
juce::String processorLegacyDataDirectoryName();
juce::String settingsFolderName();

juce::File getRoamingDataDirectory();
juce::File getSharedDataDirectory();
juce::File getSharedSettingsDirectory();
juce::File getLegacySharedDataDirectory();
juce::File getLegacySharedSettingsDirectory();
juce::File getLegacyProcessorDataDirectory();
}
