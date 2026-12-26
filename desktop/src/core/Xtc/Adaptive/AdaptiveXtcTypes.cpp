#include "AdaptiveXtcTypes.h"

#include "Brir/BrirItdAlignment.h"
#include "Brir/BrirSanityCheck.h"
#include "Spatialization/FftPlanCache.h"

#include <algorithm>
#include <cmath>
#include <complex>

namespace xtc::adaptive
{
namespace
{
std::shared_ptr<BrirData> removeExcessCommonPreroll (const BrirData& measurement,
                                                        const Settings& settings,
                                                        int& removedSamples)
{
    removedSamples = 0;
    const auto rate = measurement.getSampleRate();
    const auto length = measurement.getNumSamples();
    if (! std::isfinite (rate) || rate <= 0.0 || length <= 0 || settings.filterLength <= 0)
        return {};

    // Without acquisition metadata only literal common digital silence can be
    // advanced. A peak-relative onset could discard a quiet valid earlier arrival.
    // Keep enough guard for the optional head-model fractional ITD correction.
    const auto guard = (int) std::min ((double) length, std::ceil (rate * 0.002));
    const auto horizon = std::max (guard, std::clamp (settings.designDelaySamples,
                                                   0, settings.filterLength - 1));
    const auto referenceAdvance = measurement.getValidatedDesignAdvanceSamples();
    if (referenceAdvance >= 0)
    {
        // A declared acquisition origin caps the advance. Never absorb ordinary
        // speaker propagation beyond it, even when the intervening samples are zero.
        if (referenceAdvance <= 0 || referenceAdvance + guard <= horizon || referenceAdvance >= length)
            return {};
        removedSamples = referenceAdvance;
    }
    auto firstSignal = length;
    for (int channel = 0; removedSamples == 0 && channel < 4; ++channel)
    {
        const auto& samples = measurement.getChannel ((ResponseChannel) channel);
        if (samples.size() != (size_t) length)
            return {};
        for (int sample = 0; sample < firstSignal; ++sample)
        {
            if (! std::isfinite (samples[(size_t) sample]))
                return {};
            if (samples[(size_t) sample] != 0.0f)
            {
                firstSignal = sample;
                break;
            }
        }
    }
    // Retain short/unpadded baselines and do not turn an all-silent BRIR into
    // a different input. The configured delay is already in processing samples;
    // the guard duration is converted at this BRIR's actual sample rate.
    if (removedSamples == 0 && (firstSignal <= horizon || firstSignal == length))
        return {};

    if (removedSamples == 0) removedSamples = firstSignal - guard;
    std::array<std::vector<float>, 4> channels;
    for (int channel = 0; channel < 4; ++channel)
    {
        const auto& samples = measurement.getChannel ((ResponseChannel) channel);
        channels[(size_t) channel].assign (samples.begin() + removedSamples, samples.end());
    }
    return BrirData::createFromChannels ("Measured BRIR (common design preroll removed)",
                                         rate, std::move (channels));
}

juce::String makeDesignSanitySummary (const BrirData& measurement)
{
    BrirSanityOptions options;
    options.expectedSamples = measurement.getNumSamples();
    options.expectedSampleRate = measurement.getSampleRate();

    const auto report = analyseBrirSanity (measurement, options);
    juce::String summary = "Design BRIR sanity: " + report.severityName();

    if (! report.messages.isEmpty())
        summary << " | " << report.messages[0];

    return summary;
}

std::vector<double> buildFrequencyAxis (double sampleRate, int fftSize)
{
    std::vector<double> frequencies ((size_t) (fftSize / 2 + 1));

    for (int bin = 0; bin <= fftSize / 2; ++bin)
        frequencies[(size_t) bin] = sampleRate * static_cast<double> (bin) / static_cast<double> (fftSize);

    return frequencies;
}

std::vector<std::complex<float>> fftMeasurementChannel (
    const std::vector<float>& signal,
    const juce::dsp::FFT& fft,
    int fftSize)
{
    std::vector<std::complex<float>> timeDomain ((size_t) fftSize);
    std::vector<std::complex<float>> frequencyDomain ((size_t) fftSize);
    for (size_t index = 0; index < signal.size() && index < timeDomain.size(); ++index)
        timeDomain[index] = { std::isfinite (signal[index]) ? signal[index] : 0.0f,
                              0.0f };
    fft.perform (timeDomain.data(), frequencyDomain.data(), false);
    return frequencyDomain;
}

std::vector<xtc::ComplexMatrix2x2> buildExactStaticSystemMatrices (
    const Design& design,
    double sampleRate,
    int fftSize)
{
    std::vector<xtc::ComplexMatrix2x2> matrices;
    if (design.context == nullptr
        || design.designMeasurement == nullptr
        || fftSize <= 0
        || std::abs (design.designMeasurement->getSampleRate()
                     - sampleRate) > 1.0e-6)
        return matrices;

    const auto fftOrder = (int) std::round (std::log2 ((double) fftSize));
    if ((1 << fftOrder) != fftSize)
        return matrices;

    const xtc::spatial::FftPlanCache::Lease fftPlan (fftOrder);
    const auto& fft = fftPlan.fft();
    const auto ll = fftMeasurementChannel (
        design.designMeasurement->getChannel (xtc::ResponseChannel::leftSpeakerToLeftEar),
        fft,
        fftSize);
    const auto lr = fftMeasurementChannel (
        design.designMeasurement->getChannel (xtc::ResponseChannel::leftSpeakerToRightEar),
        fft,
        fftSize);
    const auto rl = fftMeasurementChannel (
        design.designMeasurement->getChannel (xtc::ResponseChannel::rightSpeakerToLeftEar),
        fft,
        fftSize);
    const auto rr = fftMeasurementChannel (
        design.designMeasurement->getChannel (xtc::ResponseChannel::rightSpeakerToRightEar),
        fft,
        fftSize);
    const auto normalisation = design.context->getMeasurementNormalisationGain();

    matrices.resize ((size_t) (fftSize / 2 + 1));
    for (int bin = 0; bin <= fftSize / 2; ++bin)
    {
        matrices[(size_t) bin] = {
            (xtc::ComplexMatrix2x2::Complex) ll[(size_t) bin] * normalisation,
            (xtc::ComplexMatrix2x2::Complex) rl[(size_t) bin] * normalisation,
            (xtc::ComplexMatrix2x2::Complex) lr[(size_t) bin] * normalisation,
            (xtc::ComplexMatrix2x2::Complex) rr[(size_t) bin] * normalisation
        };
    }
    return matrices;
}

} // namespace

xtc::ComplexMatrix2x2 sampleSystemMatrix (const Design& design, double frequencyHz)
{
    if (design.context == nullptr)
        return {};

    return design.context->sampleTransferMatrix (frequencyHz);
}

std::shared_ptr<BrirData> buildDesignMeasurement (const BrirData& measurement, const Settings& settings, HeadModelItdReport* report)
{
    BrirConditioningOptions conditioning;
    conditioning.mode = settings.designConditioningMode;
    conditioning.fdwCycles = settings.designFdwCycles;
    conditioning.timeWindowMs = settings.designTimeWindowMs;

    juce::String sourceName;
    switch (settings.designConditioningMode)
    {
        case xtc::BrirConditioningMode::fdw:
            sourceName = "XTC Design BRIR (FDW)";
            break;

        case xtc::BrirConditioningMode::timeWindow:
            sourceName = "XTC Design BRIR (Time Window)";
            break;

        case xtc::BrirConditioningMode::original:
        default:
            sourceName = "XTC Design BRIR";
            break;
    }

    std::shared_ptr<BrirData> corrected;
    HeadModelItdReport correctionReport;
    if (settings.headModelItdCorrection)
    {
        if (settings.headModelItdReference != nullptr)
        {
            auto result = correctBrirItdToHeadModel (measurement, *settings.headModelItdReference);
            corrected = std::move (result.measurement);
            correctionReport = std::move (result.report);
        }
        else
            correctionReport.reason = settings.headModelItdUnavailableReason.isNotEmpty()
                ? settings.headModelItdUnavailableReason : "No validated head-model reference is available.";
        sourceName += correctionReport.applied ? " (head-model ITD corrected)" : " (head-model ITD skipped)";
    }
    if (report != nullptr) *report = correctionReport;
    auto conditioned = conditionMeasurementForDesign (corrected != nullptr ? *corrected : measurement,
                                                      conditioning,
                                                      sourceName);

    if (conditioned != nullptr && settings.averageLeftRightItdForDesign && ! settings.headModelItdCorrection)
        conditioned = createDesignBrirWithAveragedLeftRightItd (*conditioned, sourceName);

    return conditioned;
}

std::shared_ptr<Design> createDesign (const BrirData& measurement,
                                      const Settings& settings,
                                      StaticDesignSource staticDesignSource)
{
    auto design = std::make_shared<Design>();
    design->settings = settings;
    design->staticDesignSource = staticDesignSource;
    if (staticDesignSource != StaticDesignSource::personalizedMeasuredBrir)
    {
        design->settings.headModelItdCorrection = false;
        design->settings.headModelItdReference.reset();
    }
    // Measured plants can contain acquisition padding longer than the causal
    // finite-FIR delay budget. Rebase all four paths together before conditioning
    // and FFT truncation, never the original measurement or synthetic model guards.
    int removedPrerollSamples = 0;
    const auto rebased = staticDesignSource == StaticDesignSource::personalizedMeasuredBrir
        ? removeExcessCommonPreroll (measurement, design->settings, removedPrerollSamples)
        : nullptr;
    design->designMeasurement = buildDesignMeasurement (rebased != nullptr ? *rebased : measurement,
                                                       design->settings, &design->headModelItdReport);

    if (design->designMeasurement == nullptr)
        return design;

    design->context = xtc::design::XtcDesignContext::createFromBrir (*design->designMeasurement);
    if (design->context == nullptr)
        return design;

    design->frequenciesHz = buildFrequencyAxis (design->context->getSampleRate(), design->context->getFftSize());
    design->systemMatrices.reserve (design->frequenciesHz.size());

    for (const auto frequencyHz : design->frequenciesHz)
        design->systemMatrices.push_back (sampleSystemMatrix (*design, frequencyHz));

    design->summary = juce::String ("XTC design ready.\n")
                    + "Design BRIR: " + design->designMeasurement->describe()
                    + "\n" + makeDesignSanitySummary (*design->designMeasurement)
                    + "\nPlant source: "
                    + (staticDesignSource == StaticDesignSource::sharedDummySymmetric
                           ? "Shared Dummy Head (symmetry retained)."
                           : (staticDesignSource == StaticDesignSource::sharedGeometryAsymmetric
                              || staticDesignSource == StaticDesignSource::sharedGeometryBandLimited)
                               ? "Synthetic shared geometry (full asymmetric matrix retained)."
                               : "Personalized measured BRIR (full asymmetric matrix retained).")
                    + "\nSolver policy and common plant scale are recorded in the rendered Static FIR.";
    if (removedPrerollSamples > 0)
        design->summary << "\nDesign-only common preroll removed: "
                        << juce::String (removedPrerollSamples) << " samples ("
                        << juce::String (1000.0 * removedPrerollSamples / measurement.getSampleRate(), 3)
                        << " ms). All four path offsets and the complete remaining tail are retained. "
                        << (measurement.getValidatedDesignAdvanceSamples() >= 0
                                ? "Validated acquisition reference and measured noise-prefix checks."
                                : "Literal digital silence only.");
    if (design->settings.headModelItdCorrection)
        design->summary << "\n" << design->headModelItdReport.describe();
    return design;
}

StaticFrequencyData buildStaticFrequencyData (const Design& design, double sampleRate, int fftSize)
{
    StaticFrequencyData data;

    if (! design.isValid() || sampleRate <= 0.0 || fftSize <= 0)
        return data;

    data.frequenciesHz = buildFrequencyAxis (sampleRate, fftSize);
    data.systemMatrices.reserve (data.frequenciesHz.size());
    const auto exactSystemMatrices = buildExactStaticSystemMatrices (design,
                                                                     sampleRate,
                                                                     fftSize);

    for (size_t index = 0; index < data.frequenciesHz.size(); ++index)
    {
        const auto frequencyHz = data.frequenciesHz[index];
        const auto systemMatrix = exactSystemMatrices.size() == data.frequenciesHz.size()
            ? exactSystemMatrices[index]
            : sampleSystemMatrix (design, frequencyHz);
        data.systemMatrices.push_back (systemMatrix);
    }

    return data;
}
} // namespace xtc::adaptive
