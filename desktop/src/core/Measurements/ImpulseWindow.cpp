#include "ImpulseWindow.h"

#include <algorithm>
#include <cmath>

namespace xtc::measurements
{
namespace
{
int millisecondsToSamples (double milliseconds, double sampleRate) noexcept
{
    if (! std::isfinite (milliseconds) || ! std::isfinite (sampleRate)
        || milliseconds <= 0.0 || sampleRate <= 0.0)
        return 0;
    return std::max (0, (int) std::llround (milliseconds * sampleRate / 1000.0));
}
}

ImpulseIrStartEstimate findRewStyleIrStart (const std::vector<float>& samples,
                                            int validatedDirectPeakSample)
{
    return findRewStyleIrStart (samples, validatedDirectPeakSample, 48000.0);
}

ImpulseIrStartEstimate findRewStyleIrStart (const std::vector<float>& samples,
                                            int validatedDirectPeakSample,
                                            double sampleRate)
{
    ImpulseIrStartEstimate result;
    if (! juce::isPositiveAndBelow (validatedDirectPeakSample, (int) samples.size()))
    {
        result.warning = "Direct peak is unavailable.";
        return result;
    }

    const auto peak = std::abs (samples[(size_t) validatedDirectPeakSample]);
    if (! std::isfinite (peak) || peak <= 0.0f)
    {
        result.warning = "Direct peak is not usable.";
        return result;
    }

    const auto threshold = peak * 0.1f;
    // A zero crossing inside the direct wavelet must not restart the search.
    for (int sample = 0; sample <= validatedDirectPeakSample; ++sample)
    {
        const auto value = std::abs (samples[(size_t) sample]);
        if (! std::isfinite (value))
        {
            result.warning = juce::String::fromUTF8 ("직접음 앞에 잘못된 값이 있습니다. 측정값을 확인하세요.");
            return result;
        }
        if (result.sample < 0 && value >= threshold)
            result.sample = sample;
    }
    if (result.sample <= 0 || ! std::isfinite (sampleRate) || sampleRate <= 0.0
        || validatedDirectPeakSample - result.sample > 0.002 * sampleRate)
    {
        result.warning = juce::String::fromUTF8 ("직접음 시작점을 구분할 수 없습니다. 직접음 피크나 수동 기준을 선택하세요.");
        return result;
    }

    result.reliable = true;
    return result;
}

int resolveImpulseWindowReference (const ImpulseWindowSettings& settings,
                                   int irStartSample,
                                   int directPeakSample) noexcept
{
    switch (settings.referenceMode)
    {
        case ImpulseReferenceMode::irStart: return irStartSample;
        case ImpulseReferenceMode::directPeak: return directPeakSample;
        case ImpulseReferenceMode::manual: return settings.referenceSample;
    }
    return -1;
}

ImpulseWindowMetadata buildImpulseWindow (int sampleCount,
                                          double sampleRate,
                                          const ImpulseWindowSettings& settings)
{
    ImpulseWindowMetadata result;
    if (sampleCount <= 0)
        return result;

    result.weights.assign ((size_t) sampleCount, 1.0f);
    if (settings.type == ImpulseWindowType::off)
        return result;

    result.type = settings.type;

    if (! juce::isPositiveAndBelow (settings.referenceSample, sampleCount))
    {
        result.type = ImpulseWindowType::off;
        result.weights.clear();
        return result;
    }

    const auto reference = settings.referenceSample;
    const auto leftWidth = millisecondsToSamples (settings.leftMs, sampleRate);
    const auto rightWidth = millisecondsToSamples (settings.rightMs, sampleRate);
    result.referenceSample = reference;
    result.leftBoundarySample = std::max (0, reference - leftWidth);
    result.rightBoundarySample = std::min (sampleCount - 1, reference + rightWidth);
    std::fill (result.weights.begin(), result.weights.end(), 0.0f);

    const auto leftSpan = reference - result.leftBoundarySample;
    for (auto sample = result.leftBoundarySample; sample <= reference; ++sample)
    {
        const auto progress = leftSpan > 0 ? (double) (sample - result.leftBoundarySample) / (double) leftSpan : 1.0;
        result.weights[(size_t) sample] = progress < 0.25
            ? (float) (0.5 - 0.5 * std::cos (juce::MathConstants<double>::pi * progress / 0.25))
            : 1.0f;
    }

    const auto rightSpan = result.rightBoundarySample - reference;
    for (auto sample = reference; sample <= result.rightBoundarySample; ++sample)
    {
        const auto progress = rightSpan > 0 ? (double) (sample - reference) / (double) rightSpan : 0.0;
        result.weights[(size_t) sample] = progress <= 0.75
            ? 1.0f
            : (float) (0.5 + 0.5 * std::cos (juce::MathConstants<double>::pi * (progress - 0.75) / 0.25));
    }
    result.weights[(size_t) result.leftBoundarySample] = 0.0f;
    result.weights[(size_t) result.rightBoundarySample] = 0.0f;
    result.weights[(size_t) reference] = 1.0f;

    const auto effectiveRightSamples = result.rightBoundarySample - reference;
    result.minimumValidFrequencyHz = effectiveRightSamples > 0 && sampleRate > 0.0
        ? sampleRate / (double) effectiveRightSamples
        : 0.0;
    return result;
}

std::vector<float> applyImpulseWindow (const std::vector<float>& samples,
                                       const ImpulseWindowMetadata& window)
{
    if (window.weights.empty())
        return samples;

    std::vector<float> result (samples.size(), 0.0f);
    const auto count = std::min (result.size(), window.weights.size());
    for (size_t index = 0; index < count; ++index)
        result[index] = samples[index] * window.weights[index];
    return result;
}
} // namespace xtc::measurements
