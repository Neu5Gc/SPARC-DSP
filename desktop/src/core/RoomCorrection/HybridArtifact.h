#pragma once
#include <juce_core/juce_core.h>
namespace xtc::room
{
// Worker only. Caller confirms common time and gain before applying.
juce::var designHybrid(const juce::File &wav, const juce::File &directory, bool active);
} // namespace xtc::room
