#include "InputStageProcessor.h"
#include "Routing/CorrectionEq.h"

#include <cmath>
#include <limits>

namespace xtc
{
void InputStageProcessor::prepare (double sampleRate, int maximumBlockSize, size_t channelCount)
{
    currentSampleRate = std::isfinite (sampleRate) && sampleRate > 0.0 ? sampleRate : currentSampleRate;
    currentBlockSize = juce::jmax (64, maximumBlockSize);
    inputPreamp.reset (currentSampleRate, 0.015);
    inputWorkingBuffer.setSize ((int) juce::jmax ((size_t) 1, channelCount), currentBlockSize, false, false, true);
    mutedChannels.resize (channelCount);
    muteGains.resize (channelCount, juce::SmoothedValue<float> { 1.0f });
    for (size_t channel = 0; channel < channelCount; ++channel)
    {
        muteGains[channel].reset (currentSampleRate, muteRampSeconds);
        // Device preparation clears ramp history, but retains mute selection.
        muteGains[channel].setCurrentAndTargetValue (mutedChannels[channel] ? 0.0f : 1.0f);
    }
    juce::String ignored;
    prepareTone (toneConfig, ignored);
}

void InputStageProcessor::reset()
{
    inputPreamp.setCurrentAndTargetValue (inputPreamp.getTargetValue());
    for (auto& gain : muteGains)
        gain.setCurrentAndTargetValue (gain.getTargetValue());
    resetToneHistory();
}

void InputStageProcessor::setInputPreampDb (double newInputPreampDb, bool smooth)
{
    const auto gain = juce::Decibels::decibelsToGain ((float) newInputPreampDb);
    if (smooth) inputPreamp.setTargetValue (gain);
    else inputPreamp.setCurrentAndTargetValue (gain);
}

void InputStageProcessor::setMuted (int channel, bool shouldBeMuted)
{
    if (juce::isPositiveAndBelow (channel, (int) mutedChannels.size()))
    {
        mutedChannels[(size_t) channel] = shouldBeMuted;
        muteGains[(size_t) channel].setTargetValue (shouldBeMuted ? 0.0f : 1.0f);
    }
}

bool InputStageProcessor::isMuted (int channel) const noexcept
{
    if (! juce::isPositiveAndBelow (channel, (int) mutedChannels.size()))
        return false;

    return mutedChannels[(size_t) channel];
}

void InputStageProcessor::copyMuteStateToPrepared (
    InputStageProcessor& target) const noexcept
{
    const auto targetChannels = juce::jmin (target.mutedChannels.size(),
                                            target.muteGains.size());
    for (size_t channel = 0; channel < targetChannels; ++channel)
    {
        target.mutedChannels[channel] = channel < mutedChannels.size()
                                       ? mutedChannels[channel]
                                       : false;
        auto& destination = target.muteGains[channel];
        if (channel < muteGains.size() && currentSampleRate == target.currentSampleRate)
            destination = muteGains[channel];
        else
        {
            // Countdown is measured in samples, so only same-rate replacements
            // can copy it exactly. Keep continuity at a new rate without carrying
            // the old rate's ramp duration into future mute requests.
            destination.reset (target.currentSampleRate, muteRampSeconds);
            destination.setCurrentAndTargetValue (channel < muteGains.size()
                ? muteGains[channel].getCurrentValue() : 1.0f);
            destination.setTargetValue (target.mutedChannels[channel] ? 0.0f : 1.0f);
            if (! destination.isSmoothing())
                destination.setCurrentAndTargetValue (target.mutedChannels[channel] ? 0.0f : 1.0f);
        }
    }
}

bool InputStageProcessor::prepareTone (const InputToneConfig& config, juce::String& error)
{
    // A lifecycle reprepare may have changed rate/capacity. Never run the old
    // bank after failed preparation, even if its storage is still retained.
    toneReady = false;
    if (! validInputToneConfig (config))
    {
        error = "Invalid content input EQ settings.";
        return false;
    }
    std::vector<std::array<float, 5>> prepared;
    if (config.enabled)
        for (const auto& band : config.peqBands)
            if (band.enabled)
            {
                const auto coefficients = correctionEqCoefficients (currentSampleRate, band);
                std::array<float, 5> values;
                std::copy_n (coefficients->getRawCoefficients(), values.size(), values.begin());
                if (! std::all_of (values.begin(), values.end(), [] (float v) { return std::isfinite (v); })
                    || 1.0 + (double) values[3] + values[4] <= 0.0
                    || 1.0 - (double) values[3] + values[4] <= 0.0
                    || 1.0 - (double) values[4] <= 0.0)
                {
                    error = "Content EQ is not stable at this sample rate. Adjust its frequency or Q.";
                    return false;
                }
                prepared.push_back (values);
            }
    toneConfig = config;
    toneCoefficients = std::move (prepared);
    toneHistory.assign (mutedChannels.size() * toneCoefficients.size(), {});
    resetToneHistory();
    toneReady = true;
    error.clear();
    return true;
}

void InputStageProcessor::resetToneHistory() noexcept
{
    std::fill (toneHistory.begin(), toneHistory.end(), std::array<double, 2> {});
    toneWasApplied = false;
}

void InputStageProcessor::copyStateToPrepared (InputStageProcessor& target) const noexcept
{
    copyMuteStateToPrepared (target);
    // A tone-only replacement must not jump to the end of an input-gain ramp.
    // A deliberately changed target belongs to the newly prepared owner.
    if (inputPreamp.getTargetValue() == target.inputPreamp.getTargetValue())
    {
        if (currentSampleRate == target.currentSampleRate)
            target.inputPreamp = inputPreamp;
        else
        {
            target.inputPreamp.setCurrentAndTargetValue (inputPreamp.getCurrentValue());
            target.inputPreamp.setTargetValue (inputPreamp.getTargetValue());
        }
    }
    if (toneReady && target.toneReady && toneConfig == target.toneConfig && currentSampleRate == target.currentSampleRate
        && toneHistory.size() == target.toneHistory.size())
    {
        std::copy (toneHistory.begin(), toneHistory.end(), target.toneHistory.begin());
        target.toneWasApplied = toneWasApplied;
    }
}

void InputStageProcessor::applyTone (juce::AudioBuffer<float>& buffer) noexcept
{
    const auto gain = juce::Decibels::decibelsToGain ((float) toneConfig.gainDb);
    const auto bands = toneCoefficients.size();
    for (int channel = 0; channel < juce::jmin (buffer.getNumChannels(), (int) mutedChannels.size()); ++channel)
    {
        auto* samples = buffer.getWritePointer (channel);
        for (size_t band = 0; band < bands; ++band)
        {
            const auto& c = toneCoefficients[band];
            auto& state = toneHistory[(size_t) channel * bands + band];
            auto z1 = state[0], z2 = state[1];
            for (int sample = 0; sample < buffer.getNumSamples(); ++sample)
            {
                const auto x = (double) samples[sample];
                const auto y = c[0] * x + z1;
                z1 = c[1] * x - c[3] * y + z2;
                z2 = c[2] * x - c[4] * y;
                if (! std::isfinite (x) || ! std::isfinite (y)
                    || std::abs (y) > std::numeric_limits<float>::max()
                    || ! std::isfinite (z1) || ! std::isfinite (z2))
                {
                    // Leave an explicit invalid sample for downstream peak/fault
                    // reporting and protection; never retain a poisoned IIR tail.
                    samples[sample] = std::numeric_limits<float>::quiet_NaN();
                    z1 = z2 = 0.0;
                }
                else samples[sample] = (float) y;
            }
            state = { std::abs (z1) < 1.0e-30 ? 0.0 : z1,
                      std::abs (z2) < 1.0e-30 ? 0.0 : z2 };
        }
        juce::FloatVectorOperations::multiply (samples, gain, buffer.getNumSamples());
    }
}

void InputStageProcessor::render (const juce::AudioBuffer<float>& inputBuffer, juce::AudioBuffer<float>& programBusBuffer,
                                bool applyProgrammeTone)
{
    if (inputBuffer.getNumSamples() == 0 || programBusBuffer.getNumChannels() < programBusWidth)
        return;

    const auto requiredSamples = inputBuffer.getNumSamples();
    if (requiredSamples > inputWorkingBuffer.getNumSamples()
        || inputBuffer.getNumChannels() > inputWorkingBuffer.getNumChannels()) return;
    if (! toneReady && applyProgrammeTone)
    {
        // Signal the existing final peak/fault observer and output protection.
        // Failed preparation must never silently bypass a requested tone bank.
        for (int channel = 0; channel < juce::jmin (inputBuffer.getNumChannels(), programBusBuffer.getNumChannels()); ++channel)
            programBusBuffer.setSample (channel, 0, std::numeric_limits<float>::quiet_NaN());
        return;
    }
    const auto muteNeedsGain = std::any_of (muteGains.begin(), muteGains.end(),
        [] (const auto& gain) { return gain.isSmoothing() || gain.getCurrentValue() != 1.0f; });
    const auto toneActive = toneConfig.enabled && applyProgrammeTone;
    if (toneActive != toneWasApplied)
    {
        resetToneHistory();
        toneWasApplied = toneActive;
    }
    const auto requiresWorkingCopy = toneActive || inputPreamp.getTargetValue() != 1.0f || inputPreamp.isSmoothing()
                                  || muteNeedsGain;
    const juce::AudioBuffer<float>* routedInput = &inputBuffer;
    juce::AudioBuffer<float> inputWorkingView;

    if (requiresWorkingCopy)
    {
        const auto requiredChannels = juce::jmax (1, inputBuffer.getNumChannels());
        if (requiredChannels > inputWorkingBuffer.getNumChannels()
            || requiredSamples > inputWorkingBuffer.getNumSamples())
            return;

        // The backing buffer is prepared off the audio thread. This view carries the
        // current callback length without resizing or allocating in render().
        inputWorkingView.setDataToReferTo (inputWorkingBuffer.getArrayOfWritePointers(),
                                           requiredChannels,
                                           requiredSamples);
        inputWorkingView.clear();
        for (int channel = 0; channel < juce::jmin (requiredChannels, inputBuffer.getNumChannels()); ++channel)
            inputWorkingView.copyFrom (channel, 0, inputBuffer, channel, 0, requiredSamples);
        if (toneActive)
        {
            inputPreamp.applyGain (inputWorkingView, requiredSamples);
            applyTone (inputWorkingView);
            applyMuting (inputWorkingView);
        }
        else
        {
            // Retain the exact legacy order when tone is disabled/bypassed.
            applyMuting (inputWorkingView);
            inputPreamp.applyGain (inputWorkingView, requiredSamples);
        }
        routedInput = &inputWorkingView;
    }

    const auto inputCount = juce::jmin ((int) muteGains.size(),
        juce::jmin (routedInput->getNumChannels(), programBusBuffer.getNumChannels()));
    for (int channel = 0; channel < inputCount; ++channel)
        programBusBuffer.addFrom (channel, 0, *routedInput, channel, 0, requiredSamples);
}

void InputStageProcessor::applyMuting (juce::AudioBuffer<float>& inputBuffer)
{
    const auto channelsToProcess = juce::jmin (inputBuffer.getNumChannels(), (int) muteGains.size());
    for (int channel = 0; channel < channelsToProcess; ++channel)
    {
        auto& gain = muteGains[(size_t) channel];
        if (gain.isSmoothing())
            gain.applyGain (inputBuffer.getWritePointer (channel), inputBuffer.getNumSamples());
        else if (gain.getCurrentValue() == 0.0f)
            inputBuffer.clear (channel, 0, inputBuffer.getNumSamples());
    }
}
} // namespace xtc
