#include "RoutingDsp.h"
#include "Routing/CorrectionEq.h"

#include <cmath>
#include <limits>

namespace xtc
{
namespace
{
constexpr int maximumDelaySamples = 48000;
constexpr double fallbackRoutingSampleRate = 48000.0;
constexpr double maximumCustomImpulseSampleRate = 384000.0;
constexpr double maximumCustomImpulseSeconds = 120.0;

bool isFiniteAndPositive (double value) noexcept
{
    return std::isfinite (value) && value > 0.0;
}

double finiteOr (double value, double fallback) noexcept
{
    return std::isfinite (value) ? value : fallback;
}

double finiteClamped (double value, double minimumValue, double maximumValue, double fallback) noexcept
{
    return juce::jlimit (minimumValue, maximumValue, finiteOr (value, fallback));
}

juce::dsp::ProcessSpec makeMonoSpec (double sampleRate, int maximumBlockSize)
{
    juce::dsp::ProcessSpec spec;
    spec.sampleRate = isFiniteAndPositive (sampleRate) ? sampleRate : fallbackRoutingSampleRate;
    spec.maximumBlockSize = (juce::uint32) juce::jmax (64, maximumBlockSize);
    spec.numChannels = 1;
    return spec;
}

bool impulseBufferContainsOnlyFiniteSamples (const juce::AudioBuffer<float>& impulse) noexcept
{
    for (int channel = 0; channel < impulse.getNumChannels(); ++channel)
    {
        const auto* samples = impulse.getReadPointer (channel);
        for (int sample = 0; sample < impulse.getNumSamples(); ++sample)
            if (! std::isfinite (samples[sample]))
                return false;
    }

    return true;
}

void sanitiseMonoBufferInPlace (juce::AudioBuffer<float>& buffer) noexcept
{
    if (buffer.getNumChannels() == 0)
        return;

    auto* samples = buffer.getWritePointer (0);
    for (int sample = 0; sample < buffer.getNumSamples(); ++sample)
        if (! std::isfinite (samples[sample]))
            samples[sample] = 0.0f;
}

bool monoBufferContainsOnlyFiniteSamples (const juce::AudioBuffer<float>& buffer) noexcept
{
    if (buffer.getNumChannels() == 0)
        return true;

    const auto* samples = buffer.getReadPointer (0);
    for (int sample = 0; sample < buffer.getNumSamples(); ++sample)
        if (! std::isfinite (samples[sample]))
            return false;

    return true;
}

bool copySanitisedMonoInput (const juce::AudioBuffer<float>& source, juce::AudioBuffer<float>& destination)
{
    if (destination.getNumChannels() < 1 || destination.getNumSamples() < source.getNumSamples())
        return false;

    auto* target = destination.getWritePointer (0);
    const auto* input = source.getReadPointer (0);

    for (int sample = 0; sample < source.getNumSamples(); ++sample)
        target[sample] = std::isfinite (input[sample]) ? input[sample] : 0.0f;

    return true;
}
}

MonoDspChain::MonoDspChain()
    : delayLine ((size_t) maximumDelaySamples)
{
}

void MonoDspChain::prepare (double sampleRateToUse, int maximumBlockSizeToUse)
{
    currentSampleRate = isFiniteAndPositive (sampleRateToUse) ? sampleRateToUse : currentSampleRate;
    maximumBlockSize = juce::jmax (64, maximumBlockSizeToUse);
    prepared = true;
    applyCurrentState();
}

void MonoDspChain::reset()
{
    delayLine.reset();

    for (auto& filter : peqFilters)
        filter.reset();
}

void MonoDspChain::setConfig (const ChannelDspConfig& newConfig)
{
    config = newConfig;
    if (prepared)
        applyCurrentState();
}

void MonoDspChain::process (juce::AudioBuffer<float>& monoBuffer)
{
    if (monoBuffer.getNumChannels() == 0 || monoBuffer.getNumSamples() == 0)
        return;

    sanitiseMonoBufferInPlace (monoBuffer);

    const auto gainDb = finiteClamped (config.gainDb, -120.0, 24.0, 0.0);
    monoBuffer.applyGain (juce::Decibels::decibelsToGain ((float) gainDb));

    const auto delayMs = finiteClamped (config.delayMs, 0.0, 1000.0 * ((double) maximumDelaySamples - 1.0) / currentSampleRate, 0.0);
    if (delayMs > 0.0)
    {
        const auto delaySamples = (float) juce::jlimit (0.0,
                                                        (double) maximumDelaySamples - 1.0,
                                                        (delayMs * currentSampleRate) / 1000.0);
        delayLine.setDelay (delaySamples);
        auto* writePointer = monoBuffer.getWritePointer (0);

        for (int sampleIndex = 0; sampleIndex < monoBuffer.getNumSamples(); ++sampleIndex)
        {
            delayLine.pushSample (0, writePointer[sampleIndex]);
            writePointer[sampleIndex] = delayLine.popSample (0);
        }
    }

    juce::dsp::AudioBlock<float> block (monoBuffer);
    juce::dsp::ProcessContextReplacing<float> context (block);

    for (size_t index = 0; index < peqFilters.size(); ++index)
        if (config.peqBands[index].enabled)
            peqFilters[index].process (context);
}

bool MonoDspChain::isIdentity() const noexcept
{
    if (std::abs (config.gainDb) > 1.0e-9 || config.delayMs > 1.0e-9)
        return false;

    for (const auto& band : config.peqBands)
        if (band.enabled)
            return false;

    return true;
}

void MonoDspChain::applyCurrentState()
{
    if (! prepared)
        return;

    const auto spec = makeMonoSpec (currentSampleRate, maximumBlockSize);
    delayLine.prepare (spec);
    rebuildFilterGraph();
    reset();
}

MonoDspChain::Coefficients::Ptr MonoDspChain::makePeqCoefficients (double sampleRate, const PeqBandConfig& band)
{
    return correctionEqCoefficients (sampleRate, band);
}

void MonoDspChain::rebuildFilterGraph()
{
    const auto spec = makeMonoSpec (currentSampleRate, maximumBlockSize);

    if (peqFilters.size() != config.peqBands.size())
    {
        peqFilters.clear();
        peqFilters.resize (config.peqBands.size());

        for (auto& filter : peqFilters)
            filter.prepare (spec);
    }

    for (size_t index = 0; index < peqFilters.size(); ++index)
        *peqFilters[index].state = *makePeqCoefficients (currentSampleRate, config.peqBands[index]);
}

MonoConvolutionBlock::MonoConvolutionBlock (juce::AudioFormatManager& manager,
                                            int targetChannelCountToUse,
                                            int dryTargetChannelIndexToUse)
    : formatManager (manager),
      targetChannelCount (juce::jmax (1, targetChannelCountToUse)),
      dryTargetChannelIndex (dryTargetChannelIndexToUse)
{
    customConvolvers.resize ((size_t) targetChannelCount);
    workingBuffers.resize ((size_t) targetChannelCount);

    for (auto& convolver : customConvolvers)
        convolver = std::make_unique<juce::dsp::Convolution>();
}

void MonoConvolutionBlock::prepare (double sampleRateToUse, int maximumBlockSizeToUse)
{
    sampleRate = isFiniteAndPositive (sampleRateToUse) ? sampleRateToUse : sampleRate;
    maximumBlockSize = juce::jmax (64, maximumBlockSizeToUse);
    prepared = true;
    rebuildForCurrentState();
}

void MonoConvolutionBlock::reset()
{
    for (auto& convolver : customConvolvers)
        convolver->reset();
}

void MonoConvolutionBlock::setConfig (const InputConvolutionConfig& newConfig)
{
    if (config.mode == newConfig.mode
        && config.filePath == newConfig.filePath
        && config.sourceChannelIndex == newConfig.sourceChannelIndex
        && loadedMode == newConfig.mode
        && loadedFilePath == newConfig.filePath
        && loadedSourceChannelIndex == newConfig.sourceChannelIndex)
    {
        config = newConfig;
        return;
    }

    config = newConfig;

    if (prepared)
        rebuildForCurrentState();
}

void MonoConvolutionBlock::process (const juce::AudioBuffer<float>& monoInput,
                                    juce::AudioBuffer<float>& targetBuffer,
                                    int targetBaseChannel)
{
    if (monoInput.getNumChannels() == 0 || monoInput.getNumSamples() == 0)
        return;

    const auto* inputForProcessing = &monoInput;
    juce::AudioBuffer<float> sanitisedInputView;
    if (! monoBufferContainsOnlyFiniteSamples (monoInput))
    {
        if (! copySanitisedMonoInput (monoInput, sanitisedInputBuffer))
            return;

        sanitisedInputView.setDataToReferTo (sanitisedInputBuffer.getArrayOfWritePointers(),
                                             1,
                                             monoInput.getNumSamples());
        inputForProcessing = &sanitisedInputView;
    }

    switch (config.mode)
    {
        case InputConvolutionMode::off:
            if (dryTargetChannelIndex >= 0
                && juce::isPositiveAndBelow (targetBaseChannel + dryTargetChannelIndex, targetBuffer.getNumChannels()))
                targetBuffer.addFrom (targetBaseChannel + dryTargetChannelIndex, 0, *inputForProcessing, 0, 0, inputForProcessing->getNumSamples());
            return;

        case InputConvolutionMode::customFile:
        case InputConvolutionMode::matrixFile:
            break;
    }

    if (! customConvolutionLoaded)
        return;

    const auto processImpulseChannel = [&] (int impulseChannelIndex, int targetChannelOffset)
    {
        if (! juce::isPositiveAndBelow (targetBaseChannel + targetChannelOffset, targetBuffer.getNumChannels()))
            return;

        if (juce::isPositiveAndBelow (impulseChannelIndex, (int) loadedSingleSampleGains.size()))
        {
            const auto gain = loadedSingleSampleGains[(size_t) impulseChannelIndex];
            if (gain != 0.0f)
                targetBuffer.addFrom (targetBaseChannel + targetChannelOffset,
                                      0,
                                      *inputForProcessing,
                                      0,
                                      0,
                                      inputForProcessing->getNumSamples(),
                                      gain);
            return;
        }

        auto& preparedBuffer = workingBuffers[(size_t) impulseChannelIndex];
        if (preparedBuffer.getNumSamples() < inputForProcessing->getNumSamples())
            return;

        juce::AudioBuffer<float> buffer (preparedBuffer.getArrayOfWritePointers(),
                                         1,
                                         inputForProcessing->getNumSamples());
        buffer.clear();
        buffer.copyFrom (0, 0, *inputForProcessing, 0, 0, inputForProcessing->getNumSamples());
        juce::dsp::AudioBlock<float> block (buffer);
        juce::dsp::ProcessContextReplacing<float> context (block);
        customConvolvers[(size_t) impulseChannelIndex]->process (context);
        targetBuffer.addFrom (targetBaseChannel + targetChannelOffset, 0, buffer, 0, 0, inputForProcessing->getNumSamples());
    };

    if (loadedImpulseChannelCount == 1)
    {
        if (dryTargetChannelIndex >= 0)
            processImpulseChannel (0, dryTargetChannelIndex);
        return;
    }

    for (int channel = 0; channel < juce::jmin (loadedImpulseChannelCount, targetChannelCount); ++channel)
        processImpulseChannel (channel, channel);
}

bool MonoConvolutionBlock::isOff() const noexcept
{
    return config.mode == InputConvolutionMode::off;
}

bool MonoConvolutionBlock::hasActiveConvolution() const noexcept
{
    return ! isOff() && customConvolutionLoaded;
}

bool MonoConvolutionBlock::isPrepared() const noexcept
{
    return prepared;
}

bool MonoConvolutionBlock::matchesLoadedConfig (
    const InputConvolutionConfig& expected) const noexcept
{
    if (config.mode != expected.mode
        || config.filePath != expected.filePath
        || config.sourceChannelIndex != expected.sourceChannelIndex)
    {
        return false;
    }

    if (expected.mode == InputConvolutionMode::off)
        return isOff();

    return customConvolutionLoaded
        && loadedMode == expected.mode
        && loadedFilePath == expected.filePath
        && loadedSourceChannelIndex == expected.sourceChannelIndex;
}

juce::String MonoConvolutionBlock::getLastLoadError() const
{
    return lastLoadError;
}

void MonoConvolutionBlock::rebuildForCurrentState()
{
    if (! prepared)
        return;

    juce::dsp::ProcessSpec spec;
    spec.sampleRate = sampleRate;
    spec.maximumBlockSize = (juce::uint32) maximumBlockSize;
    spec.numChannels = 1;

    for (auto& buffer : workingBuffers)
        buffer.setSize (1, maximumBlockSize);
    sanitisedInputBuffer.setSize (1, maximumBlockSize);

    customConvolutionLoaded = false;
    lastLoadError.clear();
    loadedImpulseChannelCount = 0;
    loadedHistorySamples = 0;
    loadedSingleSampleGains.clear();
    rmsFir.reset();
    loadedFilePath.clear();
    loadedMode = InputConvolutionMode::off;
    loadedSourceChannelIndex = -1;

    if ((config.mode == InputConvolutionMode::customFile || config.mode == InputConvolutionMode::matrixFile)
        && config.filePath.isNotEmpty())
    {
        customConvolutionLoaded = loadCustomFile (juce::File (config.filePath),
                                                  lastLoadError);
        if (customConvolutionLoaded)
        {
            loadedFilePath = config.filePath;
            loadedMode = config.mode;
            loadedSourceChannelIndex = config.sourceChannelIndex;
        }
    }
    // JUCE drains pending IR changes during prepare, before the first render.
    for (auto& convolver : customConvolvers)
        convolver->prepare (spec);
    reset();
}

bool MonoConvolutionBlock::loadCustomFile (const juce::File& file,
                                           juce::String& error)
{
    if (! file.existsAsFile())
    {
        error = "The FIR file no longer exists.";
        return false;
    }

    std::unique_ptr<juce::AudioFormatReader> reader (formatManager.createReaderFor (file));
    if (reader == nullptr
        || ! isFiniteAndPositive (reader->sampleRate)
        || reader->sampleRate > maximumCustomImpulseSampleRate
        || reader->lengthInSamples <= 0
        || reader->lengthInSamples > (juce::int64) std::numeric_limits<int>::max())
    {
        error = "The FIR file is unreadable or has an unsupported format.";
        return false;
    }

    const auto maximumImpulseSamples = (juce::int64) std::ceil (reader->sampleRate * maximumCustomImpulseSeconds);
    if (reader->lengthInSamples > maximumImpulseSamples)
    {
        error = "The FIR exceeds the 120-second runtime limit.";
        return false;
    }

    const auto selectsSourceChannel = config.sourceChannelIndex >= 0;
    if (reader->numChannels == 0
        || (selectsSourceChannel
                ? ! juce::isPositiveAndBelow (config.sourceChannelIndex, (int) reader->numChannels)
                : (reader->numChannels != 1 && reader->numChannels != (unsigned int) targetChannelCount)))
    {
        error = "The FIR channel layout does not match this output.";
        return false;
    }

    juce::AudioBuffer<float> impulse ((int) reader->numChannels, (int) reader->lengthInSamples);
    if (! reader->read (&impulse, 0, (int) reader->lengthInSamples, 0, true, true))
    {
        error = "The FIR samples could not be read.";
        return false;
    }

    if (! impulseBufferContainsOnlyFiniteSamples (impulse))
    {
        error = "The FIR contains non-finite samples.";
        return false;
    }

    if(targetChannelCount==1)
    {
        auto snapshot=std::make_shared<spatial::RmsOutputFir>();snapshot->sampleRate=reader->sampleRate;
        const int selected=selectsSourceChannel?config.sourceChannelIndex:0;
        snapshot->taps.assign(impulse.getReadPointer(selected),impulse.getReadPointer(selected)+impulse.getNumSamples());rmsFir=std::move(snapshot);
    }
    // Prepared once with the FIR. The mode gate uses this conservative finite
    // history bound without reopening files or querying a convolver on callback.
    loadedHistorySamples = impulse.getNumSamples() == 1 ? 0
        : (int)std::ceil(impulse.getNumSamples() * sampleRate / reader->sampleRate) + maximumBlockSize;

    if (selectsSourceChannel)
    {
        loadedImpulseChannelCount = 1;
        if (impulse.getNumSamples() == 1)
        {
            loadedSingleSampleGains = { impulse.getSample (config.sourceChannelIndex, 0) };
            error.clear();
            return true;
        }

        juce::AudioBuffer<float> selectedImpulse (1, impulse.getNumSamples());
        selectedImpulse.copyFrom (0, 0, impulse, config.sourceChannelIndex, 0, impulse.getNumSamples());
        customConvolvers[0]->loadImpulseResponse (std::move (selectedImpulse),
                                                  reader->sampleRate,
                                                  juce::dsp::Convolution::Stereo::no,
                                                  juce::dsp::Convolution::Trim::no,
                                                  juce::dsp::Convolution::Normalise::no);
        error.clear();
        return true;
    }

    loadedImpulseChannelCount = (int) reader->numChannels;

    if (impulse.getNumSamples() == 1)
    {
        loadedSingleSampleGains.resize ((size_t) loadedImpulseChannelCount);
        for (int channel = 0; channel < loadedImpulseChannelCount; ++channel)
            loadedSingleSampleGains[(size_t) channel] = impulse.getSample (channel, 0);
        error.clear();
        return true;
    }

    for (int channel = 0; channel < loadedImpulseChannelCount; ++channel)
    {
        juce::AudioBuffer<float> monoImpulse (1, impulse.getNumSamples());
        monoImpulse.copyFrom (0, 0, impulse, channel, 0, impulse.getNumSamples());
        customConvolvers[(size_t) channel]->loadImpulseResponse (std::move (monoImpulse),
                                                                 reader->sampleRate,
                                                                 juce::dsp::Convolution::Stereo::no,
                                                                 juce::dsp::Convolution::Trim::no,
                                                                 juce::dsp::Convolution::Normalise::no);
    }

    error.clear();
    return true;
}
}
