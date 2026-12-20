#include "InputConvolutionOperations.h"

#include "JuceIncludes.h"

namespace xtc
{
namespace
{
InputConvolutionConfig* getMutableConvolutionConfig (RoutingState& state, ChannelLayer layer, int channelIndex)
{
    switch (layer)
    {
        case ChannelLayer::inputSource:
            return juce::isPositiveAndBelow (channelIndex, (int) state.inputChannels.size())
                ? &state.inputChannels[(size_t) channelIndex].convolution
                : nullptr;

        case ChannelLayer::hardwareOutput:
            return juce::isPositiveAndBelow (channelIndex, (int) state.outputChannels.size())
                ? &state.outputChannels[(size_t) channelIndex].convolution
                : nullptr;
    }

    return nullptr;
}

const InputConvolutionConfig* getConvolutionConfig (const RoutingState& state, ChannelLayer layer, int channelIndex)
{
    switch (layer)
    {
        case ChannelLayer::inputSource:
            return juce::isPositiveAndBelow (channelIndex, (int) state.inputChannels.size())
                ? &state.inputChannels[(size_t) channelIndex].convolution
                : nullptr;

        case ChannelLayer::hardwareOutput:
            return juce::isPositiveAndBelow (channelIndex, (int) state.outputChannels.size())
                ? &state.outputChannels[(size_t) channelIndex].convolution
                : nullptr;
    }

    return nullptr;
}
}

juce::String buildConvolutionStatusText (const RoutingState& state, ChannelLayer layer, int channelIndex)
{
    const auto* convolution = getConvolutionConfig (state, layer, channelIndex);
    if (convolution == nullptr)
        return {};

    if ((convolution->mode == InputConvolutionMode::customFile
         || convolution->mode == InputConvolutionMode::matrixFile)
        && convolution->filePath.isEmpty())
        return "FIR file missing";

    if (convolution->mode == InputConvolutionMode::customFile && convolution->filePath.isNotEmpty())
        return convolution->sourceChannelIndex >= 0
            ? "Shared FIR ch " + juce::String (convolution->sourceChannelIndex + 1)
            : "Custom FIR";

    if (convolution->mode == InputConvolutionMode::matrixFile && convolution->filePath.isNotEmpty())
        return "From Matrix";

    if (layer == ChannelLayer::inputSource)
    {
        if (channelIndex == 0)
            return "Default L";

        if (channelIndex == 1)
            return "Default R";

        return "Input " + juce::String (channelIndex + 1);
    }

    return "No channel FIR";
}

void assignCustomConvolutionFile (RoutingState& state,
                                  ChannelLayer layer,
                                  int channelIndex,
                                  const juce::String& filePath,
                                  int sourceChannelIndex)
{
    auto* config = getMutableConvolutionConfig (state, layer, channelIndex);
    if (config == nullptr)
        return;

    config->mode = InputConvolutionMode::customFile;
    config->filePath = filePath;
    config->sourceChannelIndex = juce::jmax (-1, sourceChannelIndex);
}

void clearConvolutionAssignment (RoutingState& state, ChannelLayer layer, int channelIndex)
{
    auto* config = getMutableConvolutionConfig (state, layer, channelIndex);
    if (config == nullptr)
        return;

    config->mode = InputConvolutionMode::off;
    config->filePath.clear();
    config->sourceChannelIndex = -1;
}

bool assignMultichannelConvolutionFileToOutputs (RoutingState& state,
                                                 const std::vector<int>& outputIndices,
                                                 const juce::File& sourceFile,
                                                 juce::AudioFormatManager& formatManager,
                                                 double expectedSampleRate,
                                                 juce::String& error)
{
    if (outputIndices.empty() || ! sourceFile.existsAsFile())
    {
        error = "Select at least one Hardware Output and a valid FIR file.";
        return false;
    }

    std::vector<int> uniqueOutputs;
    uniqueOutputs.reserve (outputIndices.size());
    for (const auto output : outputIndices)
    {
        if (! juce::isPositiveAndBelow (output, (int) state.outputChannels.size()))
        {
            error = "The selected Hardware Output is no longer active.";
            return false;
        }
        if (std::find (uniqueOutputs.begin(), uniqueOutputs.end(), output) != uniqueOutputs.end())
        {
            error = "A Hardware Output was selected more than once.";
            return false;
        }
        uniqueOutputs.push_back (output);
    }

    std::unique_ptr<juce::AudioFormatReader> reader (formatManager.createReaderFor (sourceFile));
    if (reader == nullptr || reader->lengthInSamples <= 0)
    {
        error = "The selected file is not a readable FIR audio file.";
        return false;
    }
    if ((int) reader->numChannels != (int) uniqueOutputs.size())
    {
        error = "The FIR file has " + juce::String ((int) reader->numChannels)
              + " channel(s), but " + juce::String ((int) uniqueOutputs.size())
              + " Hardware Output(s) are selected.";
        return false;
    }
    if (! std::isfinite (expectedSampleRate) || expectedSampleRate <= 0.0
        || std::abs (reader->sampleRate - expectedSampleRate) > 0.5)
    {
        error = "The FIR sample rate must match the active output sample rate ("
              + juce::String (expectedSampleRate, 0) + " Hz).";
        return false;
    }

    for (int channel = 0; channel < (int) uniqueOutputs.size(); ++channel)
        assignCustomConvolutionFile (state,
                                     ChannelLayer::hardwareOutput,
                                     uniqueOutputs[(size_t) channel],
                                     sourceFile.getFullPathName(),
                                     channel);

    error.clear();
    return true;
}

} // namespace xtc
