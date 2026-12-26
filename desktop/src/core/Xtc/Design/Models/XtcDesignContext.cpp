#include "XtcDesignContext.h"

#include "JuceIncludes.h"
#include "Spatialization/FftPlanCache.h"

#include <cmath>

namespace xtc::design
{
namespace
{
constexpr double referenceMeasurementPeakLinear = 0.5;

std::vector<std::complex<float>> fftRealSignal (const std::vector<float>& signal, const juce::dsp::FFT& fft, int fftSize)
{
    std::vector<std::complex<float>> timeDomain ((size_t) fftSize);
    std::vector<std::complex<float>> frequencyDomain ((size_t) fftSize);

    for (size_t index = 0; index < signal.size() && index < timeDomain.size(); ++index)
    {
        const auto sample = signal[index];
        timeDomain[index] = { std::isfinite (sample) ? sample : 0.0f, 0.0f };
    }

    fft.perform (timeDomain.data(), frequencyDomain.data(), false);
    return frequencyDomain;
}

int chooseContextFftSize (int measurementLength)
{
    auto fftSize = 1;

    while (fftSize < measurementLength)
        fftSize <<= 1;

    return juce::jmax (2, fftSize);
}

double computeMeasurementPeakAbs (const xtc::BrirData& brir)
{
    auto peak = 0.0;
    for (int channel = 0; channel < 4; ++channel)
    {
        const auto& samples = brir.getChannel ((xtc::ResponseChannel) channel);
        for (const auto sample : samples)
            if (std::isfinite (sample))
                peak = std::max (peak, std::abs ((double) sample));
    }

    return peak;
}

bool brirLooksUsableForDesign (const xtc::BrirData& brir)
{
    if (! std::isfinite (brir.getSampleRate()) || brir.getSampleRate() <= 0.0)
        return false;

    const auto sampleCount = brir.getNumSamples();
    if (sampleCount <= 0)
        return false;

    for (int channel = 0; channel < 4; ++channel)
        if ((int) brir.getChannel ((xtc::ResponseChannel) channel).size() != sampleCount)
            return false;

    return computeMeasurementPeakAbs (brir) > 1.0e-9;
}

xtc::ComplexMatrix2x2 interpolateTransferMatrix (const std::vector<xtc::ComplexMatrix2x2>& spectra,
                                                 double sampleRate,
                                                 int fftSize,
                                                 double frequencyHz)
{
    using Complex = xtc::ComplexMatrix2x2::Complex;

    if (spectra.empty() || ! std::isfinite (sampleRate) || sampleRate <= 0.0 || fftSize <= 0)
        return {};

    const auto nyquist = 0.5 * sampleRate;
    const auto clampedFrequency = juce::jlimit (0.0, nyquist, frequencyHz);
    const auto binPosition = (clampedFrequency * static_cast<double> (fftSize)) / sampleRate;
    const auto lowerBin = juce::jlimit (0, static_cast<int> (spectra.size()) - 1, (int) std::floor (binPosition));
    const auto upperBin = juce::jlimit (0, static_cast<int> (spectra.size()) - 1, lowerBin + 1);
    const auto t = juce::jlimit (0.0, 1.0, binPosition - static_cast<double> (lowerBin));

    const auto lerp = [t] (Complex a, Complex b)
    {
        return (a * (1.0 - t)) + (b * t);
    };

    const auto& lower = spectra[(size_t) lowerBin];
    const auto& upper = spectra[(size_t) upperBin];

    return {
        lerp (lower.m00, upper.m00),
        lerp (lower.m01, upper.m01),
        lerp (lower.m10, upper.m10),
        lerp (lower.m11, upper.m11)
    };
}

xtc::ComplexMatrix2x2 averageTransferMatrixBand (const std::vector<xtc::ComplexMatrix2x2>& spectra,
                                                 double sampleRate,
                                                 int fftSize,
                                                 double lowerFrequencyHz,
                                                 double upperFrequencyHz)
{
    if (spectra.empty() || ! std::isfinite (sampleRate) || sampleRate <= 0.0 || fftSize <= 0)
        return {};

    const auto nyquist = 0.5 * sampleRate;
    const auto clampedLower = juce::jlimit (0.0, nyquist, std::min (lowerFrequencyHz, upperFrequencyHz));
    const auto clampedUpper = juce::jlimit (0.0, nyquist, std::max (lowerFrequencyHz, upperFrequencyHz));
    if (clampedUpper <= clampedLower)
        return interpolateTransferMatrix (spectra, sampleRate, fftSize, clampedLower);

    const auto lowerBin = juce::jlimit (0, static_cast<int> (spectra.size()) - 1,
                                        (int) std::floor ((clampedLower * static_cast<double> (fftSize)) / sampleRate));
    const auto upperBin = juce::jlimit (lowerBin, static_cast<int> (spectra.size()) - 1,
                                        (int) std::ceil ((clampedUpper * static_cast<double> (fftSize)) / sampleRate));

    xtc::ComplexMatrix2x2 accumulated;
    auto sampleCount = 0.0;
    for (int bin = lowerBin; bin <= upperBin; ++bin)
    {
        accumulated.m00 += spectra[(size_t) bin].m00;
        accumulated.m01 += spectra[(size_t) bin].m01;
        accumulated.m10 += spectra[(size_t) bin].m10;
        accumulated.m11 += spectra[(size_t) bin].m11;
        sampleCount += 1.0;
    }

    if (sampleCount <= 0.0)
        return interpolateTransferMatrix (spectra, sampleRate, fftSize, 0.5 * (clampedLower + clampedUpper));

    return {
        accumulated.m00 / sampleCount,
        accumulated.m01 / sampleCount,
        accumulated.m10 / sampleCount,
        accumulated.m11 / sampleCount
    };
}
} // namespace

std::shared_ptr<XtcDesignContext> XtcDesignContext::createFromBrir (const xtc::BrirData& brir)
{
    if (! brirLooksUsableForDesign (brir))
        return nullptr;

    auto context = std::make_shared<XtcDesignContext>();
    context->sampleRate = brir.getSampleRate();
    context->fftSize = chooseContextFftSize (brir.getNumSamples());
    const auto measurementPeakAbs = computeMeasurementPeakAbs (brir);
    context->measurementNormalisationGain = measurementPeakAbs > 1.0e-9
        ? (referenceMeasurementPeakLinear / measurementPeakAbs)
        : 1.0;

    const xtc::spatial::FftPlanCache::Lease fftPlan ((int) std::log2 (context->fftSize));
    const auto& fft = fftPlan.fft();
    const auto llSpectrum = fftRealSignal (brir.getChannel (xtc::ResponseChannel::leftSpeakerToLeftEar), fft, context->fftSize);
    const auto lrSpectrum = fftRealSignal (brir.getChannel (xtc::ResponseChannel::leftSpeakerToRightEar), fft, context->fftSize);
    const auto rlSpectrum = fftRealSignal (brir.getChannel (xtc::ResponseChannel::rightSpeakerToLeftEar), fft, context->fftSize);
    const auto rrSpectrum = fftRealSignal (brir.getChannel (xtc::ResponseChannel::rightSpeakerToRightEar), fft, context->fftSize);

    context->spectra.resize ((size_t) (context->fftSize / 2 + 1));

    for (int bin = 0; bin <= context->fftSize / 2; ++bin)
    {
        context->spectra[(size_t) bin] = {
            (xtc::ComplexMatrix2x2::Complex) llSpectrum[(size_t) bin] * context->measurementNormalisationGain,
            (xtc::ComplexMatrix2x2::Complex) rlSpectrum[(size_t) bin] * context->measurementNormalisationGain,
            (xtc::ComplexMatrix2x2::Complex) lrSpectrum[(size_t) bin] * context->measurementNormalisationGain,
            (xtc::ComplexMatrix2x2::Complex) rrSpectrum[(size_t) bin] * context->measurementNormalisationGain
        };
    }

    return context;
}

double XtcDesignContext::getSampleRate() const noexcept
{
    return sampleRate;
}

int XtcDesignContext::getFftSize() const noexcept
{
    return fftSize;
}

double XtcDesignContext::getNyquistHz() const noexcept
{
    return sampleRate * 0.5;
}

double XtcDesignContext::getMeasurementNormalisationGain() const noexcept
{
    return measurementNormalisationGain;
}

xtc::ComplexMatrix2x2 XtcDesignContext::sampleTransferMatrix (double frequencyHz) const
{
    return interpolateTransferMatrix (spectra, sampleRate, fftSize, frequencyHz);
}

xtc::ComplexMatrix2x2 XtcDesignContext::sampleTransferMatrixBand (double lowerFrequencyHz,
                                                                  double upperFrequencyHz) const
{
    return averageTransferMatrixBand (spectra, sampleRate, fftSize, lowerFrequencyHz, upperFrequencyHz);
}

double XtcDesignContext::frequencyForBin (int bin) const noexcept
{
    if (fftSize <= 0 || ! std::isfinite (sampleRate) || sampleRate <= 0.0)
        return 0.0;

    return sampleRate * static_cast<double> (bin) / static_cast<double> (fftSize);
}
} // namespace xtc::design
