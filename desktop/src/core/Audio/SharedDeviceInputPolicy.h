#pragma once

#include "JuceIncludes.h"

namespace xtc::audio_device
{
// Control-thread policy. A native ASIO driver owns both directions; choosing an
// unrelated input name can replace the output device in JUCE's manager.
inline bool usesAsio (const juce::AudioDeviceManager& manager)
{
    return manager.getCurrentAudioDeviceType().equalsIgnoreCase ("ASIO");
}

inline void pairAsioOutputAndInput (juce::AudioDeviceManager::AudioDeviceSetup& setup,
                                   bool sameDevice)
{
    setup.inputDeviceName = setup.outputDeviceName;
    setup.useDefaultInputChannels = false;
    if (! sameDevice || setup.outputDeviceName.isEmpty())
    {
        setup.inputChannels.clear();
        if (setup.outputDeviceName.isNotEmpty())
            setup.inputChannels.setRange (0, 2, true);
    }
}

inline juce::BigInteger measurementSelection (const juce::BigInteger& previous,
                                             const juce::BigInteger& opened,
                                             int required)
{
    juce::BigInteger selected;
    for (auto channel = previous.findNextSetBit (0);
         channel >= 0 && selected.countNumberOfSetBits() < required;
         channel = previous.findNextSetBit (channel + 1))
        if (opened[channel]) selected.setBit (channel);
    for (auto channel = opened.findNextSetBit (0);
         channel >= 0 && selected.countNumberOfSetBits() < required;
         channel = opened.findNextSetBit (channel + 1))
        selected.setBit (channel);
    return selected;
}
}
