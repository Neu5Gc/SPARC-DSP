#pragma once

#include "BrirData.h"

namespace xtc
{
// Control/background-thread Project staging. Uses the immutable in-memory
// source, so the original recording file need not exist. The WAV is float32
// FLL, FLR, FRL, FRR: Speaker L -> Ear L, Speaker L -> Ear R,
// Speaker R -> Ear L, Speaker R -> Ear R. No gain, clipping or trim is applied.
// A WAV sample rate must be a positive whole number of Hz and its byte rate
// must fit the WAV writer. Unsupported rates are rejected, never rounded.
// The target's parent must already exist. A verified sibling temporary replaces
// the exact target path only on success; failures preserve an existing target.
bool saveBrirProjectWav (const juce::File& target, const BrirData& source,
                         juce::String& error);
} // namespace xtc
