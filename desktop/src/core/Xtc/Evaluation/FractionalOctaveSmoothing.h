#pragma once

#include "JuceIncludes.h"

#include <cmath>
#include <functional>
#include <vector>

namespace xtc
{
enum class FractionalOctaveSmoothingMode
{
    off = 0,
    octave48,
    octave24,
    octave12,
    octave6,
    octave3
};

inline FractionalOctaveSmoothingMode smoothingModeFromComboId (int comboId) noexcept
{
    switch (comboId)
    {
        case 2: return FractionalOctaveSmoothingMode::octave48;
        case 3: return FractionalOctaveSmoothingMode::octave24;
        case 4: return FractionalOctaveSmoothingMode::octave12;
        case 5: return FractionalOctaveSmoothingMode::octave6;
        case 6: return FractionalOctaveSmoothingMode::octave3;
        default: return FractionalOctaveSmoothingMode::off;
    }
}

inline int smoothingComboId (FractionalOctaveSmoothingMode mode) noexcept
{
    return static_cast<int> (mode) + 1;
}

inline double smoothingOctaveDivisor (FractionalOctaveSmoothingMode mode) noexcept
{
    switch (mode)
    {
        case FractionalOctaveSmoothingMode::octave48: return 48.0;
        case FractionalOctaveSmoothingMode::octave24: return 24.0;
        case FractionalOctaveSmoothingMode::octave12: return 12.0;
        case FractionalOctaveSmoothingMode::octave6:  return 6.0;
        case FractionalOctaveSmoothingMode::octave3:  return 3.0;
        case FractionalOctaveSmoothingMode::off:
        default: return 0.0;
    }
}

inline juce::String smoothingModeLabel (FractionalOctaveSmoothingMode mode) noexcept
{
    switch (mode)
    {
        case FractionalOctaveSmoothingMode::octave48: return "Smoothed (1/48 octave)";
        case FractionalOctaveSmoothingMode::octave24: return "Smoothed (1/24 octave)";
        case FractionalOctaveSmoothingMode::octave12: return "Smoothed (1/12 octave)";
        case FractionalOctaveSmoothingMode::octave6:  return "Smoothed (1/6 octave)";
        case FractionalOctaveSmoothingMode::octave3:  return "Smoothed (1/3 octave)";
        case FractionalOctaveSmoothingMode::off:
        default: return "Raw (no smoothing)";
    }
}

template <typename T>
std::vector<T> resampleSpectrumToFrequencies (const std::vector<T>& sourceFrequencies,
                                              const std::vector<T>& sourceMagnitudes,
                                              const std::vector<T>& targetFrequencies)
{
    std::vector<T> resampled (targetFrequencies.size(), (T) 0);

    const auto usableSize = juce::jmin (sourceFrequencies.size(), sourceMagnitudes.size());

    if (usableSize == 0)
        return resampled;

    if (usableSize == 1)
    {
        std::fill (resampled.begin(), resampled.end(), sourceMagnitudes.front());
        return resampled;
    }

    size_t sourceIndex = 1;

    for (size_t index = 0; index < targetFrequencies.size(); ++index)
    {
        const auto targetFrequency = targetFrequencies[index];

        while (sourceIndex + 1 < usableSize && sourceFrequencies[sourceIndex] < targetFrequency)
            ++sourceIndex;

        const auto rightIndex = juce::jlimit ((size_t) 1, usableSize - 1, sourceIndex);
        const auto leftIndex = rightIndex - 1;
        const auto leftFrequency = sourceFrequencies[leftIndex];
        const auto rightFrequency = sourceFrequencies[rightIndex];
        const auto leftMagnitude = sourceMagnitudes[leftIndex];
        const auto rightMagnitude = sourceMagnitudes[rightIndex];

        if (rightFrequency <= leftFrequency)
        {
            resampled[index] = leftMagnitude;
            continue;
        }

        const auto alpha = (targetFrequency - leftFrequency) / (rightFrequency - leftFrequency);
        resampled[index] = juce::jmap ((T) alpha, leftMagnitude, rightMagnitude);
    }

    return resampled;
}

template <typename T>
std::vector<T> applyFractionalOctaveSmoothingToTargetAxis (const std::vector<T>& sourceFrequencies,
                                                           const std::vector<T>& sourceMagnitudes,
                                                           const std::vector<T>& targetFrequencies,
                                                           FractionalOctaveSmoothingMode mode,
                                                           T minimumFrequency,
                                                           size_t firstOutput = 0,
                                                           size_t outputEnd = (size_t) -1,
                                                           const std::function<bool()>& shouldStop = {})
{
    // Never publish a partially smoothed curve.
    if (shouldStop && shouldStop())
        return {};
    // Restrict computed outputs without trimming the kernel source axis. Values
    // outside this range remain unsmoothed; existing callers compute all bins.
    std::vector<T> resampledMagnitudes;
    const auto sameAxis = sourceFrequencies.size() == targetFrequencies.size()
                       && sourceMagnitudes.size() == targetFrequencies.size()
                       && std::equal (sourceFrequencies.begin(),
                                      sourceFrequencies.end(),
                                      targetFrequencies.begin());

    if (sameAxis)
    {
        resampledMagnitudes = sourceMagnitudes;
    }
    else
    {
        resampledMagnitudes = resampleSpectrumToFrequencies (sourceFrequencies,
                                                             sourceMagnitudes,
                                                             targetFrequencies);
    }

    if (mode == FractionalOctaveSmoothingMode::off || targetFrequencies.empty())
        return resampledMagnitudes;

    const auto divisor = smoothingOctaveDivisor (mode);
    if (divisor <= 0.0)
        return resampledMagnitudes;

    // Match REW-style fractional-octave smoothing more closely by using
    // a Gaussian kernel in log-frequency with the requested octave bandwidth.
    const auto bandwidthOctaves = 1.0 / divisor;
    const auto sigmaOctaves = bandwidthOctaves / (2.0 * std::sqrt (2.0 * std::log (2.0)));
    const auto cutoffOctaves = sigmaOctaves * 3.0;
    const auto lowerRatio = std::pow (2.0, -cutoffOctaves);
    const auto upperRatio = std::pow (2.0, cutoffOctaves);

    auto smoothedMagnitudes = resampledMagnitudes;
    size_t left = 0;
    size_t right = 0;

    for (size_t index = firstOutput; index < std::min (outputEnd, targetFrequencies.size()); ++index)
    {
        if ((index - firstOutput) % 256 == 0 && shouldStop && shouldStop())
            return {};
        const auto centerFrequency = juce::jmax ((T) 1.0, juce::jmax (minimumFrequency, targetFrequencies[index]));
        const auto minimumWindowFrequency = centerFrequency * (T) lowerRatio;
        const auto maximumWindowFrequency = centerFrequency * (T) upperRatio;

        while (left < targetFrequencies.size() && targetFrequencies[left] < minimumWindowFrequency)
            ++left;

        if (right < left)
            right = left;

        while (right < targetFrequencies.size() && targetFrequencies[right] <= maximumWindowFrequency)
            ++right;

        double weightedSum = 0.0;
        double weightSum = 0.0;

        for (size_t sample = left; sample < right; ++sample)
        {
            if ((sample - left) % 1024 == 1023 && shouldStop && shouldStop())
                return {};
            const auto frequency = juce::jmax ((T) 1.0, juce::jmax (minimumFrequency, targetFrequencies[sample]));
            const auto deltaOctaves = std::log2 ((double) frequency / (double) centerFrequency);
            const auto normalisedDelta = deltaOctaves / sigmaOctaves;
            const auto weight = std::exp (-0.5 * normalisedDelta * normalisedDelta);
            weightedSum += weight * (double) resampledMagnitudes[sample];
            weightSum += weight;
        }

        smoothedMagnitudes[index] = weightSum > 0.0
            ? (T) (weightedSum / weightSum)
            : resampledMagnitudes[index];
    }

    return smoothedMagnitudes;
}
} // namespace xtc
