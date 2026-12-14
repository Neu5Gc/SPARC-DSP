#pragma once
#include <vector>

namespace acoustic
{
struct MicPoint
{
    double frequencyHz, correctionDb; // signed gain to add, not the microphone response
};
using MicCurve = std::vector<MicPoint>;

// Offline 48 kHz mono/stereo. Supply no curves for bypass, one shared curve,
// or one per ear. Returns the full linear convolution, or empty on invalid input.
std::vector<std::vector<float>> correctMicrophone(
    const std::vector<std::vector<float>>& channels, const std::vector<MicCurve>& curves);
}
