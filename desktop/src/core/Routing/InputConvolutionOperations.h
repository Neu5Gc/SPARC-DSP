#pragma once

#include "RoutingModel.h"

namespace xtc
{
juce::String buildConvolutionStatusText (const RoutingState& state, ChannelLayer layer, int channelIndex);
void assignCustomConvolutionFile (RoutingState& state,
                                  ChannelLayer layer,
                                  int channelIndex,
                                  const juce::String& filePath,
                                  int sourceChannelIndex = -1);
void clearConvolutionAssignment (RoutingState& state, ChannelLayer layer, int channelIndex);
bool assignMultichannelConvolutionFileToOutputs (RoutingState& state,
                                                 const std::vector<int>& outputIndices,
                                                 const juce::File& sourceFile,
                                                 juce::AudioFormatManager& formatManager,
                                                 double expectedSampleRate,
                                                 juce::String& error);

} // namespace xtc
