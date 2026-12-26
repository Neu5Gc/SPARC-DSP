// SPDX-License-Identifier: AGPL-3.0-only
#pragma once

#include "../../Audio/MeasurementAudioEngine.h"

#include <array>
#include <map>

namespace xtc::measurement_ui
{
// Identifies the microphone device of the current input mask.
inline juce::String measurementInputDevice (const MeasurementAudioEngine& engine)
{
    return engine.measurementMicrophoneId() + "|" + engine.measurementMicrophoneName();
}

// The physical inputs the user chose on each microphone device, for as long as the page lives.
// Only the user replaces a choice: after an unplug JUCE opens a default device for a moment.
class MeasurementInputMemory
{
public:
    // A role without a choice gets the first free active input, found again each time.
    // The result can contain chosen inputs that are not active now.
    std::array<int, 2> inputsFor (const juce::String& device, const juce::BigInteger& active, int roles = 2) const
    {
        const auto chosen = devices.find (device);
        auto inputs = chosen != devices.end() ? chosen->second : std::array<int, 2> { -1, -1 };
        for (int role = 0; role < roles; ++role)
        {
            const auto other = inputs[(size_t) (1 - role)];
            if (inputs[(size_t) role] >= 0 || (other >= 0 && ! active[other])) continue;
            auto input = active.findNextSetBit (0);
            if (input >= 0 && input == other) input = active.findNextSetBit (input + 1);
            inputs[(size_t) role] = input;
        }
        return inputs;
    }

    void choose (const juce::String& device, std::array<int, 2> inputs) { devices[device] = inputs; }

    static juce::String missingText (const std::array<int, 2>& inputs, const juce::BigInteger& active)
    {
        juce::StringArray missing;
        for (const auto input : inputs)
            if (input >= 0 && ! active[input]) missing.add (juce::String (input + 1));
        if (missing.isEmpty()) return {};
        return juce::String::fromUTF8 ("이 장치에서 쓰던 입력 ") + missing.joinIntoString (", ")
            + juce::String::fromUTF8 ("번을 지금 사용할 수 없습니다. 오디오 장치 설정에서 입력을 켜거나 다른 입력을 선택하세요.");
    }

private:
    std::map<juce::String, std::array<int, 2>> devices;
};
}
