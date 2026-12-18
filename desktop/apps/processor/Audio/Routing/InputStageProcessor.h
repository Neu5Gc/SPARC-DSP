#pragma once

#include "JuceIncludes.h"

#include "Routing/RoutingModel.h"

#include <vector>

namespace xtc
{
class InputStageProcessor
{
public:
    InputStageProcessor() = default;

    void prepare (double sampleRate, int maximumBlockSize, size_t channelCount);
    void reset();
    void setInputPreampDb (double newInputPreampDb, bool smooth = false);
    // Two banks in the same callback share one gain clock. The upper bank
    // may have been dormant for many blocks of PCM before MAT arrived.
    void mirrorPreamp(const InputStageProcessor& source) noexcept { inputPreamp = source.inputPreamp; }
    void setMuted (int channel, bool shouldBeMuted);
    bool isMuted (int channel) const noexcept;
    bool isSettled() const noexcept
    {return !inputPreamp.isSmoothing()&&std::none_of(muteGains.begin(),muteGains.end(),[](const auto& gain){return gain.isSmoothing();});}
    /** Copies mute targets and complete in-flight ramps into an already prepared
        replacement without resizing either processor. At a different sample
        rate, a fresh 15 ms ramp starts from the copied current gain. */
    void copyMuteStateToPrepared (InputStageProcessor& target) const noexcept;
    // Control-thread preparation; coefficients and all histories are allocated here.
    bool prepareTone (const InputToneConfig&, juce::String& error);
    void copyStateToPrepared (InputStageProcessor& target) const noexcept;
    void resetToneHistory() noexcept;
    void render (const juce::AudioBuffer<float>& inputBuffer, juce::AudioBuffer<float>& programBusBuffer,
                 bool applyProgrammeTone = true);

private:
    void applyMuting (juce::AudioBuffer<float>& inputBuffer);
    void applyTone (juce::AudioBuffer<float>&) noexcept;

    InputToneConfig toneConfig;
    std::vector<std::array<float, 5>> toneCoefficients;
    std::vector<std::array<double, 2>> toneHistory;
    bool toneWasApplied = false;
    bool toneReady = true;

    static constexpr double muteRampSeconds = 0.015;

    std::vector<bool> mutedChannels;
    std::vector<juce::SmoothedValue<float>> muteGains;
    juce::AudioBuffer<float> inputWorkingBuffer;
    juce::SmoothedValue<float> inputPreamp { 1.0f };
    double currentSampleRate = 48000.0;
    int currentBlockSize = 512;
};
} // namespace xtc
