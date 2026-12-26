// SPDX-License-Identifier: AGPL-3.0-only
#pragma once

#include "JuceIncludes.h"

namespace xtc::ui
{
// Returns the UTF-8 sentence for the operating system the app is running on, so
// instructions never name a control or a driver that this computer does not have.
inline juce::String platformText (const char* onWindows, const char* onMac)
{
   #if JUCE_MAC
    juce::ignoreUnused (onWindows);
    return juce::String::fromUTF8 (onMac);
   #else
    juce::ignoreUnused (onMac);
    return juce::String::fromUTF8 (onWindows);
   #endif
}

// Names used in several places. Keep them identical to the input menu entries.
inline juce::String systemCaptureName()
{ return platformText ("WASAPI 루프백", "Core Audio Tap"); }

inline juce::String separateInputName()
{ return platformText ("WASAPI 입력", "Core Audio 입력"); }
}
