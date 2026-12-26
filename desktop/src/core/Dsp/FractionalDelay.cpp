#include "FractionalDelay.h"

#include "JuceIncludes.h"
#include "Spatialization/FftPlanCache.h"

#include <cmath>
#include <complex>

namespace xtc::dsp
{
namespace
{
int nextPowerOfTwo (int value)
{
    auto result = 1;
    while (result < value)
        result <<= 1;
    return result;
}

std::vector<std::complex<float>> fftRealSignal (const std::vector<float>& signal,
                                                const juce::dsp::FFT& fft,
                                                int fftSize,
                                                int offsetSamples)
{
    std::vector<std::complex<float>> timeDomain ((size_t) fftSize);
    std::vector<std::complex<float>> frequencyDomain ((size_t) fftSize);

    for (size_t index = 0; index < signal.size(); ++index)
    {
        const auto writeIndex = (int) index + offsetSamples;
        if (juce::isPositiveAndBelow (writeIndex, fftSize))
            timeDomain[(size_t) writeIndex] = { signal[index], 0.0f };
    }

    fft.perform (timeDomain.data(), frequencyDomain.data(), false);
    return frequencyDomain;
}
} // namespace

std::vector<float> applyFractionalDelaySamples (const std::vector<float>& signal, double delaySamples)
{
    if (signal.empty() || ! std::isfinite (delaySamples) || std::abs (delaySamples) < 1.0e-9)
        return signal;

    const auto guardSamples = juce::jmax (8, (int) std::ceil (std::abs (delaySamples)) + 8);
    const auto fftSize = nextPowerOfTwo ((int) signal.size() + guardSamples * 2);
    const xtc::spatial::FftPlanCache::Lease fftPlan ((int) std::log2 ((double) fftSize));
    const auto& fft = fftPlan.fft();

    auto spectrum = fftRealSignal (signal, fft, fftSize, guardSamples);
    for (int bin = 0; bin < fftSize; ++bin)
    {
        // Signed DFT-bin frequency preserves Hermitian symmetry for real HRIR/BRIR data.
        // Nyquist is its own conjugate pair, so keep it real-valued.
        if (bin == fftSize / 2)
        {
            spectrum[(size_t) bin] *= (float) std::cos (juce::MathConstants<double>::pi * delaySamples);
            continue;
        }

        const auto signedBin = bin < fftSize / 2 ? bin : bin - fftSize;
        const auto phase = -juce::MathConstants<double>::twoPi * (double) signedBin * delaySamples / (double) fftSize;
        spectrum[(size_t) bin] *= std::polar (1.0f, (float) phase);
    }

    std::vector<std::complex<float>> timeDomain ((size_t) fftSize);
    fft.perform (spectrum.data(), timeDomain.data(), true);

    std::vector<float> delayed ((size_t) signal.size(), 0.0f);
    for (size_t index = 0; index < delayed.size(); ++index)
        delayed[index] = timeDomain[(size_t) guardSamples + index].real();

    return delayed;
}

std::vector<float> applyFractionalDelaySeconds (const std::vector<float>& signal, double sampleRate, double delaySeconds)
{
    if (! std::isfinite (sampleRate)
        || sampleRate <= 0.0
        || ! std::isfinite (delaySeconds)
        || std::abs (delaySeconds) < 1.0e-12)
    {
        return signal;
    }

    return applyFractionalDelaySamples (signal, delaySeconds * sampleRate);
}
} // namespace xtc::dsp
