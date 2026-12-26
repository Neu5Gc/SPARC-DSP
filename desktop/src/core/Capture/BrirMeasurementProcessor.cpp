#include "BrirMeasurementProcessor.h"
#include "Brir/BrirConditioning.h"
#include "Measurements/MeasurementResultSet.h"
#include "Spatialization/FftPlanCache.h"

#include <cmath>
#include <limits>
#include <optional>

namespace xtc::BrirMeasurementProcessor
{
namespace
{
constexpr double epsilon = 1.0e-9;
constexpr double minimumExpectedDirectWindowRelativeDb = -40.0;
constexpr double earliestDirectCandidateRelativeDb = -30.0;
constexpr double suspiciousExpectedDirectWindowRelativeDb = -6.0;
constexpr double suspiciousDirectPeakOffsetSeconds = 0.025;
constexpr int maximumAdaptivePeakGroupingFftSize = 1 << 18;

struct PeakInfo
{
    int sample = 0;
    float absValue = 0.0f;
    bool valid = false;
};

struct DirectPeakSelection
{
    int selectedSample = 0;
    int expectedSample = 0;
    PeakInfo globalPeak;
    PeakInfo expectedWindowPeak;
    double expectedWindowRelativeDb = -180.0;
    bool usedExpectedWindow = false;
};

int nextPowerOfTwo (int value)
{
    if (value <= 1)
        return 1;
    if (value > (1 << 30))
        return 0;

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

PeakInfo findPeakInfoInRange (const std::vector<float>& samples, int startSample, int endSample)
{
    PeakInfo result;
    if (samples.empty())
        return result;

    const auto start = juce::jlimit (0, (int) samples.size() - 1, startSample);
    const auto end = juce::jlimit (0, (int) samples.size() - 1, endSample);
    if (end < start)
        return result;

    for (int index = start; index <= end; ++index)
    {
        const auto sample = samples[(size_t) index];
        if (! std::isfinite (sample))
            continue;

        const auto magnitude = std::abs (sample);
        if (magnitude > result.absValue)
        {
            result.absValue = magnitude;
            result.sample = index;
            result.valid = true;
        }
    }

    return result;
}

PeakInfo findPeakInfo (const std::vector<float>& samples)
{
    return findPeakInfoInRange (samples, 0, (int) samples.size() - 1);
}

PeakInfo findEarliestLocalPeakInRangeAbove (const std::vector<float>& samples,
                                            int startSample,
                                            int endSample,
                                            float minimumAbs)
{
    PeakInfo result;
    if (samples.empty() || minimumAbs <= 0.0f)
        return result;

    const auto start = juce::jlimit (0, (int) samples.size() - 1, startSample);
    const auto end = juce::jlimit (0, (int) samples.size() - 1, endSample);
    if (end < start)
        return result;

    for (int index = start; index <= end; ++index)
    {
        const auto sample = samples[(size_t) index];
        if (! std::isfinite (sample))
            continue;

        const auto magnitude = std::abs (sample);
        if (magnitude < minimumAbs)
            continue;

        const auto previousMagnitude = index > 0 && std::isfinite (samples[(size_t) (index - 1)])
            ? std::abs (samples[(size_t) (index - 1)])
            : 0.0f;
        const auto nextMagnitude = index + 1 < (int) samples.size() && std::isfinite (samples[(size_t) (index + 1)])
            ? std::abs (samples[(size_t) (index + 1)])
            : 0.0f;

        if (magnitude >= previousMagnitude && magnitude >= nextMagnitude)
        {
            result.sample = index;
            result.absValue = magnitude;
            result.valid = true;
            return result;
        }
    }

    return result;
}

double magnitudeRatioToDb (float numerator, float denominator) noexcept
{
    if (! std::isfinite (numerator) || ! std::isfinite (denominator) || numerator <= 0.0f || denominator <= 0.0f)
        return -180.0;

    return juce::jlimit (-180.0, 180.0, 20.0 * std::log10 ((double) numerator / (double) denominator));
}

double computeRmsLinear (const std::vector<float>& samples)
{
    if (samples.empty())
        return 0.0;

    auto sumSquares = 0.0;
    auto count = 0;

    for (const auto sample : samples)
    {
        if (! std::isfinite (sample))
            continue;

        sumSquares += (double) sample * (double) sample;
        ++count;
    }

    return count > 0 ? std::sqrt (sumSquares / (double) count) : 0.0;
}

StageDiagnostics makeDiagnostics (const std::vector<float>& samples)
{
    return { computePeakAbs (samples), computeRmsLinear (samples) };
}

bool processingOptionsLookUsable (const ProcessingOptions& options) noexcept
{
    return std::isfinite(options.excitationGainLinear)&&options.excitationGainLinear>=1.e-6&&options.excitationGainLinear<=1.0
        && options.outputLength > 0
        && options.preRollSamples >= 0
        && options.directPeakHintSample >= -1
        && options.cropStartHintSample >= -1
        && (! options.fdwEnabled || (std::isfinite (options.fdwCycles) && options.fdwCycles > 0.0));
}

bool finalResponsesLookStructurallyValid (const std::array<std::vector<float>, 2>& responses)
{
    const auto expectedSize = responses[0].size();
    return expectedSize > 0 && responses[1].size() == expectedSize;
}

bool recordedInputsContainOnlyFiniteSamples (const std::array<std::vector<float>, 2>& recordedInputs)
{
    for (const auto& channel : recordedInputs)
        for (const auto sample : channel)
            if (! std::isfinite (sample))
                return false;

    return true;
}

int estimateExpectedDeconvolvedDirectPeakSample (const PreparedSweep& preparedSweep) noexcept
{
    const auto inverseLatency = ((int) preparedSweep.inverseFilter.size() - 1) / 2;
    return juce::jmax (0, preparedSweep.definition.preRollSamples + inverseLatency);
}

double computeRmsInRange (const std::vector<float>& samples, int startSample, int endSample) noexcept
{
    if (samples.empty())
        return 0.0;

    const auto start = juce::jlimit (0, (int) samples.size(), startSample);
    const auto end = juce::jlimit (start, (int) samples.size(), endSample);
    auto sumSquares = 0.0;
    auto count = 0;
    for (auto index = start; index < end; ++index)
    {
        const auto sample = samples[(size_t) index];
        if (! std::isfinite (sample))
            continue;

        sumSquares += (double) sample * (double) sample;
        ++count;
    }

    return count > 0 ? std::sqrt (sumSquares / (double) count) : 0.0;
}

PeakInfo findStrongestCompetingPeak (const std::vector<float>& samples,
                                     int startSample,
                                     int endSample,
                                     int selectedSample,
                                     int exclusionRadius) noexcept
{
    PeakInfo result;
    const auto start = juce::jlimit (0, (int) samples.size(), startSample);
    const auto end = juce::jlimit (start, (int) samples.size(), endSample);
    for (auto index = start; index < end; ++index)
    {
        if (std::abs (index - selectedSample) <= exclusionRadius)
            continue;

        const auto sample = samples[(size_t) index];
        if (! std::isfinite (sample))
            continue;

        const auto magnitude = std::abs (sample);
        const auto previous = index > start && std::isfinite (samples[(size_t) (index - 1)])
            ? std::abs (samples[(size_t) (index - 1)])
            : 0.0f;
        const auto next = index + 1 < end && std::isfinite (samples[(size_t) (index + 1)])
            ? std::abs (samples[(size_t) (index + 1)])
            : 0.0f;
        if (magnitude >= previous && magnitude >= next && magnitude > result.absValue)
            result = { index, magnitude, true };
    }

    return result;
}

struct CompetingPeakExclusion
{
    int radiusSamples = 0;
    double effectiveUpperFrequencyHz = 0.0;
};

int secondsToBoundedSamples (double seconds, double sampleRate, int upperBound) noexcept
{
    const auto exact = seconds * sampleRate;
    if (! std::isfinite (exact) || exact <= 0.0 || upperBound <= 0)
        return 0;
    return (int) std::round (juce::jmin (exact, (double) upperBound));
}

// A band-limited arrival is a multi-lobed wavelet, not a set of independent
// paths. Estimate its time resolution from the local response bandwidth so the
// unchanged competing-peak threshold is applied only outside that wavelet.
CompetingPeakExclusion estimateCompetingPeakExclusion (
    const std::vector<float>& response,
    int searchStart,
    int searchEnd,
    int selectedSample,
    double sampleRate,
    const SweepArrivalSearchSettings& settings)
{
    const auto availableSpan = juce::jmax (2, searchEnd - searchStart);
    const auto minimumRadius = juce::jmax (
        2,
        secondsToBoundedSamples (settings.minimumCompetingPeakExclusionSeconds,
                                 sampleRate,
                                 availableSpan));
    CompetingPeakExclusion result { minimumRadius, 0.0 };
    if (! settings.adaptCompetingPeakExclusionToResponse)
        return result;

    const auto maximumRadius = juce::jmax (
        minimumRadius,
        secondsToBoundedSamples (settings.maximumCompetingPeakExclusionSeconds,
                                 sampleRate,
                                 availableSpan));
    const auto windowStart = juce::jmax (searchStart, selectedSample - maximumRadius);
    const auto windowEnd = juce::jmin (searchEnd, selectedSample + maximumRadius);
    const auto windowLength = windowEnd - windowStart + 1;
    if (windowLength < 8)
        return result;

    const auto fftSize = nextPowerOfTwo (windowLength);
    const auto fftOrder = (int) std::log2 ((double) fftSize);
    const xtc::spatial::FftPlanCache::Lease fftPlan (fftOrder);
    const auto& fft = fftPlan.fft();
    std::vector<juce::dsp::Complex<float>> input ((size_t) fftSize);
    std::vector<juce::dsp::Complex<float>> spectrum ((size_t) fftSize);

    for (auto sample = windowStart; sample <= windowEnd; ++sample)
    {
        const auto distance = std::abs (sample - selectedSample);
        const auto window = maximumRadius > 0
            ? 0.5 + 0.5 * std::cos (juce::MathConstants<double>::pi
                                    * (double) distance / (double) maximumRadius)
            : 1.0;
        input[(size_t) (sample - windowStart)] = {
            (float) ((double) response[(size_t) sample] * juce::jlimit (0.0, 1.0, window)),
            0.0f
        };
    }
    fft.perform (input.data(), spectrum.data(), false);

    auto totalPower = 0.0;
    for (auto bin = 1; bin <= fftSize / 2; ++bin)
        totalPower += (double) std::norm (spectrum[(size_t) bin]);
    if (! std::isfinite (totalPower) || totalPower <= epsilon)
        return result;

    const auto targetPower = totalPower * settings.responseBandwidthEnergyQuantile;
    auto cumulativePower = 0.0;
    auto effectiveUpperBin = fftSize / 2;
    for (auto bin = 1; bin <= fftSize / 2; ++bin)
    {
        cumulativePower += (double) std::norm (spectrum[(size_t) bin]);
        if (cumulativePower >= targetPower)
        {
            effectiveUpperBin = bin;
            break;
        }
    }

    result.effectiveUpperFrequencyHz = (double) effectiveUpperBin * sampleRate / (double) fftSize;
    if (! std::isfinite (result.effectiveUpperFrequencyHz) || result.effectiveUpperFrequencyHz <= 0.0)
    {
        result.effectiveUpperFrequencyHz = 0.0;
        return result;
    }

    const auto responseResolution = (int) std::ceil (
        settings.responseBandwidthCycles * sampleRate / result.effectiveUpperFrequencyHz);
    result.radiusSamples = juce::jlimit (minimumRadius, maximumRadius, responseResolution);
    return result;
}

double arrivalThreshold (const std::vector<float>& response, double sampleRate, int expectedSample) noexcept
{
    const auto end = juce::jmax (0, expectedSample - (int) std::round (0.005 * sampleRate));
    const auto start = juce::jmax (0, end - (int) std::round (0.050 * sampleRate));
    // Compare peak and noise in the same deconvolved units, independently for each ear.
    return 10.0 * computeRmsInRange (response, start, end);
}

DirectPeakSelection selectMeasurementDirectPeak (const std::vector<float>& deconvolvedResponse,
                                                 const PreparedSweep& preparedSweep,
                                                 bool binaural = false)
{
    DirectPeakSelection selection;
    const auto globalPeak = findPeakInfo (deconvolvedResponse);
    selection.globalPeak = globalPeak;

    if (! globalPeak.valid)
        return selection;

    if (! std::isfinite (preparedSweep.definition.sampleRate)
        || preparedSweep.definition.sampleRate <= 0.0
        || preparedSweep.inverseFilter.empty())
    {
        selection.selectedSample = globalPeak.sample;
        return selection;
    }

    const auto expectedPeak = estimateExpectedDeconvolvedDirectPeakSample (preparedSweep);
    selection.expectedSample = expectedPeak;
    if (! juce::isPositiveAndBelow (expectedPeak, (int) deconvolvedResponse.size()))
    {
        selection.selectedSample = globalPeak.sample;
        return selection;
    }

    const auto radiusSamples = juce::jmax (256, (int) std::round (preparedSweep.definition.sampleRate * 0.050));
    const auto searchStart = expectedPeak - juce::jmin (32, radiusSamples / 8);
    const auto span = binaural ? juce::jmax (radiusSamples, preparedSweep.definition.tailSamples) : radiusSamples;
    const auto searchEnd = expectedPeak + juce::jmin (span, (int) deconvolvedResponse.size() - 1 - expectedPeak);
    const auto windowPeak = findPeakInfoInRange (deconvolvedResponse, searchStart, searchEnd);
    const auto minimumUsablePeak = globalPeak.absValue * (float) std::pow (10.0, minimumExpectedDirectWindowRelativeDb / 20.0);
    // Measurement capture searches a broad latency window, so prefer the first
    // plausible direct arrival over a stronger stale/late sweep copy.
    auto earliestCandidateThreshold = juce::jmax (minimumUsablePeak,
        windowPeak.absValue * (float) std::pow (10.0, earliestDirectCandidateRelativeDb / 20.0));
    if (binaural)
        earliestCandidateThreshold = juce::jmax (earliestCandidateThreshold,
            (float) arrivalThreshold (deconvolvedResponse, preparedSweep.definition.sampleRate, expectedPeak));
    const auto earliestPeak = findEarliestLocalPeakInRangeAbove (deconvolvedResponse,
                                                                 searchStart,
                                                                 searchEnd,
                                                                 earliestCandidateThreshold);

    if (earliestPeak.valid)
    {
        // Keep a distinct early arrival, but anchor its main lobe rather than pre-ringing.
        const auto direct = binaural
            ? findPeakInfoInRange (deconvolvedResponse, earliestPeak.sample,
                                   earliestPeak.sample + (int) std::ceil (0.002 * preparedSweep.definition.sampleRate))
            : earliestPeak;
        selection.expectedWindowPeak = direct;
        selection.expectedWindowRelativeDb = magnitudeRatioToDb (direct.absValue, globalPeak.absValue);
        selection.selectedSample = direct.sample;
        selection.usedExpectedWindow = true;
        return selection;
    }

    selection.expectedWindowPeak = windowPeak;
    selection.expectedWindowRelativeDb = magnitudeRatioToDb (windowPeak.absValue, globalPeak.absValue);
    selection.selectedSample = globalPeak.sample;
    return selection;
}

std::vector<float> createLogSweepCore (const SweepDefinition& definition)
{
    if (! std::isfinite (definition.sampleRate)
        || ! std::isfinite (definition.durationSeconds)
        || ! std::isfinite (definition.startHz)
        || ! std::isfinite (definition.endHz)
        || ! std::isfinite (definition.fadeSeconds)
        || definition.sampleRate <= 0.0
        || definition.durationSeconds <= 0.0
        || definition.startHz <= 0.0
        || definition.endHz <= definition.startHz
        || definition.fadeSeconds < 0.0)
    {
        return {};
    }

    const auto exactSampleCount = definition.durationSeconds * definition.sampleRate;
    if (! std::isfinite (exactSampleCount)
        || exactSampleCount <= 0.0
        || exactSampleCount > (double) std::numeric_limits<int>::max())
    {
        return {};
    }

    const auto sampleCount = juce::jmax (1, (int) std::round (definition.durationSeconds * definition.sampleRate));
    std::vector<float> sweep ((size_t) sampleCount, 0.0f);

    const auto timeConstant = definition.durationSeconds / std::log (definition.endHz / definition.startHz);
    const auto phaseScale = juce::MathConstants<double>::twoPi * definition.startHz * timeConstant;
    const auto fadeSamples = juce::jlimit (16,
                                           sampleCount / 6,
                                           (int) std::round (definition.sampleRate * definition.fadeSeconds));

    for (int sample = 0; sample < sampleCount; ++sample)
    {
        const auto time = (double) sample / definition.sampleRate;
        const auto phase = phaseScale * (std::exp (time / timeConstant) - 1.0);
        auto value = (float) std::sin (phase);

        if (sample < fadeSamples)
            value *= (float) (0.5 - 0.5 * std::cos (juce::MathConstants<double>::pi * sample / juce::jmax (1, fadeSamples)));

        const auto tailIndex = sampleCount - 1 - sample;

        if (tailIndex < fadeSamples)
            value *= (float) (0.5 - 0.5 * std::cos (juce::MathConstants<double>::pi * tailIndex / juce::jmax (1, fadeSamples)));

        sweep[(size_t) sample] = value;
    }

    return sweep;
}

// Plans of long captures are too large for FftPlanCache to retain. The caller
// owns this one, so consecutive transforms of the same size can share it. It
// belongs to the calling thread, like every Lease.
using ConvolutionPlan = std::optional<xtc::spatial::FftPlanCache::Lease>;

std::vector<float> fftConvolve (const std::vector<float>& left, const std::vector<float>& right,
                                ConvolutionPlan& plan)
{
    if (left.empty() || right.empty())
        return {};

    const auto outputSize64 = (juce::int64) left.size() + (juce::int64) right.size() - 1;
    if (outputSize64 <= 0 || outputSize64 > (1 << 30))
        return {};
    const auto outputSize = (int) outputSize64;
    const auto fftSize = nextPowerOfTwo (outputSize);
    if (fftSize <= 0)
        return {};
    if (! plan || plan->fft().getSize() != fftSize)
        plan.emplace ((int) std::log2 ((double) fftSize));
    const auto& fft = plan->fft();

    std::vector<juce::dsp::Complex<float>> leftInput ((size_t) fftSize);
    std::vector<juce::dsp::Complex<float>> rightInput ((size_t) fftSize);
    std::vector<juce::dsp::Complex<float>> leftSpectrum ((size_t) fftSize);
    std::vector<juce::dsp::Complex<float>> rightSpectrum ((size_t) fftSize);
    std::vector<juce::dsp::Complex<float>> resultSpectrum ((size_t) fftSize);
    std::vector<juce::dsp::Complex<float>> timeDomain ((size_t) fftSize);

    for (size_t index = 0; index < left.size(); ++index)
        leftInput[index] = { left[index], 0.0f };

    for (size_t index = 0; index < right.size(); ++index)
        rightInput[index] = { right[index], 0.0f };

    fft.perform (leftInput.data(), leftSpectrum.data(), false);
    fft.perform (rightInput.data(), rightSpectrum.data(), false);

    for (int bin = 0; bin < fftSize; ++bin)
        resultSpectrum[(size_t) bin] = leftSpectrum[(size_t) bin] * rightSpectrum[(size_t) bin];

    fft.perform (resultSpectrum.data(), timeDomain.data(), true);

    std::vector<float> output ((size_t) outputSize, 0.0f);

    for (int index = 0; index < outputSize; ++index)
    {
        const auto sample = timeDomain[(size_t) index].real();
        output[(size_t) index] = std::isfinite (sample) ? sample : 0.0f;
    }

    return output;
}

std::vector<float> createInverseSweepFilter (const SweepDefinition& definition, const std::vector<float>& sweepCore)
{
    if (sweepCore.empty() || definition.startHz <= 0.0 || definition.endHz <= definition.startHz)
        return {};

    const auto sampleCount = (int) sweepCore.size();
    // For a log sweep with rate k per sample, |X(f)|^2 is approximately
    // fs / (4*k*f). Weighting the reversed sweep by f/endHz cancels that slope.
    const auto decayRate = std::log (definition.endHz / definition.startHz) / (double) sampleCount;
    const auto gainFactor = 4.0 * decayRate * definition.endHz / definition.sampleRate;
    std::vector<float> inverseFilter ((size_t) sampleCount, 0.0f);

    for (int index = 0; index < sampleCount; ++index)
    {
        const auto reversedSample = sweepCore[(size_t) (sampleCount - 1 - index)];
        const auto envelope = std::exp (-decayRate * (double) (index + 1));
        inverseFilter[(size_t) index] = (float) (reversedSample * envelope * gainFactor);
    }

    return inverseFilter;
}

std::vector<float> deconvolveRecording (const std::vector<float>& recording, const PreparedSweep& preparedSweep,
                                        ConvolutionPlan& plan)
{
    if (recording.empty() || preparedSweep.inverseFilter.empty())
        return {};

    const auto fullConvolution = fftConvolve (recording, preparedSweep.inverseFilter, plan);
    const auto startIndex = juce::jmax (0, ((int) preparedSweep.inverseFilter.size() - 1) / 2);
    std::vector<float> output (recording.size(), 0.0f);

    for (int index = 0; index < (int) output.size(); ++index)
    {
        const auto sourceIndex = startIndex + index;

        if (juce::isPositiveAndBelow (sourceIndex, (int) fullConvolution.size()))
        {
            const auto sample = fullConvolution[(size_t) sourceIndex];
            output[(size_t) index] = std::isfinite (sample) ? sample : 0.0f;
        }
    }

    return output;
}

std::vector<float> deconvolveRecording (const std::vector<float>& recording, const PreparedSweep& preparedSweep)
{
    ConvolutionPlan plan;
    return deconvolveRecording (recording, preparedSweep, plan);
}

std::vector<float> copyWindowedIr (const std::vector<float>& input, int startSample, int outputLength)
{
    std::vector<float> output ((size_t) outputLength, 0.0f);

    for (int sample = 0; sample < outputLength; ++sample)
    {
        const auto sourceIndex = startSample + sample;

        if (juce::isPositiveAndBelow (sourceIndex, (int) input.size()))
            output[(size_t) sample] = input[(size_t) sourceIndex];
    }

    return output;
}

std::array<std::vector<float>, 2> finalisePassResponses (const std::array<std::vector<float>, 2>& deconvolvedResponses,
                                                         double sampleRate,
                                                         int directPeakSample,
                                                         int speakerDelaySamples,
                                                         const ProcessingOptions& options,
                                                         int& cropStartSample,
                                                         std::array<int, 2>& finalWindowCenterSamples)
{
    if (! std::isfinite (sampleRate) || sampleRate <= 0.0 || ! processingOptionsLookUsable (options))
    {
        cropStartSample = 0;
        finalWindowCenterSamples = { 0, 0 };
        return {};
    }

    cropStartSample = juce::jmax (0, directPeakSample - speakerDelaySamples - options.preRollSamples);
    std::array<std::vector<float>, 2> finalResponses
    {
        copyWindowedIr (deconvolvedResponses[0], cropStartSample, options.outputLength),
        copyWindowedIr (deconvolvedResponses[1], cropStartSample, options.outputLength)
    };

    const auto anchor = directPeakSample - cropStartSample;
    const auto radius = (int) std::ceil (0.002 * sampleRate);
    for (size_t ear = 0; ear < finalResponses.size(); ++ear)
    {
        const auto peak = findPeakInfoInRange (finalResponses[ear], anchor - radius, anchor + radius);
        finalWindowCenterSamples[ear] = peak.valid ? peak.sample : findPeakIndex (finalResponses[ear]);
    }

    if (options.fdwEnabled)
    {
        for (int channel = 0; channel < 2; ++channel)
        {
            const auto channelCenter = juce::jlimit (0,
                                                     juce::jmax (0, options.outputLength - 1),
                                                     finalWindowCenterSamples[(size_t) channel]);
            finalResponses[(size_t) channel] = applyFdwToImpulse (finalResponses[(size_t) channel],
                                                                  sampleRate,
                                                                  channelCenter,
                                                                  options.fdwCycles);
        }
    }

    return finalResponses;
}
} // namespace

bool haveComparableSweepLevels (const measurements::MeasurementPath& a, const measurements::MeasurementPath& b,
                                std::optional<double> frequencyHz) noexcept
{
    if (a.sampleRate != b.sampleRate || ! std::isfinite (a.sampleRate))
        return false;
    for (const auto* path : { &a, &b })
    {
        if (! path->sweepRangeHz)
            return false;
        const auto [low, high] = *path->sweepRangeHz;
        if (! (0.0 < low && low < high && high <= 0.5 * path->sampleRate)
            || (frequencyHz && ! (low < *frequencyHz && *frequencyHz < high)))
            return false;
    }
    return frequencyHz.has_value() || a.sweepRangeHz == b.sweepRangeHz;
}

PreparedSweep prepareSweep (const SweepDefinition& definition)
{
    PreparedSweep preparedSweep;
    preparedSweep.definition = definition;
    preparedSweep.sweepCore = createLogSweepCore (definition);
    preparedSweep.inverseFilter = createInverseSweepFilter (definition, preparedSweep.sweepCore);

    if (preparedSweep.sweepCore.empty() || preparedSweep.inverseFilter.empty())
        return preparedSweep;

    preparedSweep.playbackSignal.assign ((size_t) juce::jmax (0, definition.preRollSamples), 0.0f);
    preparedSweep.playbackSignal.insert (preparedSweep.playbackSignal.end(),
                                         preparedSweep.sweepCore.begin(),
                                         preparedSweep.sweepCore.end());
    preparedSweep.playbackSignal.insert (preparedSweep.playbackSignal.end(),
                                         (size_t) juce::jmax (0, definition.tailSamples),
                                         0.0f);
    return preparedSweep;
}

int expectedDeconvolvedPeakOffset (const PreparedSweep& preparedSweep) noexcept
{
    return estimateExpectedDeconvolvedDirectPeakSample (preparedSweep);
}

SweepArrivalDetection analyseDeconvolvedSweepArrival (
    const std::vector<float>& response,
    double sampleRate,
    int expectedEventSample,
    const SweepArrivalSearchSettings& settings)
{
    SweepArrivalDetection result;
    if (response.empty() || response.size() > (size_t) std::numeric_limits<int>::max()
        || ! std::isfinite (sampleRate) || sampleRate <= 0.0
        || ! std::all_of (response.begin(), response.end(), [] (float sample) { return std::isfinite (sample); }))
    {
        result.rejectionReason = "The impulse response or sample rate is invalid.";
        return result;
    }
    if (settings.maximumRouteDelaySamples < settings.minimumRouteDelaySamples
        || ! std::isfinite (settings.minimumSnrDb)
        || ! std::isfinite (settings.minimumCompetingPeakSeparationDb)
        || ! std::isfinite (settings.minimumCompetingPeakExclusionSeconds)
        || settings.minimumCompetingPeakExclusionSeconds <= 0.0
        || ! std::isfinite (settings.earliestPlausiblePeakRelativeDb)
        || settings.earliestPlausiblePeakRelativeDb > 0.0
        || ! std::isfinite (settings.responseBandwidthEnergyQuantile)
        || settings.responseBandwidthEnergyQuantile <= 0.0
        || settings.responseBandwidthEnergyQuantile > 1.0
        || ! std::isfinite (settings.responseBandwidthCycles)
        || settings.responseBandwidthCycles <= 0.0
        || ! std::isfinite (settings.maximumCompetingPeakExclusionSeconds)
        || settings.maximumCompetingPeakExclusionSeconds
               < settings.minimumCompetingPeakExclusionSeconds)
    {
        result.rejectionReason = "The arrival-search settings are invalid.";
        return result;
    }

    const auto adaptiveWindowSamples = 2.0
        * settings.maximumCompetingPeakExclusionSeconds * sampleRate + 1.0;
    if (settings.adaptCompetingPeakExclusionToResponse
        && (! std::isfinite (adaptiveWindowSamples)
            || adaptiveWindowSamples > maximumAdaptivePeakGroupingFftSize))
    {
        result.rejectionReason = "The adaptive arrival-grouping window is too large.";
        return result;
    }

    const auto noiseWindowSamples = juce::jmax (64, secondsToBoundedSamples (0.050, sampleRate, (int) response.size()));
    const auto noiseGuardSamples = juce::jmax (16, secondsToBoundedSamples (0.005, sampleRate, (int) response.size()));
    const auto expectedEvent64 = (juce::int64) expectedEventSample;
    const auto searchStart64 = expectedEvent64 + settings.minimumRouteDelaySamples;
    const auto searchEnd64 = expectedEvent64 + settings.maximumRouteDelaySamples;
    result.expectedEventSample = (double) expectedEvent64;
    if (expectedEvent64 < 0
        || searchStart64 < 0
        || searchEnd64 >= (juce::int64) response.size())
    {
        result.rejectionReason = "The route-latency search range exceeds the continuous capture.";
        return result;
    }

    const auto searchStart = (int) searchStart64;
    const auto searchEnd = (int) searchEnd64;
    const auto strongest = findPeakInfoInRange (response, searchStart, searchEnd);
    if (! strongest.valid || strongest.absValue <= 0.0f)
    {
        result.rejectionReason = "No sweep-correlation peak was detected in the route-latency range.";
        return result;
    }

    auto selected = strongest;
    auto peakExclusion = estimateCompetingPeakExclusion (response,
                                                          searchStart,
                                                          searchEnd,
                                                          strongest.sample,
                                                          sampleRate,
                                                          settings);
    if (settings.preferEarliestPlausiblePeak)
    {
        const auto minimumCandidate = strongest.absValue
            * juce::Decibels::decibelsToGain ((float) settings.earliestPlausiblePeakRelativeDb);
        const auto earliest = findEarliestLocalPeakInRangeAbove (response,
                                                                 searchStart,
                                                                 searchEnd,
                                                                 minimumCandidate);
        // Do not replace the strongest point with an earlier lobe from the
        // same band-limited arrival. Only an earlier, separate arrival
        // cluster is a plausible direct path ahead of a dominant reflection.
        if (earliest.valid
            && std::abs (earliest.sample - strongest.sample) > peakExclusion.radiusSamples)
        {
            selected = earliest;
            peakExclusion = estimateCompetingPeakExclusion (response,
                                                             searchStart,
                                                             searchEnd,
                                                             selected.sample,
                                                             sampleRate,
                                                             settings);
        }
    }

    const auto noiseEnd = juce::jmax (0, (int) expectedEvent64 - noiseGuardSamples);
    const auto noiseStart = juce::jmax (0, noiseEnd - noiseWindowSamples);
    const auto noiseRms = computeRmsInRange (response, noiseStart, noiseEnd);
    result.snrDb = magnitudeRatioToDb (selected.absValue,
                                       (float) juce::jmax (epsilon, noiseRms));

    result.responseClusterSnrDb = magnitudeRatioToDb (
        (float) computeRmsInRange (response,
            std::max (searchStart, selected.sample - peakExclusion.radiusSamples),
            std::min (searchEnd + 1, selected.sample + peakExclusion.radiusSamples + 1)),
        (float) juce::jmax (epsilon, noiseRms));
    result.competingPeakExclusionSamples = peakExclusion.radiusSamples;
    result.effectiveUpperFrequencyHz = peakExclusion.effectiveUpperFrequencyHz;
    const auto competingPeak = findStrongestCompetingPeak (response,
                                                           searchStart,
                                                           searchEnd + 1,
                                                           selected.sample,
                                                           peakExclusion.radiusSamples);
    result.competingPeakSample = competingPeak.valid ? competingPeak.sample : -1;
    result.competingPeakSeparationDb = competingPeak.valid
        ? magnitudeRatioToDb (selected.absValue, competingPeak.absValue)
        : 180.0;

    if (result.snrDb < settings.minimumSnrDb)
    {
        result.rejectionReason = "The sweep-correlation peak is below the minimum local SNR.";
        return result;
    }

    if (settings.requireResponseClusterSnr && result.responseClusterSnrDb < settings.minimumSnrDb)
    {
        result.rejectionReason = "The response around the peak is below the minimum local SNR.";
        return result;
    }
    result.ambiguousPeak = result.competingPeakSeparationDb < settings.minimumCompetingPeakSeparationDb;
    if (settings.requireCompetingPeakSeparation && result.ambiguousPeak)
    {
        result.rejectionReason = "The sweep-correlation peak is ambiguous because a competing peak is too strong.";
        return result;
    }

    result.detectedSample = (double) selected.sample;
    result.routeLatencySamples = result.detectedSample - result.expectedEventSample;
    const auto snrConfidence = juce::jlimit (0.0, 1.0, result.snrDb / 24.0);
    const auto separationConfidence = juce::jlimit (0.0,
                                                    1.0,
                                                    result.competingPeakSeparationDb / 12.0);
    const auto clusterConfidence = juce::jlimit (0.0, 1.0, result.responseClusterSnrDb / 24.0);
    result.confidence = settings.requireCompetingPeakSeparation
        ? juce::jmin (snrConfidence, separationConfidence)
        : (settings.requireResponseClusterSnr ? juce::jmin (snrConfidence, clusterConfidence) : snrConfidence);
    result.valid = true;
    return result;
}

std::vector<SweepArrivalDetection> detectSweepArrivals (
    const std::vector<float>& recording,
    const PreparedSweep& preparedSweep,
    const std::vector<int>& scheduledSweepStartSamples,
    const SweepArrivalSearchSettings& settings,
    std::vector<float>* deconvolvedResponse)
{
    if (deconvolvedResponse != nullptr) deconvolvedResponse->clear();
    std::vector<SweepArrivalDetection> results (scheduledSweepStartSamples.size());
    if (recording.empty()
        || ! std::all_of (recording.begin(), recording.end(), [] (float sample) { return std::isfinite (sample); }))
    {
        for (auto& result : results)
            result.rejectionReason = "The continuous capture is empty or contains non-finite samples.";
        return results;
    }
    if (preparedSweep.inverseFilter.empty()
        || ! std::isfinite (preparedSweep.definition.sampleRate)
        || preparedSweep.definition.sampleRate <= 0.0)
    {
        for (auto& result : results)
            result.rejectionReason = "The sweep inverse or sample rate is invalid.";
        return results;
    }
    auto response = deconvolveRecording (recording, preparedSweep);
    const auto expectedOffset = expectedDeconvolvedPeakOffset (preparedSweep);
    for (size_t index = 0; index < scheduledSweepStartSamples.size(); ++index)
    {
        const auto scheduledStart = scheduledSweepStartSamples[index];
        const auto expectedEvent = (juce::int64) scheduledStart + expectedOffset;
        if (scheduledStart < 0 || expectedEvent < 0 || expectedEvent > std::numeric_limits<int>::max())
        {
            results[index].rejectionReason = "The scheduled sweep start is invalid.";
            continue;
        }
        results[index] = analyseDeconvolvedSweepArrival (response, preparedSweep.definition.sampleRate,
                                                        (int) expectedEvent, settings);
    }
    if (deconvolvedResponse != nullptr) *deconvolvedResponse = std::move (response);
    return results;
}

std::vector<float> createBandPassedPinkNoise (double sampleRate, double durationSeconds)
{
    return createBandPassedPinkNoise (sampleRate, durationSeconds, juce::Random::getSystemRandom().nextInt());
}

std::vector<float> createBandPassedPinkNoise (double sampleRate, double durationSeconds, int randomSeed)
{
    return createBandPassedPinkNoise (sampleRate, durationSeconds, 500.0, 8000.0, randomSeed);
}

std::array<double, 2> levelCheckBandLimitsHz (LevelCheckBand band) noexcept
{
    switch (band)
    {
        case LevelCheckBand::lowFrequency: return { 20.0, 200.0 };
        case LevelCheckBand::fullRange:    return { 20.0, 8000.0 };
        case LevelCheckBand::speaker:
        default:                           return { 500.0, 8000.0 };
    }
}

std::vector<float> createBandPassedPinkNoise (double sampleRate,
                                              double durationSeconds,
                                              LevelCheckBand band,
                                              int randomSeed)
{
    const auto limits = levelCheckBandLimitsHz (band);
    return createBandPassedPinkNoise (sampleRate, durationSeconds, limits[0], limits[1], randomSeed);
}

std::vector<float> createBandPassedPinkNoise (double sampleRate,
                                              double durationSeconds,
                                              double lowCutHz,
                                              double highCutHz,
                                              int randomSeed)
{
    if (! std::isfinite (sampleRate)
        || ! std::isfinite (durationSeconds)
        || ! std::isfinite (lowCutHz)
        || ! std::isfinite (highCutHz)
        || sampleRate <= 0.0
        || durationSeconds <= 0.0
        || lowCutHz <= 0.0)
    {
        return {};
    }

    const auto safeHighCutHz = juce::jmin (highCutHz, sampleRate * 0.45);
    if (safeHighCutHz <= lowCutHz)
        return {};

    const auto sampleCount = juce::jmax (1, (int) std::round (durationSeconds * sampleRate));
    std::vector<float> output ((size_t) sampleCount, 0.0f);
    juce::Random random ((juce::int64) randomSeed);
    double b0 = 0.0, b1 = 0.0, b2 = 0.0, b3 = 0.0, b4 = 0.0, b5 = 0.0, b6 = 0.0;
    juce::IIRFilter highPass;
    juce::IIRFilter lowPass;
    highPass.setCoefficients (juce::IIRCoefficients::makeHighPass (sampleRate, lowCutHz));
    lowPass.setCoefficients (juce::IIRCoefficients::makeLowPass (sampleRate, safeHighCutHz));

    auto peak = 0.0f;

    for (int sample = 0; sample < sampleCount; ++sample)
    {
        const auto white = (float) (random.nextDouble() * 2.0 - 1.0);
        b0 = 0.99886 * b0 + white * 0.0555179;
        b1 = 0.99332 * b1 + white * 0.0750759;
        b2 = 0.96900 * b2 + white * 0.1538520;
        b3 = 0.86650 * b3 + white * 0.3104856;
        b4 = 0.55000 * b4 + white * 0.5329522;
        b5 = -0.7616 * b5 - white * 0.0168980;
        const auto pink = (float) (b0 + b1 + b2 + b3 + b4 + b5 + b6 + white * 0.5362);
        b6 = white * 0.115926;

        auto filtered = highPass.processSingleSampleRaw (pink);
        filtered = lowPass.processSingleSampleRaw (filtered);
        output[(size_t) sample] = filtered;
        peak = juce::jmax (peak, std::abs (filtered));
    }

    if (peak > 0.0f)
    {
        for (auto& sample : output)
            sample /= peak;
    }

    return output;
}

bool hasUsableDirectArrival (const std::vector<float>& response, double sampleRate,
                             int expectedSample, int directSample) noexcept
{
    if (! std::isfinite (sampleRate) || sampleRate <= 0.0 || sampleRate > 1000000.0
        || ! juce::isPositiveAndBelow (expectedSample, (int) response.size())
        || ! juce::isPositiveAndBelow (directSample, (int) response.size()))
        return false;

    const auto radius = (int) std::ceil (0.002 * sampleRate);
    const auto peak = findPeakInfoInRange (response, directSample - radius, directSample + radius);
    return peak.valid && peak.absValue >= arrivalThreshold (response, sampleRate, expectedSample);
}

MeasurementPassResult processCapturedPass (const std::array<std::vector<float>, 2>& recordedInputs,
                                           double sampleRate,
                                           int directChannel,
                                           const PreparedSweep& preparedSweep,
                                           const ProcessingOptions& options)
{
    MeasurementPassResult result;

    if (! std::isfinite (sampleRate) || sampleRate <= 0.0)
    {
        result.error = "Captured pass has an invalid sample rate.";
        return result;
    }

    if (! juce::isPositiveAndBelow (directChannel, 2))
    {
        result.error = "Captured pass has an invalid direct channel.";
        return result;
    }

    if (preparedSweep.inverseFilter.empty())
    {
        result.error = "Captured pass cannot be processed because the inverse sweep is empty.";
        return result;
    }

    if (! processingOptionsLookUsable (options))
    {
        result.error = "Captured pass cannot be processed because the processing options are invalid.";
        return result;
    }

    if (recordedInputs[0].empty() || recordedInputs[1].empty())
    {
        result.error = "Captured pass is missing one or both input channels.";
        return result;
    }

    if (recordedInputs[0].size() != recordedInputs[1].size())
    {
        result.error = "Captured pass input channels have mismatched lengths.";
        return result;
    }

    if (! recordedInputsContainOnlyFiniteSamples (recordedInputs))
    {
        result.error = "Captured pass contains non-finite input samples.";
        return result;
    }

    result.sampleRate = sampleRate;
    result.directChannel = directChannel;
    result.sweepRangeHz = std::array { preparedSweep.definition.startHz, preparedSweep.definition.endHz };
    result.rawInputs = recordedInputs;

    ConvolutionPlan earPlan; // both ears have the same length
    for (int channel = 0; channel < 2; ++channel)
    {
        result.rawDiagnostics[(size_t) channel] = makeDiagnostics (result.rawInputs[(size_t) channel]);
        result.deconvolvedResponses[(size_t) channel] = deconvolveRecording (result.rawInputs[(size_t) channel], preparedSweep, earPlan);
        for(auto& sample:result.deconvolvedResponses[(size_t)channel])sample/=(float)options.excitationGainLinear;
        result.appliedExcitationGainLinear=options.excitationGainLinear;
        result.deconvolvedDiagnostics[(size_t) channel] = makeDiagnostics (result.deconvolvedResponses[(size_t) channel]);
    }
    earPlan.reset();

    auto directPeakSelection = selectMeasurementDirectPeak (result.deconvolvedResponses[(size_t) directChannel],
                                                             preparedSweep, true);
    if (options.directPeakHintSample < 0)
        result.sweepOriginSample = preparedSweep.definition.preRollSamples + (int) preparedSweep.inverseFilter.size() / 2;
    if (options.directPeakHintSample >= 0)
    {
        if (! juce::isPositiveAndBelow (options.directPeakHintSample,
                                        (int) result.deconvolvedResponses[(size_t) directChannel].size()))
        {
            result.error = "The validated direct-peak hint is outside the deconvolved response.";
            return result;
        }

        const auto hintedMagnitude = std::abs (result.deconvolvedResponses[(size_t) directChannel]
                                                                            [(size_t) options.directPeakHintSample]);
        if (! std::isfinite (hintedMagnitude) || hintedMagnitude <= 0.0f)
        {
            result.error = "The validated direct-peak hint does not identify a finite response peak.";
            return result;
        }

        directPeakSelection.selectedSample = options.directPeakHintSample;
        directPeakSelection.expectedSample = options.directPeakHintSample;
        directPeakSelection.expectedWindowPeak = { options.directPeakHintSample, hintedMagnitude, true };
        directPeakSelection.expectedWindowRelativeDb = magnitudeRatioToDb (
            hintedMagnitude,
            directPeakSelection.globalPeak.absValue);
        directPeakSelection.usedExpectedWindow = true;
    }
    result.directPeakSample = directPeakSelection.selectedSample;
    result.globalDirectPeakSample = directPeakSelection.globalPeak.sample;
    result.expectedWindowDirectPeakSample = directPeakSelection.expectedWindowPeak.sample;
    result.expectedWindowDirectPeakRelativeDb = directPeakSelection.expectedWindowRelativeDb;
    result.directPeakUsedExpectedWindow = directPeakSelection.usedExpectedWindow;

    for (int ear = 0; ear < 2; ++ear)
    {
        if (! hasUsableDirectArrival (result.deconvolvedResponses[(size_t) ear], sampleRate,
                                      directPeakSelection.expectedSample, result.directPeakSample))
        {
            result.missingDirectArrival = true;
            result.error = juce::String::fromUTF8 (ear == 0
                ? "왼쪽 귀에서 직접음을 찾지 못했습니다. 마이크 연결과 입력을 확인하고 다시 측정하세요."
                : "오른쪽 귀에서 직접음을 찾지 못했습니다. 마이크 연결과 입력을 확인하고 다시 측정하세요.");
            return result;
        }
        if (options.directPeakHintSample < 0 && result.rawDiagnostics[(size_t) ear].peakAbs >= 0.99995f)
            result.warnings.add (juce::String::fromUTF8 ("마이크 입력이 한계에 도달했습니다. 게인을 낮추고 다시 측정하세요."));
    }

    if (options.directPeakHintSample < 0 && result.directPeakSample > result.sweepOriginSample)
        result.notes.add ("Route delay (samples): " + juce::String (result.directPeakSample - result.sweepOriginSample));

    // A sweep's leading lobes and its main peak belong to one arrival.
    const auto radius = (int) std::ceil (0.002 * sampleRate);
    const auto direct = findPeakInfoInRange (result.deconvolvedResponses[(size_t) directChannel],
                                              result.directPeakSample - radius, result.directPeakSample + radius);
    if (directPeakSelection.usedExpectedWindow
        && std::abs (result.globalDirectPeakSample - result.directPeakSample) > radius
        && magnitudeRatioToDb (direct.absValue, directPeakSelection.globalPeak.absValue)
              < suspiciousExpectedDirectWindowRelativeDb)
        result.warnings.add (juce::String::fromUTF8 ("직접음보다 강한 별도 신호가 있습니다. 반사음과 연결을 확인하고 다시 측정하세요."));
    else if (! directPeakSelection.usedExpectedWindow)
        result.warnings.add (juce::String::fromUTF8 ("예상 구간에서 직접음을 찾지 못했습니다. 출력 지연과 연결을 확인하세요."));

    result.finalResponses = finalisePassResponses (result.deconvolvedResponses,
                                                   sampleRate,
                                                   result.directPeakSample, 0,
                                                   options,
                                                   result.cropStartSample,
                                                   result.finalWindowCenterSamples);

    if (! finalResponsesLookStructurallyValid (result.finalResponses))
    {
        result.error = "Captured pass produced invalid final response channels.";
        return result;
    }

    for (int channel = 0; channel < 2; ++channel)
    {
        result.finalDiagnostics[(size_t) channel] = makeDiagnostics (result.finalResponses[(size_t) channel]);
        result.anyFinalNearZero = result.anyFinalNearZero || result.finalDiagnostics[(size_t) channel].isNearZero (options.nearZeroThreshold);
    }

    result.available = true;
    result.error.clear();
    return result;
}

MeasurementPassResult processCapturedMonoPass (const std::vector<float>& recordedInput,
                                               double sampleRate,
                                               const PreparedSweep& preparedSweep,
                                               const ProcessingOptions& options)
{
    MeasurementPassResult result;

    if (! std::isfinite (sampleRate) || sampleRate <= 0.0)
    {
        result.error = "Captured mono pass has an invalid sample rate.";
        return result;
    }

    if (preparedSweep.inverseFilter.empty())
    {
        result.error = "Captured mono pass cannot be processed because the inverse sweep is empty.";
        return result;
    }

    if (! processingOptionsLookUsable (options))
    {
        result.error = "Captured mono pass cannot be processed because the processing options are invalid.";
        return result;
    }

    if (recordedInput.empty())
    {
        result.error = "Captured mono pass is missing its input channel.";
        return result;
    }

    for (const auto sample : recordedInput)
    {
        if (! std::isfinite (sample))
        {
            result.error = "Captured mono pass contains non-finite input samples.";
            return result;
        }
    }

    result.sampleRate = sampleRate;
    result.directChannel = 0;
    result.sweepRangeHz = std::array { preparedSweep.definition.startHz, preparedSweep.definition.endHz };
    result.rawInputs[0] = recordedInput;
    result.rawInputs[1] = result.rawInputs[0];
    result.rawDiagnostics[0] = makeDiagnostics (result.rawInputs[0]);
    result.rawDiagnostics[1] = result.rawDiagnostics[0];

    result.deconvolvedResponses[0] = deconvolveRecording (result.rawInputs[0], preparedSweep);
    for(auto& sample:result.deconvolvedResponses[0])sample/=(float)options.excitationGainLinear;
    result.appliedExcitationGainLinear=options.excitationGainLinear;
    result.deconvolvedResponses[1] = result.deconvolvedResponses[0];
    result.deconvolvedDiagnostics[0] = makeDiagnostics (result.deconvolvedResponses[0]);
    result.deconvolvedDiagnostics[1] = result.deconvolvedDiagnostics[0];

    auto directPeakSelection = selectMeasurementDirectPeak (result.deconvolvedResponses[0], preparedSweep);
    if (options.directPeakHintSample >= 0)
    {
        if (! juce::isPositiveAndBelow (options.directPeakHintSample,
                                        (int) result.deconvolvedResponses[0].size()))
        {
            result.error = "The validated direct-peak hint is outside the deconvolved response.";
            return result;
        }

        const auto hintedMagnitude = std::abs (result.deconvolvedResponses[0][(size_t) options.directPeakHintSample]);
        if (! std::isfinite (hintedMagnitude) || hintedMagnitude <= 0.0f)
        {
            result.error = "The validated direct-peak hint does not identify a finite response peak.";
            return result;
        }

        directPeakSelection.selectedSample = options.directPeakHintSample;
        directPeakSelection.expectedSample = options.directPeakHintSample;
        directPeakSelection.expectedWindowPeak = { options.directPeakHintSample, hintedMagnitude, true };
        directPeakSelection.expectedWindowRelativeDb = magnitudeRatioToDb (
            hintedMagnitude,
            directPeakSelection.globalPeak.absValue);
        directPeakSelection.usedExpectedWindow = true;
    }
    result.directPeakSample = directPeakSelection.selectedSample;
    result.globalDirectPeakSample = directPeakSelection.globalPeak.sample;
    result.expectedWindowDirectPeakSample = directPeakSelection.expectedWindowPeak.sample;
    result.expectedWindowDirectPeakRelativeDb = directPeakSelection.expectedWindowRelativeDb;
    result.directPeakUsedExpectedWindow = directPeakSelection.usedExpectedWindow;

    if (directPeakSelection.globalPeak.valid
        && directPeakSelection.expectedWindowPeak.valid
        && directPeakSelection.globalPeak.sample != directPeakSelection.expectedWindowPeak.sample
        && directPeakSelection.usedExpectedWindow
        && directPeakSelection.expectedWindowRelativeDb < suspiciousExpectedDirectWindowRelativeDb)
    {
        result.warnings.add ("Expected direct-arrival peak was "
                             + juce::String (directPeakSelection.expectedWindowRelativeDb, 1)
                             + " dB below a stronger later/global peak. "
                             + "The pass was cropped from expected direct timing, but the capture may contain a late echo, stale buffer, clipping, or routing feedback.");
    }
    else if (directPeakSelection.globalPeak.valid
             && directPeakSelection.expectedWindowPeak.valid
             && ! directPeakSelection.usedExpectedWindow)
    {
        result.warnings.add ("Expected direct-arrival peak was too weak relative to the global peak; crop fell back to the global peak. "
                             "Inspect the pass for missing direct sound, stale capture data, or a bad output/input route.");
    }

    if (directPeakSelection.usedExpectedWindow
        && directPeakSelection.selectedSample - directPeakSelection.expectedSample > (int) std::round (suspiciousDirectPeakOffsetSeconds * sampleRate))
    {
        result.warnings.add ("Selected direct-arrival peak is "
                             + juce::String (directPeakSelection.selectedSample - directPeakSelection.expectedSample)
                             + " samples later than the expected sweep timing. "
                             + "This may be normal route latency, but automatic processor handoff should be treated cautiously if the capture sounds wrong.");
    }

    if (options.cropStartHintSample >= 0
        && (options.cropStartHintSample >= (int) result.deconvolvedResponses[0].size()
            || options.fdwEnabled))
    {
        result.error = "A reference-aligned crop must be inside the response and cannot use a direct-peak FDW.";
        return result;
    }
    result.cropStartSample = options.cropStartHintSample >= 0
        ? options.cropStartHintSample : juce::jmax (0, result.directPeakSample - options.preRollSamples);
    result.finalResponses[0] = copyWindowedIr (result.deconvolvedResponses[0],
                                               result.cropStartSample,
                                               options.outputLength);
    result.finalWindowCenterSamples[0] = findPeakIndex (result.finalResponses[0]);
    if (options.fdwEnabled)
    {
        const auto channelCenter = juce::jlimit (0,
                                                 juce::jmax (0, options.outputLength - 1),
                                                 result.finalWindowCenterSamples[0]);
        result.finalResponses[0] = applyFdwToImpulse (result.finalResponses[0],
                                                       sampleRate,
                                                       channelCenter,
                                                       options.fdwCycles);
    }
    result.finalResponses[1] = result.finalResponses[0];
    result.finalWindowCenterSamples[1] = result.finalWindowCenterSamples[0];

    if (! finalResponsesLookStructurallyValid (result.finalResponses))
    {
        result.error = "Captured mono pass produced invalid final response channels.";
        return result;
    }

    result.finalDiagnostics[0] = makeDiagnostics (result.finalResponses[0]);
    result.finalDiagnostics[1] = result.finalDiagnostics[0];
    result.anyFinalNearZero = result.finalDiagnostics[0].isNearZero (options.nearZeroThreshold);
    result.available = true;
    result.error.clear();
    return result;
}

namespace
{
bool shareTimeBase (const MeasurementPassResult& left, const MeasurementPassResult& right)
{
    return left.available && right.available && left.measurementRun && left.measurementRun == right.measurementRun
        && left.sweepOriginSample >= 0 && right.sweepOriginSample >= 0 && left.sampleRate == right.sampleRate;
}

MeasurementPassResult rebuildWithDelay (const MeasurementPassResult& existing, const ProcessingOptions& options,
                                         int delay)
{
    if (! existing.available)
        return existing;

    // A stored final impulse has no deconvolution from which to rebuild a crop.
    if (existing.deconvolvedResponses[0].empty() && existing.deconvolvedResponses[1].empty()
        && finalResponsesLookStructurallyValid (existing.finalResponses))
        return existing;

    MeasurementPassResult result = existing;
    result.speakerDelaySamples = delay;
    result.anyFinalNearZero = false;
    if (! processingOptionsLookUsable (options))
    {
        result.available = false;
        result.error = "Captured pass cannot be rebuilt because the processing options are invalid.";
        result.finalResponses = {};
        return result;
    }

    result.finalResponses = finalisePassResponses (existing.deconvolvedResponses,
                                                   existing.sampleRate,
                                                   existing.directPeakSample, delay,
                                                   options,
                                                   result.cropStartSample,
                                                   result.finalWindowCenterSamples);

    if (! finalResponsesLookStructurallyValid (result.finalResponses))
    {
        result.available = false;
        result.error = "Captured pass rebuild produced invalid final response channels.";
        return result;
    }

    for (int channel = 0; channel < 2; ++channel)
    {
        result.finalDiagnostics[(size_t) channel] = makeDiagnostics (result.finalResponses[(size_t) channel]);
        result.anyFinalNearZero = result.anyFinalNearZero || result.finalDiagnostics[(size_t) channel].isNearZero (options.nearZeroThreshold);
    }

    return result;
}

} // namespace

MeasurementPassResult rebuildPassFinalStage (const MeasurementPassResult& existing, const ProcessingOptions& options)
{
    return rebuildWithDelay (existing, options, existing.speakerDelaySamples);
}

std::array<MeasurementPassResult, 2> rebuildBinauralPair (
    const MeasurementPassResult& left, const MeasurementPassResult& right, const ProcessingOptions& options)
{
    // Different sweep lengths add different inverse-filter offsets, even on one clock.
    const auto delta = shareTimeBase (left, right)
        ? (right.directPeakSample - right.sweepOriginSample) - (left.directPeakSample - left.sweepOriginSample)
        : 0;
    return { rebuildWithDelay (left, options, juce::jmax (0, -delta)),
             rebuildWithDelay (right, options, juce::jmax (0, delta)) };
}

MeasurementProcessingResult assembleMeasurement (const MeasurementPassResult* leftPass,
                                                const MeasurementPassResult* rightPass)
{
    MeasurementProcessingResult result;

    if (leftPass == nullptr || rightPass == nullptr || ! leftPass->available || ! rightPass->available)
        return result;

    if (! std::isfinite (leftPass->sampleRate)
        || ! std::isfinite (rightPass->sampleRate)
        || leftPass->sampleRate <= 0.0
        || rightPass->sampleRate <= 0.0
        || std::abs (leftPass->sampleRate - rightPass->sampleRate) > 1.0)
    {
        return result;
    }

    const auto expectedLength = leftPass->finalResponses[0].size();
    if (expectedLength == 0)
        return result;

    for (const auto* pass : { leftPass, rightPass })
    {
        for (const auto& channel : pass->finalResponses)
            if (channel.size() != expectedLength)
                return result;
    }

    result.directPeakSamples = { leftPass->directPeakSample - leftPass->cropStartSample,
                                 rightPass->directPeakSample - rightPass->cropStartSample };
    if (shareTimeBase (*leftPass, *rightPass))
    {
        if (leftPass->cropStartSample - leftPass->sweepOriginSample
              != rightPass->cropStartSample - rightPass->sweepOriginSample)
            return result;
        for (const auto sample : result.directPeakSamples)
            if (! juce::isPositiveAndBelow (sample, (int) expectedLength))
                return result;
        result.speakerArrivalDifferenceMeasured = true;
    }
    result.ready = true;
    result.sampleRate = leftPass->sampleRate;
    result.finalChannels[0] = leftPass->finalResponses[0];
    result.finalChannels[1] = leftPass->finalResponses[1];
    result.finalChannels[2] = rightPass->finalResponses[0];
    result.finalChannels[3] = rightPass->finalResponses[1];

    for (size_t index = 0; index < result.finalChannels.size(); ++index)
    {
        result.finalDiagnostics[index] = makeDiagnostics (result.finalChannels[index]);
        result.anyNearZero = result.anyNearZero || result.finalDiagnostics[index].isNearZero();
    }

    return result;
}
} // namespace xtc::BrirMeasurementProcessor
