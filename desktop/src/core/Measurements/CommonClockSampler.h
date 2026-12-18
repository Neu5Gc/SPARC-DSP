#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <vector>
#include <juce_core/juce_core.h>
namespace xtc::measurements::detail
{
// Offline finite-support affine interpolation shared with Layout recovery.
class CommonClockSampler
{
public:
    explicit CommonClockSampler (double ratio) : cutoff (.96 * std::min (1.0, 1.0 / ratio))
    {
        for (int phase = 0; phase <= phases; ++phase)
        {
            double sum = 0.0;
            const double fraction = (double) phase / phases;
            for (int tap = 0; tap < taps; ++tap)
            {
                const double distance = tap - 31 - fraction;
                const double x = juce::MathConstants<double>::pi * distance * cutoff;
                const double window = .42 + .5 * std::cos (juce::MathConstants<double>::pi * distance / 32)
                    + .08 * std::cos (2 * juce::MathConstants<double>::pi * distance / 32);
                const double value = cutoff * (std::abs (x) < 1.0e-12 ? 1.0 : std::sin (x) / x) * window;
                kernels[(size_t) phase][(size_t) tap] = value; sum += value;
            }
            for (auto& value : kernels[(size_t) phase]) value /= sum;
        }
    }
    float sample (const std::vector<float>& channel, double position) const
    {
        const auto index = (size_t) std::floor (position);
        const double fractional = (position - index) * phases;
        const auto phase = (size_t) std::min (phases - 1, (int) fractional);
        const double blend = fractional - phase;
        double value = 0.0;
        for (int tap = 0; tap < taps; ++tap)
            value += channel[index - 31 + (size_t) tap]
                * (kernels[phase][(size_t) tap] * (1 - blend) + kernels[phase + 1][(size_t) tap] * blend);
        return (float) value;
    }
private:
    static constexpr int phases = 1024, taps = 64;
    double cutoff;
    // Heap workspace rather than a half-megabyte thread stack object.
    std::vector<std::array<double, taps>> kernels = std::vector<std::array<double, taps>> (phases + 1);
};
}
