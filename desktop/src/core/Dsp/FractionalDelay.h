#pragma once

#include <vector>

namespace xtc::dsp
{
std::vector<float> applyFractionalDelaySamples (const std::vector<float>& signal, double delaySamples);
std::vector<float> applyFractionalDelaySeconds (const std::vector<float>& signal, double sampleRate, double delaySeconds);
}
