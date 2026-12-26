#include "OmnidirectionalCorrectionDesigner.h"

#include "Brir/BrirConditioning.h"
#include "DenseGaussianSmoothing.h"
#include "SourceCorrectionDesigner.h"
#include "Spatialization/FftPlanCache.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <limits>
#include <numeric>

namespace xtc::measurements
{
namespace
{
constexpr double magnitudeFloor = 1.0e-9;
constexpr double stableFineSmoothingStartHz = 200.0;
constexpr double stableFineSmoothingMiddleHz = 2000.0;
constexpr double stableFineSmoothingHighHz = 8000.0;
constexpr double stableNullProtectionMaximumHz = 500.0;
constexpr double stableNullProtectionStartDb = 3.0;
constexpr double stableNullProtectionFullDb = 9.0;

using CancellationCheck = std::function<bool()>;

bool cancellationRequested (const CancellationCheck* shouldCancel)
{
    return shouldCancel != nullptr && *shouldCancel && (*shouldCancel)();
}

struct Peak
{
    bool valid = false;
    int sample = 0;
    double magnitude = 0.0;
};

bool containsOnlyFiniteSamples (const std::vector<float>& samples) noexcept
{
    return std::all_of (samples.begin(), samples.end(), [] (float sample) { return std::isfinite (sample); });
}

Peak findPeak (const std::vector<float>& samples)
{
    Peak peak;
    for (int sample = 0; sample < (int) samples.size(); ++sample)
    {
        const auto magnitude = std::abs ((double) samples[(size_t) sample]);
        if (std::isfinite (magnitude) && magnitude > peak.magnitude)
        {
            peak.valid = true;
            peak.sample = sample;
            peak.magnitude = magnitude;
        }
    }
    peak.valid = peak.valid && peak.magnitude > magnitudeFloor;
    return peak;
}

double findLeadingEdge (const std::vector<float>& samples, const Peak& peak, double sampleRate)
{
    if (! peak.valid)
        return 0.0;

    const auto searchStart = juce::jmax (0, peak.sample - (int) std::round (0.010 * sampleRate));
    const auto threshold = peak.magnitude * 0.20;
    auto leadingEdge = peak.sample;

    for (int sample = peak.sample; sample >= searchStart; --sample)
    {
        if (std::abs ((double) samples[(size_t) sample]) < threshold)
        {
            leadingEdge = juce::jmin (peak.sample, sample + 1);
            break;
        }
    }

    return (double) leadingEdge;
}

double findEarlyEnergyCentroid (const std::vector<float>& samples, const Peak& peak, double sampleRate)
{
    if (! peak.valid)
        return 0.0;

    const auto start = juce::jmax (0, peak.sample - (int) std::round (0.0005 * sampleRate));
    const auto end = juce::jmin ((int) samples.size(), peak.sample + (int) std::round (0.0020 * sampleRate) + 1);
    auto weightedSample = 0.0;
    auto energy = 0.0;

    for (int sample = start; sample < end; ++sample)
    {
        const auto value = (double) samples[(size_t) sample];
        const auto sampleEnergy = value * value;
        weightedSample += sampleEnergy * (double) sample;
        energy += sampleEnergy;
    }

    return energy > magnitudeFloor ? weightedSample / energy : (double) peak.sample;
}

double crestConfidence (const std::vector<float>& samples, const Peak& peak)
{
    if (! peak.valid || samples.empty())
        return 0.0;

    auto sumSquares = 0.0;
    for (const auto sample : samples)
        sumSquares += (double) sample * (double) sample;
    const auto rms = std::sqrt (sumSquares / (double) samples.size());
    const auto crestDb = 20.0 * std::log10 (peak.magnitude / std::max (magnitudeFloor, rms));
    return juce::jlimit (0.0, 1.0, (crestDb - 6.0) / 24.0);
}

ArrivalCandidate makeCandidate (ArrivalMethod method,
                                double measurementSample,
                                 double referenceSample,
                                 double sampleRate,
                                 double speedOfSound,
                                 double confidence,
                                 bool hasTimingReference,
                                 TimingReferenceKind referenceKind)
{
    ArrivalCandidate candidate;
    candidate.method = method;
    candidate.measurementSample = measurementSample;
    candidate.timingReferenceSample = referenceSample;
    candidate.relativeDelaySamples = measurementSample - referenceSample;
    candidate.relativeDelayMs = 1000.0 * candidate.relativeDelaySamples / sampleRate;
    candidate.confidence = confidence;
    candidate.valid = std::isfinite (candidate.relativeDelaySamples)
                   && std::isfinite (candidate.relativeDelayMs);

    const auto propagationSeconds = candidate.relativeDelaySamples / sampleRate;
    if (candidate.valid && hasTimingReference
        && referenceKind == TimingReferenceKind::captureInput
        && propagationSeconds >= 0.0 && propagationSeconds <= 1.0)
    {
        candidate.estimatedDistanceMetres = propagationSeconds * speedOfSound;
        candidate.distanceEstimateValid = true;
    }
    else if (candidate.valid && hasTimingReference
             && referenceKind == TimingReferenceKind::captureInput)
        candidate.warning = "Timing-reference latency does not produce a plausible non-negative acoustic distance.";
    else if (candidate.valid && hasTimingReference)
        candidate.warning = "The acoustic output reference provides a relative path difference, not an absolute microphone distance.";
    else if (candidate.valid)
        candidate.warning = "No timing reference was captured; relative output alignment is available, but absolute distance is not.";

    return candidate;
}

int nextPowerOfTwo (int value)
{
    auto result = 1;
    while (result < value && result < (1 << 29))
        result <<= 1;
    return result;
}

int fftOrderForSize (int size)
{
    auto order = 0;
    while ((1 << order) < size)
        ++order;
    return order;
}

double median (std::vector<double> values)
{
    if (values.empty())
        return 0.0;
    const auto middle = values.begin() + (std::ptrdiff_t) values.size() / 2;
    std::nth_element (values.begin(), middle, values.end());
    auto result = *middle;
    if ((values.size() & 1U) == 0)
    {
        const auto lower = std::max_element (values.begin(), middle);
        result = 0.5 * (result + *lower);
    }
    return result;
}

double smoothStep (double value)
{
    value = juce::jlimit (0.0, 1.0, value);
    return value * value * (3.0 - 2.0 * value);
}

double correctionBandWeight (double frequencyHz, double lowHz, double highHz)
{
    if (frequencyHz <= 0.0)
        return 0.0;
    const auto lowerStart = std::max (1.0, lowHz / std::pow (2.0, 1.0 / 3.0));
    const auto upperEnd = highHz * std::pow (2.0, 1.0 / 3.0);
    const auto lowerWeight = frequencyHz >= lowHz ? 1.0
        : smoothStep ((std::log2 (frequencyHz) - std::log2 (lowerStart))
                      / std::max (1.0e-9, std::log2 (lowHz) - std::log2 (lowerStart)));
    const auto upperWeight = frequencyHz <= highHz ? 1.0
        : 1.0 - smoothStep ((std::log2 (frequencyHz) - std::log2 (highHz))
                            / std::max (1.0e-9, std::log2 (upperEnd) - std::log2 (highHz)));
    return juce::jlimit (0.0, 1.0, lowerWeight * upperWeight);
}

double stableSmoothingDivisor (double frequencyHz) noexcept
{
    if (frequencyHz <= stableFineSmoothingStartHz)
        return 24.0;
    if (frequencyHz < stableFineSmoothingMiddleHz)
    {
        const auto position = std::log2 (frequencyHz / stableFineSmoothingStartHz)
                            / std::log2 (stableFineSmoothingMiddleHz
                                         / stableFineSmoothingStartHz);
        return juce::jmap (juce::jlimit (0.0, 1.0, position), 24.0, 12.0);
    }
    if (frequencyHz < stableFineSmoothingHighHz)
    {
        const auto position = std::log2 (frequencyHz / stableFineSmoothingMiddleHz)
                            / std::log2 (stableFineSmoothingHighHz
                                         / stableFineSmoothingMiddleHz);
        return juce::jmap (juce::jlimit (0.0, 1.0, position), 12.0, 6.0);
    }
    return 6.0;
}

std::vector<double> applyStableFrequencyDependentSmoothing (
    const std::vector<double>& frequenciesHz,
    const std::vector<double>& magnitudesDb,
    double minimumFrequencyHz,
    const CancellationCheck* shouldCancel = nullptr)
{
    if (frequenciesHz.size() != magnitudesDb.size())
        return {};

    std::vector<double> smoothed (magnitudesDb.size(), 0.0);
    for (size_t index = 0; index < frequenciesHz.size(); ++index)
    {
        if ((index & 31U) == 0U
            && cancellationRequested (shouldCancel))
            return {};
        const auto centerFrequency =
            std::max ({ 1.0, minimumFrequencyHz, frequenciesHz[index] });
        const auto divisor = stableSmoothingDivisor (centerFrequency);
        const auto bandwidthOctaves = 1.0 / divisor;
        const auto sigmaOctaves =
            bandwidthOctaves / (2.0 * std::sqrt (2.0 * std::log (2.0)));
        const auto cutoffOctaves = 3.0 * sigmaOctaves;
        const auto lowerFrequency =
            centerFrequency * std::pow (2.0, -cutoffOctaves);
        const auto upperFrequency =
            centerFrequency * std::pow (2.0, cutoffOctaves);
        const auto first = std::lower_bound (
            frequenciesHz.begin(), frequenciesHz.end(), lowerFrequency);
        const auto last = std::upper_bound (
            frequenciesHz.begin(), frequenciesHz.end(), upperFrequency);

        auto weightedSum = 0.0;
        auto weightSum = 0.0;
        for (auto sample = first; sample != last; ++sample)
        {
            const auto sampleIndex =
                (size_t) std::distance (frequenciesHz.begin(), sample);
            const auto frequency =
                std::max ({ 1.0, minimumFrequencyHz, *sample });
            const auto deltaOctaves = std::log2 (frequency / centerFrequency);
            const auto normalisedDelta = deltaOctaves / sigmaOctaves;
            const auto weight =
                std::exp (-0.5 * normalisedDelta * normalisedDelta);
            weightedSum += weight * magnitudesDb[sampleIndex];
            weightSum += weight;
        }
        smoothed[index] =
            weightSum > 0.0 ? weightedSum / weightSum : magnitudesDb[index];
    }
    return smoothed;
}

std::vector<float> minimumPhaseImpulseFromMagnitude (const std::vector<double>& positiveMagnitudes,
                                                     int fftSize,
                                                     int firLength,
                                                     const CancellationCheck* shouldCancel = nullptr)
{
    std::vector<std::complex<float>> logMagnitude ((size_t) fftSize);
    std::vector<std::complex<float>> cepstrum ((size_t) fftSize);
    std::vector<std::complex<float>> minimumCepstrum ((size_t) fftSize);
    std::vector<std::complex<float>> complexLogSpectrum ((size_t) fftSize);
    std::vector<std::complex<float>> spectrum ((size_t) fftSize);
    std::vector<std::complex<float>> timeDomain ((size_t) fftSize);

    for (int bin = 0; bin <= fftSize / 2; ++bin)
    {
        if ((bin & 255) == 0 && cancellationRequested (shouldCancel))
            return {};
        const auto magnitude = std::max (magnitudeFloor, positiveMagnitudes[(size_t) bin]);
        const auto value = (float) std::log (magnitude);
        logMagnitude[(size_t) bin] = { value, 0.0f };
        if (bin > 0 && bin < fftSize / 2)
            logMagnitude[(size_t) (fftSize - bin)] = { value, 0.0f };
    }

    const xtc::spatial::FftPlanCache::Lease fftPlan (fftOrderForSize (fftSize));
    const auto& fft = fftPlan.fft();
    fft.perform (logMagnitude.data(), cepstrum.data(), true);
    if (cancellationRequested (shouldCancel))
        return {};
    minimumCepstrum[0] = { cepstrum[0].real(), 0.0f };
    minimumCepstrum[(size_t) (fftSize / 2)] = { cepstrum[(size_t) (fftSize / 2)].real(), 0.0f };
    for (int sample = 1; sample < fftSize / 2; ++sample)
        minimumCepstrum[(size_t) sample] = { 2.0f * cepstrum[(size_t) sample].real(), 0.0f };

    fft.perform (minimumCepstrum.data(), complexLogSpectrum.data(), false);
    if (cancellationRequested (shouldCancel))
        return {};
    for (int bin = 0; bin < fftSize; ++bin)
    {
        if ((bin & 255) == 0 && cancellationRequested (shouldCancel))
            return {};
        spectrum[(size_t) bin] = std::exp (complexLogSpectrum[(size_t) bin]);
    }
    fft.perform (spectrum.data(), timeDomain.data(), true);
    if (cancellationRequested (shouldCancel))
        return {};

    std::vector<float> impulse ((size_t) firLength, 0.0f);
    for (int sample = 0; sample < firLength && sample < fftSize; ++sample)
        impulse[(size_t) sample] = std::isfinite (timeDomain[(size_t) sample].real())
            ? timeDomain[(size_t) sample].real()
            : 0.0f;

    // Minimum-phase energy is front-loaded; only taper the low-energy tail to
    // avoid a hard finite-FIR boundary without moving the direct onset.
    const auto taperLength = juce::jlimit (32, 512, firLength / 8);
    for (int offset = 0; offset < taperLength; ++offset)
    {
        const auto sample = firLength - taperLength + offset;
        const auto phase = (double) offset / (double) juce::jmax (1, taperLength - 1);
        const auto window = 0.5 + 0.5 * std::cos (juce::MathConstants<double>::pi * phase);
        impulse[(size_t) sample] *= (float) window;
    }
    return impulse;
}
std::complex<double> linkwitzRileyComplex (CrossoverType type,
                                           int order,
                                           double frequencyHz,
                                           double crossoverFrequencyHz,
                                           double sampleRate)
{
    if (type == CrossoverType::off)
        return { 1.0, 0.0 };
    if ((type != CrossoverType::lowPass && type != CrossoverType::highPass)
        || (order != 2 && order != 4 && order != 6 && order != 8)
        || frequencyHz < 0.0 || crossoverFrequencyHz <= 0.0
        || crossoverFrequencyHz >= sampleRate * 0.5)
        return {};
    const auto butterworthOrder = order / 2;
    const auto warped = std::tan (juce::MathConstants<double>::pi * frequencyHz / sampleRate)
                      / std::tan (juce::MathConstants<double>::pi * crossoverFrequencyHz / sampleRate);
    const std::complex<double> s { 0.0, warped };
    std::complex<double> response { 1.0, 0.0 };
    for (auto index = 0; index < butterworthOrder; ++index)
    {
        const auto poleAngle = juce::MathConstants<double>::pi
                             * (double) (2 * index + butterworthOrder + 1)
                             / (double) (2 * butterworthOrder);
        const auto pole = std::polar (1.0, poleAngle);
        const auto section = type == CrossoverType::lowPass
            ? -pole / (s - pole) : s / (s - pole);
        response *= section;
    }
    return response * response;
}

std::vector<float> finiteImpulseFromPositiveSpectrum (
    const std::vector<std::complex<double>>& positiveSpectrum,
    int fftSize,
    int firLength,
    const CancellationCheck* shouldCancel)
{
    if (positiveSpectrum.size() != (size_t) fftSize / 2 + 1)
        return {};
    std::vector<std::complex<float>> spectrum ((size_t) fftSize);
    std::vector<std::complex<float>> timeDomain ((size_t) fftSize);
    for (int bin = 0; bin <= fftSize / 2; ++bin)
    {
        if ((bin & 255) == 0 && cancellationRequested (shouldCancel))
            return {};
        const auto value = positiveSpectrum[(size_t) bin];
        if (! std::isfinite (value.real()) || ! std::isfinite (value.imag()))
            return {};
        spectrum[(size_t) bin] = { (float) value.real(), (float) value.imag() };
        if (bin > 0 && bin < fftSize / 2)
            spectrum[(size_t) (fftSize - bin)] = { (float) value.real(), (float) -value.imag() };
    }
    const xtc::spatial::FftPlanCache::Lease fftPlan (fftOrderForSize (fftSize));
    const auto& fft = fftPlan.fft();
    fft.perform (spectrum.data(), timeDomain.data(), true);
    std::vector<float> result ((size_t) firLength, 0.0f);
    for (int sample = 0; sample < firLength; ++sample)
    {
        if (! std::isfinite (timeDomain[(size_t) sample].real()))
            return {};
        result[(size_t) sample] = timeDomain[(size_t) sample].real();
    }
    const auto taperLength = juce::jlimit (32, 512, firLength / 8);
    for (int offset = 0; offset < taperLength; ++offset)
    {
        const auto sample = firLength - taperLength + offset;
        const auto phase = (double) offset / (double) juce::jmax (1, taperLength - 1);
        result[(size_t) sample] *= (float) (0.5 + 0.5 * std::cos (
            juce::MathConstants<double>::pi * phase));
    }
    return result;
}

} // namespace

juce::String toDisplayString (ArrivalMethod method)
{
    switch (method)
    {
        case ArrivalMethod::leadingEdge: return "Leading edge";
        case ArrivalMethod::earlyEnergyCentroid: return "Early-energy centroid";
        case ArrivalMethod::directPeak:
        default: return "Direct peak";
    }
}

juce::String toDisplayString (CrossoverType type)
{
    switch (type)
    {
        case CrossoverType::lowPass: return "Low-pass";
        case CrossoverType::highPass: return "High-pass";
        case CrossoverType::off:
        default: return "Off";
    }
}

juce::String toDisplayString (CorrectionConditioningMode mode)
{
    switch (mode)
    {
        case CorrectionConditioningMode::stable: return "Stable";
        case CorrectionConditioningMode::referenceAligned: return "Reference aligned (full IR)";
        case CorrectionConditioningMode::legacy:
        default: return "Legacy";
    }
}

ArrivalAnalysis analyseArrival (const CapturedResponse& capture, double speedOfSound)
{
    ArrivalAnalysis analysis;
    analysis.sampleRate = capture.sampleRate;
    const auto hasTimingReference = ! capture.timingReferenceImpulse.empty();
    if (! std::isfinite (capture.sampleRate) || capture.sampleRate <= 0.0
        || capture.measurementImpulse.empty()
        || ! containsOnlyFiniteSamples (capture.measurementImpulse)
        || (hasTimingReference && ! containsOnlyFiniteSamples (capture.timingReferenceImpulse)))
    {
        analysis.warning = "Arrival analysis requires a finite measurement impulse and valid sample rate.";
        return analysis;
    }

    const auto measurementPeak = findPeak (capture.measurementImpulse);
    const auto referencePeak = hasTimingReference ? findPeak (capture.timingReferenceImpulse) : Peak { true, 0, 1.0 };
    if (! measurementPeak.valid || ! referencePeak.valid)
    {
        analysis.warning = "A usable peak was not found in the measurement or timing-reference impulse.";
        return analysis;
    }

    const auto measurementConfidence = crestConfidence (capture.measurementImpulse, measurementPeak);
    const auto confidence = hasTimingReference
        ? std::min (measurementConfidence, crestConfidence (capture.timingReferenceImpulse, referencePeak))
        : measurementConfidence;
    analysis.candidates.push_back (makeCandidate (ArrivalMethod::directPeak,
                                                  (double) measurementPeak.sample,
                                                  (double) referencePeak.sample,
                                                  capture.sampleRate,
                                                  speedOfSound,
                                                  confidence,
                                                  hasTimingReference,
                                                  capture.timingReferenceKind));
    analysis.candidates.push_back (makeCandidate (ArrivalMethod::leadingEdge,
                                                  findLeadingEdge (capture.measurementImpulse, measurementPeak, capture.sampleRate),
                                                  hasTimingReference
                                                      ? findLeadingEdge (capture.timingReferenceImpulse, referencePeak, capture.sampleRate)
                                                      : 0.0,
                                                  capture.sampleRate,
                                                  speedOfSound,
                                                  confidence * 0.9,
                                                  hasTimingReference,
                                                  capture.timingReferenceKind));
    analysis.candidates.push_back (makeCandidate (ArrivalMethod::earlyEnergyCentroid,
                                                  findEarlyEnergyCentroid (capture.measurementImpulse, measurementPeak, capture.sampleRate),
                                                  hasTimingReference
                                                      ? findEarlyEnergyCentroid (capture.timingReferenceImpulse, referencePeak, capture.sampleRate)
                                                      : 0.0,
                                                  capture.sampleRate,
                                                  speedOfSound,
                                                  confidence * 0.8,
                                                  hasTimingReference,
                                                  capture.timingReferenceKind));
    if (confidence < 0.25)
        analysis.warning = "Arrival peaks have a low crest factor; compare all delay candidates before applying.";
    else if (! hasTimingReference)
        analysis.warning = "No timing reference: delays are comparable across outputs captured by this session, but absolute distance is unavailable.";
    else if (capture.timingReferenceKind == TimingReferenceKind::acousticOutput)
        analysis.warning = "Timing is relative to the selected hardware output; absolute microphone distance is unavailable.";
    return analysis;
}

const ArrivalCandidate* findArrivalCandidate (const ArrivalAnalysis& analysis, ArrivalMethod method) noexcept
{
    const auto found = std::find_if (analysis.candidates.begin(), analysis.candidates.end(),
                                     [method] (const ArrivalCandidate& candidate) { return candidate.method == method; });
    return found != analysis.candidates.end() ? &*found : nullptr;
}

std::vector<AlignmentDelay> calculateAlignmentDelays (const std::vector<CapturedResponse>& captures,
                                                       ArrivalMethod method,
                                                       double speedOfSound)
{
    std::vector<AlignmentDelay> delays;
    delays.reserve (captures.size());
    auto latestArrivalSeconds = -std::numeric_limits<double>::infinity();

    for (const auto& capture : captures)
    {
        AlignmentDelay delay;
        delay.outputChannel = capture.outputChannel;
        const auto analysis = analyseArrival (capture, speedOfSound);
        const auto* candidate = findArrivalCandidate (analysis, method);
        if (candidate != nullptr && candidate->valid)
        {
            delay.valid = true;
            delay.measuredArrivalMs = candidate->relativeDelayMs;
            latestArrivalSeconds = std::max (latestArrivalSeconds, candidate->relativeDelayMs / 1000.0);
        }
        delays.push_back (delay);
    }

    if (! std::isfinite (latestArrivalSeconds))
        return delays;

    for (auto& delay : delays)
        if (delay.valid)
            delay.appliedDelayMs = std::max (0.0, latestArrivalSeconds * 1000.0 - delay.measuredArrivalMs);
    return delays;
}

double linkwitzRileyMagnitude (CrossoverType type,
                              int order,
                              double frequencyHz,
                              double crossoverFrequencyHz,
                              double sampleRate) noexcept
{
    if (type != CrossoverType::off
        && type != CrossoverType::lowPass
        && type != CrossoverType::highPass)
        return 0.0;
    if (type == CrossoverType::off)
        return 1.0;
    if (! std::isfinite (frequencyHz) || ! std::isfinite (crossoverFrequencyHz)
        || ! std::isfinite (sampleRate) || frequencyHz < 0.0 || crossoverFrequencyHz <= 0.0
        || sampleRate <= 0.0 || crossoverFrequencyHz >= sampleRate * 0.5
        || (order != 2 && order != 4 && order != 6 && order != 8))
        return 0.0;

    if (frequencyHz <= 0.0)
        return type == CrossoverType::lowPass ? 1.0 : 0.0;
    if (frequencyHz >= sampleRate * 0.5)
        return type == CrossoverType::lowPass ? 0.0 : 1.0;

    const auto warpedFrequency = std::tan (juce::MathConstants<double>::pi * frequencyHz / sampleRate);
    const auto warpedCrossover = std::tan (juce::MathConstants<double>::pi * crossoverFrequencyHz / sampleRate);
    const auto ratio = std::max (1.0e-12, warpedFrequency / std::max (1.0e-12, warpedCrossover));
    const auto exponent = juce::jlimit (-700.0, 700.0, (double) order * std::log (ratio));
    const auto ratioPower = std::exp (exponent);
    return type == CrossoverType::lowPass ? 1.0 / (1.0 + ratioPower)
                                           : ratioPower / (1.0 + ratioPower);
}

double technicalCorrectionTargetDb (double frequencyHz,
                                    double targetLevelDb,
                                    CrossoverType crossoverType,
                                    double crossoverFrequencyHz,
                                    int linkwitzRileyOrder,
                                    double sampleRate) noexcept
{
    if (! std::isfinite (frequencyHz) || ! std::isfinite (targetLevelDb))
        return std::numeric_limits<double>::quiet_NaN();
    const auto magnitude = linkwitzRileyMagnitude (
        crossoverType, linkwitzRileyOrder, frequencyHz,
        crossoverFrequencyHz, sampleRate);
    if (! std::isfinite (magnitude) || magnitude < 0.0)
        return std::numeric_limits<double>::quiet_NaN();
    return targetLevelDb + 20.0 * std::log10 (std::max (1.0e-12, magnitude));
}

static bool populateFilterAndPredictionDiagnostics (
    CorrectionDesignResult& result,
    const std::vector<float>& filterImpulse,
    double appliedDelayMs,
    const CancellationCheck* shouldCancel = nullptr)
{
    if (filterImpulse.empty() || ! containsOnlyFiniteSamples (filterImpulse)
        || result.frequenciesHz.size() < 2
        || result.measuredComplex.size() != result.frequenciesHz.size()
        || ! std::isfinite (result.sampleRate) || result.sampleRate <= 0.0
        || ! std::isfinite (appliedDelayMs) || appliedDelayMs < 0.0)
    {
        result.error = "Stored correction FIR or its measurement diagnostics are invalid.";
        return false;
    }

    const auto fftSize = (int) ((result.frequenciesHz.size() - 1) * 2);
    if (fftSize <= 0 || (fftSize & (fftSize - 1)) != 0
        || filterImpulse.size() > (size_t) fftSize)
    {
        result.error = "Stored correction FIR is incompatible with the project analysis size.";
        return false;
    }

    const xtc::spatial::FftPlanCache::Lease fftPlan (fftOrderForSize (fftSize));
    const auto& fft = fftPlan.fft();
    std::vector<std::complex<float>> timeDomain ((size_t) fftSize);
    std::vector<std::complex<float>> frequencyDomain ((size_t) fftSize);
    for (size_t sample = 0; sample < filterImpulse.size(); ++sample)
        timeDomain[sample] = { filterImpulse[sample], 0.0f };
    fft.perform (timeDomain.data(), frequencyDomain.data(), false);
    if (cancellationRequested (shouldCancel))
    {
        result.error = "Correction preview cancelled.";
        return false;
    }

    const auto positiveBinCount = result.frequenciesHz.size();
    result.filterComplex.resize (positiveBinCount);
    result.predictedComplex.resize (positiveBinCount);
    result.actualFilterDb.resize (positiveBinCount, -180.0);
    result.predictedDb.resize (positiveBinCount, -180.0);
    const auto delaySeconds = appliedDelayMs / 1000.0;
    for (size_t bin = 0; bin < positiveBinCount; ++bin)
    {
        if ((bin & 255U) == 0U
            && cancellationRequested (shouldCancel))
        {
            result.error = "Correction preview cancelled.";
            return false;
        }
        const auto filter = std::complex<double> {
            (double) frequencyDomain[bin].real(),
            (double) frequencyDomain[bin].imag()
        };
        const auto phase = -juce::MathConstants<double>::twoPi
                         * result.frequenciesHz[bin] * delaySeconds;
        const auto delay = std::polar (1.0, phase);
        const auto predicted = result.measuredComplex[bin] * filter * delay;
        result.filterComplex[bin] = filter;
        result.predictedComplex[bin] = predicted;
        result.actualFilterDb[bin] = 20.0 * std::log10 (
            std::max (magnitudeFloor, std::abs (filter)));
        result.predictedDb[bin] = 20.0 * std::log10 (
            std::max (magnitudeFloor, std::abs (predicted)));
    }
    return true;
}

static CorrectionDesignResult designMinimumPhaseCorrectionInternal (
    const std::vector<float>& measurementImpulse,
    double sampleRate,
    const CorrectionSettings& settings,
    const TargetCurveModel* targetCurve,
    int directPeakSample,
    double appliedDelayMs,
    const std::vector<float>* suppliedStableConditioning,
    const CancellationCheck* shouldCancel,
    const MicrophoneCalibrationState* microphoneCalibration,
    bool directSmoothingReference = false,
    bool includeDisplayCurve = true)
{
    CorrectionDesignResult result;
    result.sampleRate = sampleRate;
    auto cancellationLatched = false;
    const CancellationCheck latchedCancellation = [&]
    {
        cancellationLatched = cancellationLatched
                           || cancellationRequested (shouldCancel);
        return cancellationLatched;
    };
    const auto* effectiveCancellation = shouldCancel != nullptr
        ? &latchedCancellation : nullptr;
    const auto stopIfCancelled = [&]
    {
        if (! cancellationRequested (effectiveCancellation))
            return false;
        result.valid = false;
        result.error = "Correction preview cancelled.";
        return true;
    };
    if (stopIfCancelled())
        return result;
    if (microphoneCalibration != nullptr)
    {
        juce::String calibrationError;
        if (! microphoneCalibration->isValid (calibrationError))
        {
            result.error = "Microphone calibration is invalid: "
                         + calibrationError;
            return result;
        }
    }
    if (measurementImpulse.empty() || ! containsOnlyFiniteSamples (measurementImpulse)
        || ! std::isfinite (sampleRate) || sampleRate <= 0.0
        || ! std::isfinite (appliedDelayMs) || appliedDelayMs < 0.0)
    {
        result.error = "Correction design requires a finite measurement impulse and valid sample rate.";
        return result;
    }

    const auto validCrossoverType =
        settings.crossoverType == CrossoverType::off
        || settings.crossoverType == CrossoverType::lowPass
        || settings.crossoverType == CrossoverType::highPass;
    const auto validConditioningMode =
        settings.conditioningMode == CorrectionConditioningMode::legacy
        || settings.conditioningMode == CorrectionConditioningMode::stable
        || settings.conditioningMode == CorrectionConditioningMode::referenceAligned;
    const auto smoothingModeValue = static_cast<int> (settings.smoothingMode);
    const auto crossoverActive = settings.crossoverType != CrossoverType::off;
    if ((settings.technicalTarget
            && (sampleRate != technicalCorrectionSampleRate
                || settings.firLength != technicalCorrectionFirLength))
        || settings.firLength < 256 || settings.firLength > 16384
        || ! validCrossoverType || ! validConditioningMode
        || smoothingModeValue < static_cast<int> (FractionalOctaveSmoothingMode::off)
        || smoothingModeValue > static_cast<int> (FractionalOctaveSmoothingMode::octave3)
        || ! std::isfinite (settings.correctionLowHz)
        || ! std::isfinite (settings.correctionHighHz)
        || ! std::isfinite (settings.maximumBoostDb)
        || ! std::isfinite (settings.maximumCutDb)
        || ! std::isfinite (settings.crossoverFrequencyHz)
        || settings.correctionLowHz <= 0.0 || settings.correctionHighHz <= settings.correctionLowHz
        || settings.correctionHighHz > sampleRate * 0.5
        || settings.maximumBoostDb < 0.0 || settings.maximumCutDb < 0.0
        || ! std::isfinite (settings.stableFdwCycles)
        || settings.stableFdwCycles <= 0.0
        || settings.crossoverFrequencyHz <= 0.0
        || (crossoverActive
            && (settings.crossoverFrequencyHz >= sampleRate * 0.5
                || (settings.linkwitzRileyOrder != 2 && settings.linkwitzRileyOrder != 4
                    && settings.linkwitzRileyOrder != 6 && settings.linkwitzRileyOrder != 8))))
    {
        result.error = settings.technicalTarget
            ? "Technical correction requires 48 kHz and a 4096-tap FIR."
            : "Correction or Linkwitz-Riley settings are invalid for the measurement sample rate.";
        return result;
    }

    const auto firLength = settings.firLength;
    TargetCurveModel normalizedTarget;
    if (targetCurve != nullptr)
    {
        normalizedTarget = *targetCurve;
        // Technical mode carries forward only the shared level. It intentionally
        // accepts legacy tilt/shelf/point data without interpreting it, so an
        // explicit conversion does not fail because of obsolete controls.
        if (settings.technicalTarget)
        {
            if (! std::isfinite (normalizedTarget.targetLevelDb))
            {
                result.error = "Technical correction target level must be finite.";
                return result;
            }
        }
        else
        {
            std::string targetError;
            if (! TargetCurveModel::validateAndNormalize (normalizedTarget, targetError))
            {
                result.error = "Target curve is invalid: " + juce::String (targetError);
                return result;
            }
        }
    }

    auto stageStarted = juce::Time::getMillisecondCounterHiRes();
    const auto elapsedStage = [&]
    {
        const auto now = juce::Time::getMillisecondCounterHiRes();
        const auto elapsed = now - stageStarted;
        stageStarted = now;
        return elapsed;
    };
    auto designImpulse = measurementImpulse;
    if (settings.conditioningMode == CorrectionConditioningMode::stable)
    {
        if (! juce::isPositiveAndBelow (directPeakSample, (int) measurementImpulse.size()))
        {
            result.error = "Stable correction requires a validated direct peak.";
            return result;
        }
        designImpulse = suppliedStableConditioning != nullptr
            ? *suppliedStableConditioning
            : (effectiveCancellation != nullptr
                   ? applyFdwToImpulseCancellable (
                         measurementImpulse,
                         sampleRate,
                         directPeakSample,
                         settings.stableFdwCycles,
                         *effectiveCancellation)
                   : applyFdwToImpulse (
                         measurementImpulse,
                         sampleRate,
                         directPeakSample,
                         settings.stableFdwCycles));
        if (stopIfCancelled())
            return result;
        if (designImpulse.size() != measurementImpulse.size()
            || ! containsOnlyFiniteSamples (designImpulse))
        {
            result.error = "Stable FDW conditioning produced an invalid impulse.";
            return result;
        }
    }
    if (stopIfCancelled())
        return result;

    result.timings.conditioningMs = elapsedStage();
    const auto fftSize = nextPowerOfTwo (std::max ({ 4096, firLength * 4, (int) measurementImpulse.size() * 2 }));
    const xtc::spatial::FftPlanCache::Lease fftPlan (fftOrderForSize (fftSize));
    const auto& fft = fftPlan.fft();
    std::vector<std::complex<float>> timeDomain ((size_t) fftSize);
    std::vector<std::complex<float>> frequencyDomain ((size_t) fftSize);
    for (size_t sample = 0; sample < measurementImpulse.size() && sample < timeDomain.size(); ++sample)
        timeDomain[sample] = { measurementImpulse[sample], 0.0f };
    fft.perform (timeDomain.data(), frequencyDomain.data(), false);
    if (stopIfCancelled())
        return result;

    const auto positiveBinCount = (size_t) fftSize / 2 + 1;
    result.frequenciesHz.resize (positiveBinCount);
    result.measuredComplex.resize (positiveBinCount);
    std::vector<double> measuredDb (positiveBinCount, -180.0);
    for (size_t bin = 0; bin < positiveBinCount; ++bin)
    {
        if ((bin & 255U) == 0U && stopIfCancelled())
            return result;
        result.frequenciesHz[bin] = sampleRate * (double) bin / (double) fftSize;
        const auto responseCorrectionDb = microphoneCalibration != nullptr
            ? microphoneCalibration->effectiveFrequencyCorrectionDbAt (
                  result.frequenciesHz[bin])
            : 0.0;
        const auto calibratedGain = std::pow (
            10.0, responseCorrectionDb / 20.0);
        result.measuredComplex[bin] = calibratedGain * std::complex<double> {
            (double) frequencyDomain[bin].real(),
            (double) frequencyDomain[bin].imag()
        };
        measuredDb[bin] = 20.0 * std::log10 (
            std::max (magnitudeFloor,
                      (double) std::abs (frequencyDomain[bin])))
                        + responseCorrectionDb;
    }
    result.timings.measuredSpectrumMs = elapsedStage();
    const auto fixedSmoothing=[&](const std::vector<double>& db,FractionalOctaveSmoothingMode mode,
                                  double maximumOutputHz=std::numeric_limits<double>::infinity())
    {
        if(directSmoothingReference||settings.conditioningMode==CorrectionConditioningMode::legacy)
            return applyFractionalOctaveSmoothingToTargetAxis(result.frequenciesHz,db,result.frequenciesHz,mode,settings.correctionLowHz);
        const auto divisor=smoothingOctaveDivisor(mode);
        if(divisor<=0)return db;
        return smoothDenseGaussianSpectrum(result.frequenciesHz,db,settings.correctionLowHz,
            [divisor](double){return divisor;},latchedCancellation,false,maximumOutputHz);
    };
    const bool needsMeasuredSmoothing=includeDisplayCurve
        ||settings.conditioningMode==CorrectionConditioningMode::legacy||targetCurve==nullptr;
    if(needsMeasuredSmoothing)result.measuredSmoothedDb = fixedSmoothing(measuredDb,settings.smoothingMode);
    result.timings.measuredSmoothingMs = elapsedStage();
    if (stopIfCancelled())
        return result;

    auto designMeasuredDb = measuredDb;
    if (settings.conditioningMode != CorrectionConditioningMode::legacy)
    {
        std::fill (timeDomain.begin(), timeDomain.end(), std::complex<float> {});
        for (size_t sample = 0; sample < designImpulse.size() && sample < timeDomain.size(); ++sample)
            timeDomain[sample] = { designImpulse[sample], 0.0f };
        fft.perform (timeDomain.data(), frequencyDomain.data(), false);
        if (stopIfCancelled())
            return result;
        for (size_t bin = 0; bin < positiveBinCount; ++bin)
        {
            if ((bin & 255U) == 0U && stopIfCancelled())
                return result;
            designMeasuredDb[bin] = 20.0 * std::log10 (
                std::max (magnitudeFloor,
                          (double) std::abs (frequencyDomain[bin])))
                + (microphoneCalibration != nullptr
                       ? microphoneCalibration->effectiveFrequencyCorrectionDbAt (
                             result.frequenciesHz[bin])
                       : 0.0);
        }
        result.designConditionedDb = directSmoothingReference
            ? applyStableFrequencyDependentSmoothing(result.frequenciesHz,designMeasuredDb,settings.correctionLowHz,effectiveCancellation)
            : smoothDenseGaussianSpectrum(result.frequenciesHz,designMeasuredDb,settings.correctionLowHz,
                stableSmoothingDivisor,latchedCancellation);
        if (stopIfCancelled())
            return result;
    }
    else
    {
        result.designConditionedDb = result.measuredSmoothedDb;
    }

    result.timings.conditionedSpectrumAndSmoothingMs = elapsedStage();
    auto referenceLow = std::max (settings.correctionLowHz, 100.0);
    auto referenceHigh = std::min (settings.correctionHighHz, 1000.0);
    if (settings.crossoverType == CrossoverType::lowPass)
    {
        referenceLow = std::max (settings.correctionLowHz, 20.0);
        referenceHigh = std::min (settings.correctionHighHz, settings.crossoverFrequencyHz * 0.7);
    }
    else if (settings.crossoverType == CrossoverType::highPass)
    {
        referenceLow = std::max (settings.correctionLowHz, settings.crossoverFrequencyHz * 1.4);
        referenceHigh = std::min (settings.correctionHighHz, std::max (referenceLow * 2.0, 1000.0));
    }
    if (referenceHigh <= referenceLow)
    {
        referenceLow = settings.correctionLowHz;
        referenceHigh = settings.correctionHighHz;
    }

    std::vector<double> referenceValues;
    for (size_t bin = 1; bin < positiveBinCount; ++bin)
    {
        if ((bin & 255U) == 0U && stopIfCancelled())
            return result;
        if (result.frequenciesHz[bin] >= referenceLow && result.frequenciesHz[bin] <= referenceHigh)
            referenceValues.push_back (needsMeasuredSmoothing?result.measuredSmoothedDb[bin]:measuredDb[bin]);
    }
    if (referenceValues.empty())
    {
        result.error = "No usable bins exist in the correction reference band.";
        return result;
    }
    result.referenceLevelDb = median (std::move (referenceValues));
    if (targetCurve != nullptr)
        result.referenceLevelDb = normalizedTarget.targetLevelDb;

    std::vector<double> requestedMagnitudes (positiveBinCount, 1.0);
    std::vector<double> roomCorrectionMagnitudes (positiveBinCount, 1.0);
    result.targetDb.resize (positiveBinCount, 0.0);
    result.requestedFilterDb.resize (positiveBinCount, 0.0);
    result.boostProtectionDb.resize (positiveBinCount, 0.0);
    auto broadStableResponse = std::vector<double> {};
    if (settings.conditioningMode != CorrectionConditioningMode::legacy)
        broadStableResponse = fixedSmoothing(designMeasuredDb,FractionalOctaveSmoothingMode::octave3,
            settings.technicalTarget ? std::numeric_limits<double>::infinity() : stableNullProtectionMaximumHz);
    // In a sufficiently attenuated LR stop band we retain only this broad
    // envelope for cuts. Fine ripple is not meaningful room-EQ work there.
    const auto broadTechnicalResponse = settings.technicalTarget
        ? (settings.conditioningMode != CorrectionConditioningMode::legacy
            ? broadStableResponse
            : fixedSmoothing(designMeasuredDb,FractionalOctaveSmoothingMode::octave3))
        : std::vector<double> {};
    if (stopIfCancelled())
        return result;

    result.timings.broadEnvelopeMs = elapsedStage();
    for (size_t bin = 0; bin < positiveBinCount; ++bin)
    {
        if ((bin & 255U) == 0U && stopIfCancelled())
            return result;
        const auto frequencyHz = result.frequenciesHz[bin];
        const auto weight = correctionBandWeight (frequencyHz, settings.correctionLowHz, settings.correctionHighHz);
        const auto crossoverMagnitude = linkwitzRileyMagnitude (settings.crossoverType,
                                                                settings.linkwitzRileyOrder,
                                                                frequencyHz,
                                                                settings.crossoverFrequencyHz,
                                                                sampleRate);
        const auto crossoverDb = 20.0 * std::log10 (std::max (1.0e-6, crossoverMagnitude));

        auto correctionDb = 0.0;
        auto technicalStopBandEnvelopeCutDb = 0.0;
        if (settings.technicalTarget)
        {
            // Technical mode has one shared flat acoustic level plus the selected
            // LR branch. Old tilt, shelf, and manual points are intentionally not
            // folded into this target.
            const auto targetDb = result.referenceLevelDb;
            result.targetDb[bin] = technicalCorrectionTargetDb (
                frequencyHz, targetDb, settings.crossoverType,
                settings.crossoverFrequencyHz, settings.linkwitzRileyOrder,
                sampleRate);
            correctionDb = juce::jlimit (
                -settings.maximumCutDb, settings.maximumBoostDb,
                targetDb - result.designConditionedDb[bin]);
            if (settings.conditioningMode != CorrectionConditioningMode::legacy
                && correctionDb > 0.0
                && frequencyHz <= stableNullProtectionMaximumHz
                && broadStableResponse.size() == positiveBinCount)
            {
                const auto nullDepthDb = std::max (
                    0.0, broadStableResponse[bin] - result.designConditionedDb[bin]);
                auto allowedFraction = 1.0;
                if (nullDepthDb >= stableNullProtectionFullDb)
                    allowedFraction = 0.0;
                else if (nullDepthDb > stableNullProtectionStartDb)
                {
                    const auto x = (nullDepthDb - stableNullProtectionStartDb)
                                 / (stableNullProtectionFullDb - stableNullProtectionStartDb);
                    const auto protectedBlend = x * x * (3.0 - 2.0 * x);
                    allowedFraction = 1.0 - protectedBlend;
                }
                const auto protectedCorrection = correctionDb * allowedFraction;
                result.boostProtectionDb[bin] = correctionDb - protectedCorrection;
                correctionDb = protectedCorrection;
            }
            // Once the branch is down, stop chasing fine ripple. Blend rather
            // than switching at a hard threshold and keep the coarse residual
            // envelope within the normal cut limit.
            const auto stopBandBlend = smoothStep (juce::jlimit (
                0.0, 1.0, (-crossoverDb - 15.0) / 12.0));
            if (broadTechnicalResponse.size() == positiveBinCount)
            {
                const auto coarseCutDb = juce::jlimit (
                    -settings.maximumCutDb, 0.0,
                    targetDb - broadTechnicalResponse[bin]);
                correctionDb = correctionDb * (1.0 - stopBandBlend)
                             + coarseCutDb * stopBandBlend;
                technicalStopBandEnvelopeCutDb = coarseCutDb * stopBandBlend;
            }
        }
        else if (targetCurve == nullptr)
        {
            correctionDb = juce::jlimit (
                -settings.maximumCutDb,
                settings.maximumBoostDb,
                result.referenceLevelDb - result.measuredSmoothedDb[bin]);
            result.targetDb[bin] = result.measuredSmoothedDb[bin]
                                 + (result.referenceLevelDb - result.measuredSmoothedDb[bin]) * weight
                                 + crossoverDb;
        }
        else
        {
            const auto evaluationFrequency = std::max (
                sampleRate / (double) fftSize, frequencyHz);
            const auto targetDb = normalizedTarget.evaluateDb (
                evaluationFrequency,
                sampleRate,
                settings.correctionLowHz,
                settings.correctionHighHz);
            if (! std::isfinite (targetDb))
            {
                result.error = "Target curve evaluation failed.";
                return result;
            }
            result.targetDb[bin] = targetDb + crossoverDb;
            correctionDb = juce::jlimit (
                -settings.maximumCutDb,
                settings.maximumBoostDb,
                targetDb - result.designConditionedDb[bin]);

            if (settings.conditioningMode != CorrectionConditioningMode::legacy
                && correctionDb > 0.0
                && frequencyHz <= stableNullProtectionMaximumHz
                && broadStableResponse.size() == positiveBinCount)
            {
                const auto nullDepthDb = std::max (
                    0.0, broadStableResponse[bin] - result.designConditionedDb[bin]);
                auto allowedFraction = 1.0;
                if (nullDepthDb >= stableNullProtectionFullDb)
                    allowedFraction = 0.0;
                else if (nullDepthDb > stableNullProtectionStartDb)
                {
                    const auto x = (nullDepthDb - stableNullProtectionStartDb)
                                 / (stableNullProtectionFullDb
                                    - stableNullProtectionStartDb);
                    const auto smoothStep = x * x * (3.0 - 2.0 * x);
                    allowedFraction = 1.0 - smoothStep;
                }
                const auto protectedCorrection = correctionDb * allowedFraction;
                result.boostProtectionDb[bin] = correctionDb - protectedCorrection;
                correctionDb = protectedCorrection;
            }
        }

        if (settings.technicalTarget
            && broadTechnicalResponse.size() == positiveBinCount
            && settings.correctionHighHz > settings.correctionLowHz)
        {
            // During the final octave below the upper curtain replace detailed
            // room EQ with one broad level offset. Above the edge that offset
            // alone releases through `weight`, giving a shelf-like transition
            // without carrying fine correction into the upper band.
            const auto edgeStartHz = std::max (
                settings.correctionLowHz, settings.correctionHighHz * 0.5);
            const auto edgeBlend = edgeStartHz >= settings.correctionHighHz
                ? (frequencyHz >= settings.correctionHighHz ? 1.0 : 0.0)
                : (frequencyHz <= edgeStartHz ? 0.0
                    : smoothStep (std::log (std::max (frequencyHz, edgeStartHz) / edgeStartHz)
                                  / std::log (settings.correctionHighHz / edgeStartHz)));
            const auto coarseOffsetDb = juce::jlimit (
                -settings.maximumCutDb, settings.maximumBoostDb,
                result.referenceLevelDb - broadTechnicalResponse[bin]);
            correctionDb = correctionDb * (1.0 - edgeBlend)
                         + coarseOffsetDb * edgeBlend;
        }
        // The correction curtain affects room equalisation only. The LR branch
        // remains active outside it, and this smooth release returns the upper
        // band to its measured gain without a second shelf.
        correctionDb *= weight;
        // Fine room EQ stops at the curtain. A broad negative stop-band
        // envelope remains after it, so a large native residual cannot evade
        // the selected LR target merely because it is above correctionHighHz.
        correctionDb += technicalStopBandEnvelopeCutDb * (1.0 - weight);
        roomCorrectionMagnitudes[bin] = std::pow (10.0, juce::jlimit (
            -120.0, settings.maximumBoostDb, correctionDb) / 20.0);
        const auto requestedDb = juce::jlimit (
            -120.0, settings.maximumBoostDb, correctionDb + crossoverDb);
        result.requestedFilterDb[bin] = requestedDb;
        requestedMagnitudes[bin] = std::pow (10.0, requestedDb / 20.0);
    }
    if (requestedMagnitudes.size() > 1)
    {
        requestedMagnitudes[0] = requestedMagnitudes[1];
        roomCorrectionMagnitudes[0] = roomCorrectionMagnitudes[1];
    }

    if (! (settings.technicalTarget && settings.crossoverType != CrossoverType::off))
        result.impulseResponse = minimumPhaseImpulseFromMagnitude (
            requestedMagnitudes, fftSize, firLength, effectiveCancellation);
    else
    {
        // Preserve the analytic LR branch phase and combine it with a separately
        // minimum-phase, regularized room correction before emitting one FIR.
        const auto roomImpulse = minimumPhaseImpulseFromMagnitude (
            roomCorrectionMagnitudes, fftSize, firLength, effectiveCancellation);
        std::vector<std::complex<float>> roomTime ((size_t) fftSize);
        std::vector<std::complex<float>> roomSpectrum ((size_t) fftSize);
        for (size_t sample = 0; sample < roomImpulse.size(); ++sample)
            roomTime[sample] = { roomImpulse[sample], 0.0f };
        const xtc::spatial::FftPlanCache::Lease fftPlan (fftOrderForSize (fftSize));
        const auto& fft = fftPlan.fft();
        fft.perform (roomTime.data(), roomSpectrum.data(), false);
        std::vector<std::complex<double>> combined ((size_t) fftSize / 2 + 1);
        for (size_t bin = 0; bin < combined.size(); ++bin)
        {
            if ((bin & 255U) == 0U && cancellationRequested (effectiveCancellation))
            {
                result.error = "Correction preview cancelled.";
                return result;
            }
            auto branch = linkwitzRileyComplex (settings.crossoverType,
                settings.linkwitzRileyOrder, result.frequenciesHz[bin],
                settings.crossoverFrequencyHz, sampleRate);
            // LR2 and LR6 electrical LP are opposite in polarity to their HP
            // partner at crossover. Encode the documented acoustic complement
            // in the one emitted FIR; LR4/LR8 are already in phase.
            if (settings.crossoverType == CrossoverType::lowPass
                && (settings.linkwitzRileyOrder == 2 || settings.linkwitzRileyOrder == 6))
                branch = -branch;
            combined[bin] = std::complex<double> { roomSpectrum[bin].real(), roomSpectrum[bin].imag() }
                          * branch;
        }
        result.impulseResponse = finiteImpulseFromPositiveSpectrum (
            combined, fftSize, firLength, effectiveCancellation);
    }
    if (stopIfCancelled())
        return result;
    const auto finite = containsOnlyFiniteSamples (result.impulseResponse);
    const auto peak = finite && ! result.impulseResponse.empty()
        ? *std::max_element (result.impulseResponse.begin(), result.impulseResponse.end(),
                            [] (float left, float right) { return std::abs (left) < std::abs (right); })
        : 0.0f;
    if (! finite || result.impulseResponse.empty() || std::abs (peak) <= 1.0e-9f)
    {
        result.error = "Minimum-phase reconstruction produced an invalid or silent FIR.";
        result.impulseResponse.clear();
        return result;
    }

    result.timings.reconstructionMs = elapsedStage();
    if (! populateFilterAndPredictionDiagnostics (
            result, result.impulseResponse, appliedDelayMs,
            effectiveCancellation))
    {
        result.impulseResponse.clear();
        return result;
    }

    result.timings.diagnosticsMs = elapsedStage();
    result.valid = true;
    result.summary = "Minimum-phase FIR " + juce::String (firLength)
                   + " taps | " + toDisplayString (settings.conditioningMode)
                   + " | correction " + juce::String (settings.correctionLowHz, 0)
                   + "-" + juce::String (settings.correctionHighHz, 0) + " Hz"
                   + " | boost/cut +" + juce::String (settings.maximumBoostDb, 1)
                   + "/-" + juce::String (settings.maximumCutDb, 1) + " dB"
                   + " | crossover " + toDisplayString (settings.crossoverType)
                   + (settings.crossoverType == CrossoverType::off
                          ? juce::String {}
                          : " LR" + juce::String (settings.linkwitzRileyOrder)
                            + " @ " + juce::String (settings.crossoverFrequencyHz, 1) + " Hz");
    if (settings.technicalTarget)
    {
        result.summary += " | technical shared target @ 48 kHz / 4096 taps";
        if (settings.crossoverType == CrossoverType::lowPass
            && (settings.linkwitzRileyOrder == 2 || settings.linkwitzRileyOrder == 6))
            result.summary += " | LP polarity inverted for LR phase complement";
    }
    if (microphoneCalibration != nullptr
        && microphoneCalibration->applyFrequencyResponse)
        result.summary += " | microphone FR calibrated";
    if (settings.conditioningMode != CorrectionConditioningMode::legacy)
    {
        const auto protectedBins = (int) std::count_if (
            result.boostProtectionDb.begin(),
            result.boostProtectionDb.end(),
            [] (double value) { return value > 1.0e-6; });
        result.summary += (settings.conditioningMode == CorrectionConditioningMode::referenceAligned
                            ? juce::String (" | full retained IR | direct arrival unknown")
                            : " | FDW " + juce::String (settings.stableFdwCycles, 1) + " cycles")
                        + " | protected low-frequency bins "
                        + juce::String (protectedBins);
    }
    return result;
}

CorrectionDesignResult designMinimumPhaseCorrection (
    const std::vector<float>& measurementImpulse,
    double sampleRate,
    const CorrectionSettings& settings,
    double appliedDelayMs,
    const MicrophoneCalibrationState* microphoneCalibration)
{
    return designMinimumPhaseCorrectionInternal (
        measurementImpulse,
        sampleRate,
        settings,
        nullptr,
        -1,
        appliedDelayMs,
        nullptr,
        nullptr,
        microphoneCalibration);
}

CorrectionDesignResult designMinimumPhaseCorrection (
    const std::vector<float>& measurementImpulse,
    double sampleRate,
    const CorrectionSettings& settings,
    const TargetCurveModel& targetCurve,
    int directPeakSample,
    double appliedDelayMs,
    const std::vector<float>* stableConditionedImpulse,
    const MicrophoneCalibrationState* microphoneCalibration)
{
    return designMinimumPhaseCorrectionInternal (
        measurementImpulse,
        sampleRate,
        settings,
        &targetCurve,
        directPeakSample,
        appliedDelayMs,
        stableConditionedImpulse,
        nullptr,
        microphoneCalibration);
}

CorrectionDesignResult designMinimumPhaseCorrectionCancellable (
    const std::vector<float>& measurementImpulse,
    double sampleRate,
    const CorrectionSettings& settings,
    const TargetCurveModel& targetCurve,
    int directPeakSample,
    double appliedDelayMs,
    const std::vector<float>* stableConditionedImpulse,
    const std::function<bool()>& shouldCancel,
    const MicrophoneCalibrationState* microphoneCalibration,
    bool directSmoothingReference)
{
    return designMinimumPhaseCorrectionInternal (
        measurementImpulse,
        sampleRate,
        settings,
        &targetCurve,
        directPeakSample,
        appliedDelayMs,
        stableConditionedImpulse,
        &shouldCancel,
        microphoneCalibration,
        directSmoothingReference);
}

CorrectionDesignResult designSourceCorrectionCancellable(const std::vector<float>& impulse,
    double sampleRate,const CorrectionSettings& settings,const TargetCurveModel& target,
    int directPeakSample,const std::function<bool()>& shouldCancel)
{
    return designMinimumPhaseCorrectionInternal(impulse,sampleRate,settings,&target,
        directPeakSample,0.0,nullptr,&shouldCancel,nullptr,false,false);
}

CorrectionDesignResult rebuildCorrectionDiagnosticsFromStoredFilter (
    const std::vector<float>& measurementImpulse,
    double sampleRate,
    const CorrectionSettings& settings,
    const TargetCurveModel& targetCurve,
    int directPeakSample,
    double appliedDelayMs,
    const std::vector<float>& storedFilterImpulse,
    const MicrophoneCalibrationState* microphoneCalibration)
{
    auto result = designMinimumPhaseCorrectionInternal (
        measurementImpulse,
        sampleRate,
        settings,
        &targetCurve,
        directPeakSample,
        appliedDelayMs,
        nullptr,
        nullptr,
        microphoneCalibration);
    if (! result.valid)
        return result;

    result.valid = false;
    result.impulseResponse = storedFilterImpulse;
    if (! populateFilterAndPredictionDiagnostics (
            result, result.impulseResponse, appliedDelayMs))
    {
        result.impulseResponse.clear();
        return result;
    }
    result.valid = true;
    return result;
}

std::vector<float> prepareStableCorrectionConditioning (
    const std::vector<float>& measurementImpulse,
    double sampleRate,
    int directPeakSample,
    double fdwCycles,
    juce::String& error)
{
    static const std::function<bool()> neverCancel = [] { return false; };
    return prepareStableCorrectionConditioningCancellable (
        measurementImpulse, sampleRate, directPeakSample, fdwCycles,
        error, neverCancel);
}

std::vector<float> prepareStableCorrectionConditioningCancellable (
    const std::vector<float>& measurementImpulse,
    double sampleRate,
    int directPeakSample,
    double fdwCycles,
    juce::String& error,
    const std::function<bool()>& shouldCancel)
{
    if (shouldCancel && shouldCancel())
    {
        error = "Correction preview cancelled.";
        return {};
    }
    if (measurementImpulse.empty() || ! containsOnlyFiniteSamples (measurementImpulse)
        || ! std::isfinite (sampleRate) || sampleRate <= 0.0
        || ! juce::isPositiveAndBelow (
            directPeakSample, (int) measurementImpulse.size())
        || ! std::isfinite (fdwCycles) || fdwCycles <= 0.0)
    {
        error = "Stable correction conditioning requires a finite impulse, "
                "valid sample rate, direct peak, and FDW cycle count.";
        return {};
    }

    auto conditioned = applyFdwToImpulseCancellable (
        measurementImpulse,
        sampleRate,
        directPeakSample,
        fdwCycles,
        shouldCancel);
    if (shouldCancel && shouldCancel())
    {
        error = "Correction preview cancelled.";
        return {};
    }
    if (conditioned.size() != measurementImpulse.size()
        || ! containsOnlyFiniteSamples (conditioned))
    {
        error = "Stable FDW conditioning produced an invalid impulse.";
        return {};
    }
    error.clear();
    return conditioned;
}

std::optional<double> estimateDefaultCorrectionTargetLevel (
    const std::vector<float>& measurementImpulse,
    double sampleRate,
    double correctionLowHz,
    double correctionHighHz,
    const MicrophoneCalibrationState* microphoneCalibration)
{
    if (measurementImpulse.empty() || ! containsOnlyFiniteSamples (measurementImpulse)
        || ! std::isfinite (sampleRate) || sampleRate <= 0.0
        || ! std::isfinite (correctionLowHz) || ! std::isfinite (correctionHighHz)
        || correctionLowHz <= 0.0 || correctionHighHz <= correctionLowHz
        || correctionHighHz > sampleRate * 0.5)
        return std::nullopt;

    const auto fftSize = nextPowerOfTwo (
        std::max (4096, (int) measurementImpulse.size() * 2));
    const xtc::spatial::FftPlanCache::Lease fftPlan (fftOrderForSize (fftSize));
    const auto& fft = fftPlan.fft();
    std::vector<std::complex<float>> timeDomain ((size_t) fftSize);
    std::vector<std::complex<float>> frequencyDomain ((size_t) fftSize);
    for (size_t sample = 0; sample < measurementImpulse.size(); ++sample)
        timeDomain[sample] = { measurementImpulse[sample], 0.0f };
    fft.perform (timeDomain.data(), frequencyDomain.data(), false);

    const auto binCount = (size_t) fftSize / 2 + 1;
    std::vector<double> frequencies (binCount);
    std::vector<double> magnitudesDb (binCount);
    for (size_t bin = 0; bin < binCount; ++bin)
    {
        frequencies[bin] = sampleRate * (double) bin / (double) fftSize;
        magnitudesDb[bin] = 20.0 * std::log10 (
            std::max (magnitudeFloor,
                      (double) std::abs (frequencyDomain[bin])))
            + (microphoneCalibration != nullptr
                   ? microphoneCalibration->effectiveFrequencyCorrectionDbAt (
                         frequencies[bin])
                   : 0.0);
    }
    const auto referenceLow = std::max (correctionLowHz, 100.0);
    const auto referenceHigh = std::min (correctionHighHz, 1000.0);
    const auto firstReference = (size_t) std::distance (
        frequencies.begin(), std::lower_bound (frequencies.begin(), frequencies.end(), referenceLow));
    const auto endReference = (size_t) std::distance (
        frequencies.begin(), std::upper_bound (frequencies.begin(), frequencies.end(), referenceHigh));
    const auto smoothed = applyFractionalOctaveSmoothingToTargetAxis (
        frequencies, magnitudesDb, frequencies,
        FractionalOctaveSmoothingMode::octave6, correctionLowHz,
        firstReference, endReference);
    std::vector<double> values;
    for (size_t bin = 1; bin < binCount; ++bin)
        if (frequencies[bin] >= referenceLow && frequencies[bin] <= referenceHigh
            && std::isfinite (smoothed[bin]))
            values.push_back (smoothed[bin]);
    if (values.empty())
        return std::nullopt;
    return median (std::move (values));
}

TechnicalCorrectionRecommendation recommendTechnicalCorrection (
    const std::vector<TechnicalCorrectionMeasurement>& measurements,
    const std::function<bool()>& shouldCancel,
    const MicrophoneCalibrationState* microphoneCalibration)
{
    TechnicalCorrectionRecommendation result;
    if (measurements.empty())
    {
        result.error = "Technical correction recommendation requires at least one measured response.";
        return result;
    }

    struct MeasuredMagnitude
    {
        const TechnicalCorrectionMeasurement* measurement = nullptr;
        double levelDb = 0.0;
        std::vector<double> frequenciesHz;
        std::vector<double> magnitudesDb;
    };
    std::vector<MeasuredMagnitude> responses;
    responses.reserve (measurements.size());
    auto haveSubwoofer = false;
    for (const auto& measurement : measurements)
    {
        if (shouldCancel && shouldCancel())
        {
            result.error = "Technical correction recommendation cancelled.";
            return result;
        }
        if (measurement.sampleRate != technicalCorrectionSampleRate
            || measurement.measurementImpulse.empty()
            || ! containsOnlyFiniteSamples (measurement.measurementImpulse))
        {
            result.error = "Technical correction recommendations require finite 48 kHz measurements.";
            return result;
        }
        const auto level = estimateDefaultCorrectionTargetLevel (
            measurement.measurementImpulse, measurement.sampleRate, 20.0, 200.0,
            microphoneCalibration);
        if (! level.has_value() || ! std::isfinite (*level))
        {
            result.error = "A response has no usable 20-200 Hz magnitude evidence.";
            return result;
        }
        const auto fftSize = nextPowerOfTwo (std::max (
            4096, (int) measurement.measurementImpulse.size() * 2));
        const xtc::spatial::FftPlanCache::Lease fftPlan (fftOrderForSize (fftSize));
        const auto& fft = fftPlan.fft();
        std::vector<std::complex<float>> timeDomain ((size_t) fftSize);
        std::vector<std::complex<float>> spectrum ((size_t) fftSize);
        for (size_t sample = 0; sample < measurement.measurementImpulse.size(); ++sample)
            timeDomain[sample] = { measurement.measurementImpulse[sample], 0.0f };
        fft.perform (timeDomain.data(), spectrum.data(), false);
        MeasuredMagnitude response;
        response.measurement = &measurement;
        response.levelDb = *level;
        response.frequenciesHz.resize ((size_t) fftSize / 2 + 1);
        response.magnitudesDb.resize ((size_t) fftSize / 2 + 1);
        for (size_t bin = 0; bin < response.frequenciesHz.size(); ++bin)
        {
            if ((bin & 255U) == 0U && shouldCancel && shouldCancel())
            {
                result.error = "Technical correction recommendation cancelled.";
                return result;
            }
            const auto frequency = technicalCorrectionSampleRate * (double) bin / (double) fftSize;
            response.frequenciesHz[bin] = frequency;
            response.magnitudesDb[bin] = 20.0 * std::log10 (std::max (
                magnitudeFloor, (double) std::abs (spectrum[bin])))
                + (microphoneCalibration != nullptr
                       ? microphoneCalibration->effectiveFrequencyCorrectionDbAt (frequency)
                       : 0.0);
        }
        // Candidate scoring uses one fixed 1/6-octave view of each response;
        // it never re-smooths per candidate frequency or LR order.
        response.magnitudesDb = applyFractionalOctaveSmoothingToTargetAxis (
            response.frequenciesHz, response.magnitudesDb, response.frequenciesHz,
            FractionalOctaveSmoothingMode::octave6, 20.0);
        responses.push_back (std::move (response));
        haveSubwoofer = haveSubwoofer || measurement.isSubwoofer;
    }

    std::vector<double> levels;
    for (const auto& response : responses)
        levels.push_back (response.levelDb);
    result.targetLevelDb = median (levels);
    result.correctionLowHz = 20.0;
    result.linkwitzRileyOrder = 4;
    result.crossoverFrequencyHz = 80.0;
    if (! haveSubwoofer)
    {
        result.valid = true;
        result.crossoverType = CrossoverType::off;
        result.reasoning = "No response is marked as subwoofer; recommend plain room correction with crossover Off. "
                           "This magnitude-only heuristic does not infer excess phase or group delay.";
        return result;
    }

    const std::array<double, 6> frequencies { 50.0, 63.0, 80.0, 100.0, 125.0, 160.0 };
    const std::array<int, 4> orders { 2, 4, 6, 8 };
    auto bestScore = std::numeric_limits<double>::infinity();
    for (const auto frequency : frequencies)
        for (const auto order : orders)
        {
            auto score = 0.35 * std::pow ((double) order - 4.0, 2.0);
            for (const auto& response : responses)
            {
                const auto branch = response.measurement->isSubwoofer
                    ? CrossoverType::lowPass : CrossoverType::highPass;
                for (const auto multiple : { 0.50, 0.70, 1.0, 1.40, 2.0 })
                {
                    const auto testFrequency = juce::jlimit (20.0, 200.0, frequency * multiple);
                    const auto bin = (size_t) std::distance (
                        response.frequenciesHz.begin(), std::lower_bound (
                            response.frequenciesHz.begin(), response.frequenciesHz.end(), testFrequency));
                    const auto index = std::min (bin, response.magnitudesDb.size() - 1);
                    const auto targetDb = technicalCorrectionTargetDb (
                        testFrequency, result.targetLevelDb, branch, frequency, order,
                        technicalCorrectionSampleRate);
                    const auto requiredDb = targetDb - response.magnitudesDb[index];
                    // Boost uses scarce excursion/headroom. Cuts are useful but
                    // deliberately cheaper, and strongly attenuated targets do not
                    // chase their remaining fine stop-band ripple.
                    const auto branchDb = targetDb - result.targetLevelDb;
                    const auto boost = std::max (0.0, requiredDb);
                    const auto cut = std::max (0.0, -requiredDb);
                    if (branchDb <= -18.0)
                        score += 0.08 * cut * cut;
                    else
                        score += boost * boost + 0.12 * cut * cut;
                    if (boost > 6.0)
                        score += 4.0 * std::pow (boost - 6.0, 2.0);
                }
            }
            // Prefer a lower crossover only when the measured headroom score is
            // otherwise comparable; it is not a hidden hard preference.
            score += 0.002 * frequency;
            if (score < bestScore)
            {
                bestScore = score;
                result.crossoverFrequencyHz = frequency;
                result.linkwitzRileyOrder = order;
            }
        }
    result.valid = std::isfinite (bestScore);
    result.crossoverType = result.valid ? CrossoverType::highPass : CrossoverType::off;
    if (! result.valid)
    {
        result.error = "No finite technical crossover candidate could be scored.";
        return result;
    }
    result.reasoning = "Magnitude/headroom score selected LR"
                     + juce::String (result.linkwitzRileyOrder) + " at "
                     + juce::String (result.crossoverFrequencyHz, 0)
                     + " Hz from bounded 50-160 Hz candidates; requires review before applying. "
                       "It does not infer excess phase or group delay from magnitude-only inputs.";
    return result;
}

bool prepareCorrectionInput (const MeasurementPath& path,
                             std::vector<float>& preparedImpulse,
                             juce::String& error)
{
    preparedImpulse = path.impulseSamples;
    if (preparedImpulse.empty())
    {
        error = "The selected measurement has no impulse response.";
        return false;
    }
    if (path.impulseWindow.type == ImpulseWindowType::off)
    {
        error.clear();
        return true;
    }

    if (path.acousticTiming.status == AcousticTimingStatus::referenceAligned)
    {
        error = juce::String::fromUTF8 ("직접음 시점을 모르는 SUB는 전체 응답이 필요합니다. IR 창을 끄세요.");
        preparedImpulse.clear();
        return false;
    }
    const auto directPeak = path.validatedDirectPeakSample;
    auto irStart = ImpulseIrStartEstimate {};
    if (path.impulseWindow.referenceMode == ImpulseReferenceMode::irStart)
    {
        irStart = findRewStyleIrStart (path.impulseSamples, directPeak, path.sampleRate);
        if (! irStart.reliable)
        {
            error = irStart.warning.isNotEmpty()
                ? irStart.warning
                : "The impulse start is not reliable enough for windowed filter design.";
            preparedImpulse.clear();
            return false;
        }
    }

    auto settings = path.impulseWindow;
    settings.referenceSample = resolveImpulseWindowReference (
        settings, irStart.sample, directPeak);
    const auto window = buildImpulseWindow (
        (int) path.impulseSamples.size(), path.sampleRate, settings);
    if (! window.isEnabled() || window.weights.size() != preparedImpulse.size())
    {
        error = juce::String::fromUTF8 ("IR 창의 기준과 길이를 확인하세요.");
        preparedImpulse.clear();
        return false;
    }

    for (size_t sample = 0; sample < preparedImpulse.size(); ++sample)
        preparedImpulse[sample] *= window.weights[sample];
    error.clear();
    return true;
}
} // namespace xtc::measurements
