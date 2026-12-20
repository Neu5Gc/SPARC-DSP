#pragma once

#include "JuceIncludes.h"
#include "Audio/Engine/RmsCoefficients.h"

#include "Routing/RoutingModel.h"

#include <memory>
#include <vector>

namespace xtc
{
class MonoDspChain
{
public:
    MonoDspChain();

    void prepare (double sampleRate, int maximumBlockSize);
    void reset();
    void setConfig (const ChannelDspConfig&);
    void process (juce::AudioBuffer<float>& monoBuffer);
    bool isIdentity() const noexcept;

private:
    using Coefficients = juce::dsp::IIR::Coefficients<float>;
    using IirFilter = juce::dsp::ProcessorDuplicator<juce::dsp::IIR::Filter<float>, Coefficients>;

    static Coefficients::Ptr makePeqCoefficients (double sampleRate, const PeqBandConfig&);
    void applyCurrentState();
    void rebuildFilterGraph();

    ChannelDspConfig config;
    double currentSampleRate = 48000.0;
    int maximumBlockSize = 0;
    bool prepared = false;
    juce::dsp::DelayLine<float, juce::dsp::DelayLineInterpolationTypes::Linear> delayLine;
    std::vector<IirFilter> peqFilters;
};

class MonoConvolutionBlock
{
public:
    MonoConvolutionBlock (juce::AudioFormatManager&, int targetChannelCount, int dryTargetChannelIndex);

    void prepare (double sampleRate, int maximumBlockSize);
    void reset();
    void setConfig (const InputConvolutionConfig&);
    void process (const juce::AudioBuffer<float>& monoInput,
                  juce::AudioBuffer<float>& targetBuffer,
                  int targetBaseChannel = 0);
    bool isOff() const noexcept;
    bool hasActiveConvolution() const noexcept;
    std::shared_ptr<const spatial::RmsOutputFir> rmsCoefficients() const noexcept {return rmsFir;}
    int finiteHistorySamples() const noexcept { return customConvolutionLoaded ? loadedHistorySamples : 0; }
    // Control-thread snapshot under the owner's callback lock; no file reads.
    std::optional<InputConvolutionConfig> getActiveConvolutionConfig() const
    {
        if (! hasActiveConvolution()) return std::nullopt;
        return InputConvolutionConfig { loadedMode, loadedFilePath, loadedSourceChannelIndex };
    }
    bool isPrepared() const noexcept;
    bool matchesLoadedConfig (const InputConvolutionConfig&) const noexcept;
    juce::String getLastLoadError() const;

private:
    void rebuildForCurrentState();
    bool loadCustomFile (const juce::File&, juce::String& error);

    juce::AudioFormatManager& formatManager;
    int targetChannelCount = 1;
    int dryTargetChannelIndex = 0;
    InputConvolutionConfig config;
    juce::String loadedFilePath;
    InputConvolutionMode loadedMode = InputConvolutionMode::off;
    int loadedSourceChannelIndex = -1;
    double sampleRate = 48000.0;
    int maximumBlockSize = 0;
    bool prepared = false;
    bool customConvolutionLoaded = false;
    juce::String lastLoadError;
    int loadedImpulseChannelCount = 0;
    int loadedHistorySamples = 0;
    std::vector<float> loadedSingleSampleGains;
    std::shared_ptr<const spatial::RmsOutputFir> rmsFir;
    std::vector<std::unique_ptr<juce::dsp::Convolution>> customConvolvers;
    std::vector<juce::AudioBuffer<float>> workingBuffers;
    juce::AudioBuffer<float> sanitisedInputBuffer;
};
}
