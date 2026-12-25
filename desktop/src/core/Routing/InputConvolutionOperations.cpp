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
        return juce::String::fromUTF8 ("FIR 파일 없음");

    if (convolution->mode == InputConvolutionMode::customFile && convolution->filePath.isNotEmpty())
        return convolution->sourceChannelIndex >= 0
            ? juce::String::fromUTF8 ("다채널 FIR의 ") + juce::String (convolution->sourceChannelIndex + 1) + juce::String::fromUTF8 ("번")
            : juce::String::fromUTF8 ("직접 지정한 FIR");

    if (convolution->mode == InputConvolutionMode::matrixFile && convolution->filePath.isNotEmpty())
        return juce::String::fromUTF8 ("행렬 FIR");

    if (layer == ChannelLayer::inputSource)
    {
        if (channelIndex == 0)
            return "Default L";

        if (channelIndex == 1)
            return "Default R";

        return "Input " + juce::String (channelIndex + 1);
    }

    return juce::String::fromUTF8 ("개별 FIR 없음");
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
        error = juce::String::fromUTF8 ("물리 출력을 하나 이상 고르고 있는 FIR 파일을 선택하세요.");
        return false;
    }

    std::vector<int> uniqueOutputs;
    uniqueOutputs.reserve (outputIndices.size());
    for (const auto output : outputIndices)
    {
        if (! juce::isPositiveAndBelow (output, (int) state.outputChannels.size()))
        {
            error = juce::String::fromUTF8 ("선택한 물리 출력이 더는 켜져 있지 않습니다. 출력을 다시 고르세요.");
            return false;
        }
        if (std::find (uniqueOutputs.begin(), uniqueOutputs.end(), output) != uniqueOutputs.end())
        {
            error = juce::String::fromUTF8 ("같은 물리 출력을 두 번 골랐습니다. 출력을 다시 고르세요.");
            return false;
        }
        uniqueOutputs.push_back (output);
    }

    std::unique_ptr<juce::AudioFormatReader> reader (formatManager.createReaderFor (sourceFile));
    if (reader == nullptr || reader->lengthInSamples <= 0)
    {
        error = juce::String::fromUTF8 ("선택한 파일을 FIR로 읽을 수 없습니다. WAV 또는 AIFF 파일을 고르세요.");
        return false;
    }
    if ((int) reader->numChannels != (int) uniqueOutputs.size())
    {
        error = juce::String::fromUTF8 ("FIR 파일의 채널 수(") + juce::String ((int) reader->numChannels)
              + juce::String::fromUTF8 ("개)와 고른 물리 출력 수(") + juce::String ((int) uniqueOutputs.size())
              + juce::String::fromUTF8 ("개)가 다릅니다. 같은 수로 맞추세요.");
        return false;
    }
    if (! std::isfinite (expectedSampleRate) || expectedSampleRate <= 0.0
        || std::abs (reader->sampleRate - expectedSampleRate) > 0.5)
    {
        error = juce::String::fromUTF8 ("FIR의 샘플레이트가 출력과 다릅니다. ") + juce::String (expectedSampleRate, 0)
              + juce::String::fromUTF8 (" Hz FIR를 고르세요.");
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
