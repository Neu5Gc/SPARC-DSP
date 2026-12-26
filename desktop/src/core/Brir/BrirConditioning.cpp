#include "BrirConditioning.h"
#include "Spatialization/FftPlanCache.h"

#include <cmath>

namespace xtc
{
namespace
{
constexpr double defaultTimeWindowPrerollMs = 0.25;
constexpr double minimumFdwWindowMs = 1.5;
constexpr int minimumFdwWindowSamples = 64;

int nextPowerOfTwo (int value)
{
    auto result = 1;

    while (result < value)
        result <<= 1;

    return result;
}

float computePeakAbs (const std::vector<float>& samples)
{
    auto peak = 0.0f;

    for (const auto sample : samples)
        if (std::isfinite (sample))
            peak = juce::jmax (peak, std::abs (sample));

    return peak;
}

} // namespace

int conditioningModeComboId (BrirConditioningMode mode) noexcept
{
    switch (mode)
    {
        case BrirConditioningMode::fdw:        return 2;
        case BrirConditioningMode::timeWindow: return 3;
        case BrirConditioningMode::original:
        default:                              return 1;
    }
}

BrirConditioningMode conditioningModeFromComboId (int comboId) noexcept
{
    switch (comboId)
    {
        case 2: return BrirConditioningMode::fdw;
        case 3: return BrirConditioningMode::timeWindow;
        case 1:
        default:
            return BrirConditioningMode::original;
    }
}

juce::String describeConditioningMode (const BrirConditioningOptions& options)
{
    switch (options.mode)
    {
        case BrirConditioningMode::fdw:
            return "FDW (" + juce::String (options.fdwCycles, 1) + " cycles)";

        case BrirConditioningMode::timeWindow:
            return "Time Window (" + juce::String (options.timeWindowMs, 1) + " ms)";

        case BrirConditioningMode::original:
        default:
            return "Original";
    }
}

int findPeakIndex (const std::vector<float>& samples)
{
    auto peakIndex = 0;
    auto peakValue = 0.0f;

    for (int index = 0; index < (int) samples.size(); ++index)
    {
        const auto sample = samples[(size_t) index];

        if (! std::isfinite (sample))
            continue;

        const auto magnitude = std::abs (sample);

        if (magnitude > peakValue)
        {
            peakValue = magnitude;
            peakIndex = index;
        }
    }

    return peakIndex;
}

std::vector<float> applyFdwToImpulse (const std::vector<float>& input,
                                      double sampleRate,
                                      int centerSample,
                                      double cycles)
{
    static const std::function<bool()> neverCancel = [] { return false; };
    return applyFdwToImpulseCancellable (
        input, sampleRate, centerSample, cycles, neverCancel);
}

std::vector<float> applyFdwToImpulseCancellable (
    const std::vector<float>& input,
    double sampleRate,
    int centerSample,
    double cycles,
    const std::function<bool()>& shouldCancel)
{
    if (shouldCancel && shouldCancel())
        return {};
    if (input.empty())
        return {};

    if (! std::isfinite (sampleRate) || sampleRate <= 0.0 || ! std::isfinite (cycles) || cycles <= 0.0)
        return input;

    if (! juce::isPositiveAndBelow (centerSample, (int) input.size()))
        centerSample = findPeakIndex (input);

    if (! juce::isPositiveAndBelow (centerSample, (int) input.size()))
        return input;

    const auto fftSize = nextPowerOfTwo ((int) input.size());
    const auto fftOrder = (int) std::log2 ((double) fftSize);
    const xtc::spatial::FftPlanCache::Lease fftPlan (fftOrder);
    const auto& fft = fftPlan.fft();
    std::vector<juce::dsp::Complex<float>> spectrum ((size_t) fftSize);
    std::vector<juce::dsp::Complex<float>> timeDomain ((size_t) fftSize);

    for (int bin = 0; bin <= fftSize / 2; ++bin)
    {
        if ((bin & 7) == 0 && shouldCancel && shouldCancel())
            return {};
        if (bin == 0)
        {
            double sum = 0.0;

            for (const auto sample : input)
                if (std::isfinite (sample))
                    sum += sample;

            spectrum[(size_t) bin] = { (float) sum, 0.0f };
            continue;
        }

        const auto frequency = (double) bin * sampleRate / (double) fftSize;
        auto totalWindowSamples = juce::jlimit (1.0,
                                                (double) input.size(),
                                                cycles * sampleRate / juce::jmax (1.0, frequency));
        totalWindowSamples = juce::jmax (totalWindowSamples,
                                         juce::jmax ((double) minimumFdwWindowSamples,
                                                     sampleRate * minimumFdwWindowMs * 0.001));
        const auto halfWidth = juce::jmax (1, (int) std::round (totalWindowSamples * 0.5));
        juce::dsp::Complex<float> value { 0.0f, 0.0f };

        // The Hann window is exactly zero at/outside halfWidth. Preserve the
        // original accumulation order inside its support without scanning the
        // complete recording for every frequency bin.
        const int firstSample=std::max(0,centerSample-halfWidth+1);
        const int endSample=std::min((int)input.size(),centerSample+halfWidth);
        for (int sample = firstSample; sample < endSample; ++sample)
        {
            if ((sample & 255) == 0
                && shouldCancel && shouldCancel())
                return {};
            const auto distance = std::abs (sample - centerSample);
            float window = 0.0f;

            if (distance < halfWidth)
            {
                const auto normalised = (double) distance / (double) halfWidth;
                window = (float) (0.5 + 0.5 * std::cos (juce::MathConstants<double>::pi * normalised));
            }

            if (window == 0.0f)
                continue;

            const auto inputSample = input[(size_t) sample];

            if (! std::isfinite (inputSample))
                continue;

            const auto phase = -juce::MathConstants<double>::twoPi * (double) bin * (double) sample / (double) fftSize;
            value += juce::dsp::Complex<float> ((float) std::cos (phase), (float) std::sin (phase))
                   * (inputSample * window);
        }

        spectrum[(size_t) bin] = value;

        if (bin != 0 && bin != fftSize / 2)
            spectrum[(size_t) (fftSize - bin)] = std::conj (value);
    }

    if (shouldCancel && shouldCancel())
        return {};
    fft.perform (spectrum.data(), timeDomain.data(), true);
    if (shouldCancel && shouldCancel())
        return {};

    std::vector<float> output (input.size(), 0.0f);

    for (int index = 0; index < (int) input.size(); ++index)
    {
        if ((index & 255) == 0
            && shouldCancel && shouldCancel())
            return {};
        const auto sample = timeDomain[(size_t) index].real();
        output[(size_t) index] = std::isfinite (sample) ? sample : 0.0f;
    }

    if (computePeakAbs (output) <= 0.0f && computePeakAbs (input) > 0.0f)
        return input;

    return output;
}

std::vector<float> applyTimeWindowToImpulse (const std::vector<float>& input,
                                             double sampleRate,
                                             int centerSample,
                                             double windowMs)
{
    if (input.empty())
        return {};

    if (! std::isfinite (sampleRate) || sampleRate <= 0.0 || ! std::isfinite (windowMs) || windowMs <= 0.0)
        return input;

    if (! juce::isPositiveAndBelow (centerSample, (int) input.size()))
        centerSample = findPeakIndex (input);

    if (! juce::isPositiveAndBelow (centerSample, (int) input.size()))
        return input;

    const auto windowSamples = juce::jmax (1, (int) std::round (sampleRate * windowMs * 0.001));
    const auto prerollSamples = juce::jmin (juce::jmax (1, windowSamples / 4),
                                            (int) std::round (sampleRate * defaultTimeWindowPrerollMs * 0.001));
    const auto startSample = juce::jlimit (0, (int) input.size() - 1, centerSample - prerollSamples);
    const auto attenuationStart = juce::jlimit (startSample, (int) input.size() - 1, centerSample + windowSamples);
    const auto remainingTailSamples = juce::jmax (1, (int) input.size() - attenuationStart);

    std::vector<float> output (input.size(), 0.0f);
    for (int sample = 0; sample < (int) input.size(); ++sample)
    {
        const auto value = input[(size_t) sample];
        output[(size_t) sample] = std::isfinite (value) ? value : 0.0f;
    }

    // Preserve the pre-arrival and main peak region, then apply a gradual one-sided tail
    // attenuation instead of a hard rear gate. This keeps the time-window semantics while
    // avoiding the buzzy artefacts caused by abruptly truncating the late response.
    for (int sample = attenuationStart; sample < (int) input.size(); ++sample)
    {
        const auto normalised = juce::jlimit (0.0f,
                                              1.0f,
                                              (float) (sample - attenuationStart) / (float) juce::jmax (1, remainingTailSamples - 1));
        const auto window = 0.5f + 0.5f * std::cos (juce::MathConstants<float>::pi * normalised);
        output[(size_t) sample] *= window;
    }

    return output;
}

std::shared_ptr<BrirData> conditionMeasurementForDesign (const BrirData& measurement,
                                                                const BrirConditioningOptions& options,
                                                                juce::String sourceName)
{
    std::array<std::vector<float>, 4> channels;

    for (int channel = 0; channel < 4; ++channel)
        channels[(size_t) channel] = measurement.getChannel ((ResponseChannel) channel);

    if (options.usesFdw())
    {
        for (auto& channel : channels)
        {
            // Anchor design conditioning at the strongest arrival. The older onset
            // heuristic could move the FDW center differently per path and create a
            // narrow, phase-inconsistent design BRIR that inverts into audible chirps.
            const auto centerSample = findPeakIndex (channel);
            channel = applyFdwToImpulse (channel, measurement.getSampleRate(), centerSample, options.fdwCycles);
        }
    }
    else if (options.usesTimeWindow())
    {
        for (size_t index = 0; index < channels.size(); ++index)
        {
            auto& channel = channels[index];
            // Time-window conditioning is intentionally peak-anchored rather than
            // onset-anchored so the retained tail length stays tied to the main arrival.
            const auto centerSample = findPeakIndex (channel);
            channel = applyTimeWindowToImpulse (channel, measurement.getSampleRate(), centerSample, options.timeWindowMs);
        }
    }

    if (sourceName.isEmpty())
    {
        switch (options.mode)
        {
            case BrirConditioningMode::fdw:
                sourceName = "Design BRIR (FDW)";
                break;

            case BrirConditioningMode::timeWindow:
                sourceName = "Design BRIR (Time Window)";
                break;

            case BrirConditioningMode::original:
            default:
                sourceName = "Design BRIR";
                break;
        }
    }

    return BrirData::createFromChannels (std::move (sourceName), measurement.getSampleRate(), std::move (channels));
}
} // namespace xtc
