#include "XtcAnalysis.h"

#include "Spatialization/FftPlanCache.h"
#include "Xtc/Evaluation/AnalysisDisplayPolicy.h"
#include "Xtc/Evaluation/CrossDirectMetric.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>

namespace xtc
{
namespace
{
constexpr double minimumPlotFrequencyHz = 20.0;
constexpr double ceilingGuideThickness = 1.6f;

using evaluation::crossOverDirectDb;

double toDb (double linear)
{
    return juce::Decibels::gainToDecibels ((float) std::max (adaptive::epsilon, linear), -180.0f);
}

std::vector<double> toDbValues (const std::vector<double>& values)
{
    std::vector<double> result;
    result.reserve (values.size());
    for (const auto value : values)
        result.push_back (toDb (value));
    return result;
}

std::vector<double> magnitudeDbFromComplexVector (const std::vector<adaptive::Complex>& values)
{
    std::vector<double> valuesDb;
    valuesDb.reserve (values.size());

    for (const auto value : values)
        valuesDb.push_back (toDb (std::abs (value)));

    return valuesDb;
}

std::vector<double> smoothSeries (const std::vector<double>& frequenciesHz,
                                  const std::vector<double>& valuesDb,
                                  AnalysisSmoothingMode smoothingMode)
{
    return applyFractionalOctaveSmoothingToTargetAxis (frequenciesHz,
                                                       valuesDb,
                                                       frequenciesHz,
                                                       smoothingMode,
                                                       minimumPlotFrequencyHz);
}

AnalysisSeries makeSeries (juce::String name,
                           juce::Colour colour,
                           const std::vector<double>& frequenciesHz,
                           std::vector<double> valuesDb,
                           AnalysisSmoothingMode smoothingMode,
                           bool defaultVisible = true,
                           AnalysisOutputSide outputSide = AnalysisOutputSide::both)
{
    juce::ignoreUnused (smoothingMode);
    AnalysisSeries series;
    series.name = std::move (name);
    series.colour = colour;
    series.frequenciesHz = frequenciesHz;
    series.rawValuesDb = valuesDb;
    series.valuesDb = std::move (valuesDb);
    series.defaultVisible = defaultVisible;
    series.outputSide = outputSide;
    return series;
}

AnalysisPlotData makePlot (juce::String title,
                           juce::String subtitle,
                           juce::Range<double> range,
                           bool lockSuggestedRange,
                           std::vector<AnalysisSeries> series,
                           std::vector<AnalysisGuideLine> guideLines = {})
{
    AnalysisPlotData plot;
    plot.title = std::move (title);
    plot.subtitle = std::move (subtitle);
    plot.suggestedRangeDb = range;
    plot.lockSuggestedRangeDb = lockSuggestedRange;
    plot.series = std::move (series);
    plot.guideLines = std::move (guideLines);
    return plot;
}

std::vector<double> matrixEntryMagnitudeDb (const std::vector<xtc::ComplexMatrix2x2>& matrices,
                                            int entryIndex)
{
    std::vector<double> valuesDb;
    valuesDb.reserve (matrices.size());

    for (const auto& matrix : matrices)
    {
        adaptive::Complex value;

        switch (entryIndex)
        {
            case 0: value = matrix.m00; break;
            case 1: value = matrix.m01; break;
            case 2: value = matrix.m10; break;
            case 3: value = matrix.m11; break;
            default: value = {}; break;
        }

        valuesDb.push_back (toDb (std::abs (value)));
    }

    return valuesDb;
}

double matrixSpectralNorm (const xtc::ComplexMatrix2x2& matrix)
{
    const auto scale = std::max ({ std::abs (matrix.m00),
                                   std::abs (matrix.m01),
                                   std::abs (matrix.m10),
                                   std::abs (matrix.m11) });
    if (! std::isfinite (scale) || scale <= 0.0)
        return 0.0;

    const auto m00 = matrix.m00 / scale;
    const auto m01 = matrix.m01 / scale;
    const auto m10 = matrix.m10 / scale;
    const auto m11 = matrix.m11 / scale;
    const auto a = std::norm (m00) + std::norm (m10);
    const auto d = std::norm (m01) + std::norm (m11);
    const auto b = std::conj (m00) * m01 + std::conj (m10) * m11;
    const auto lambdaMax = 0.5 * (a + d + std::hypot (a - d, 2.0 * std::abs (b)));
    return scale * std::sqrt (std::max (0.0, lambdaMax));
}

std::vector<double> matrixSpectralNormDb (
    const std::vector<xtc::ComplexMatrix2x2>& matrices)
{
    std::vector<double> valuesDb;
    valuesDb.reserve (matrices.size());
    for (const auto& matrix : matrices)
        valuesDb.push_back (toDb (matrixSpectralNorm (matrix)));
    return valuesDb;
}

juce::Range<double> computeSuggestedRange (const std::vector<double>& frequenciesHz,
                                           const std::vector<std::vector<double>>& allValuesDb,
                                           juce::Range<double> fallback)
{
    auto minDb = std::numeric_limits<double>::infinity();
    auto maxDb = -std::numeric_limits<double>::infinity();
    auto found = false;

    for (const auto& valuesDb : allValuesDb)
    {
        for (size_t index = 0; index < valuesDb.size() && index < frequenciesHz.size(); ++index)
        {
            if (frequenciesHz[index] < 100.0 || frequenciesHz[index] > 10000.0)
                continue;
            minDb = std::min (minDb, valuesDb[index]);
            maxDb = std::max (maxDb, valuesDb[index]);
            found = true;
        }
    }

    if (! found)
        return fallback;

    const auto span = std::max (6.0, maxDb - minDb);
    const auto padding = span / 6.0;
    return { minDb - padding, maxDb + padding };
}

juce::String canonicalModeName (AnalysisCanonicalMode mode)
{
    return mode == AnalysisCanonicalMode::inPhase ? "In-Phase" : "Out-of-Phase";
}

struct StaticFirAnalysis
{
    std::vector<double> frequenciesHz;
    std::vector<xtc::ComplexMatrix2x2> regularisedFilterMatrices;
    std::vector<xtc::ComplexMatrix2x2> performanceMatrices;
    std::vector<double> speakerLeftDb;
    std::vector<double> speakerRightDb;
};

struct SpeakerMetrics
{
    double inPhaseLeft = 0.0;
    double outPhaseLeft = 0.0;
    double peakLeft = 0.0;
    double inPhaseRight = 0.0;
    double outPhaseRight = 0.0;
    double peakRight = 0.0;
};

SpeakerMetrics computeSpeakerMetrics (const xtc::ComplexMatrix2x2& matrix)
{
    SpeakerMetrics metrics;
    metrics.inPhaseLeft = std::abs (matrix.m00 + matrix.m01);
    metrics.outPhaseLeft = std::abs (matrix.m00 - matrix.m01);
    metrics.peakLeft = std::max (metrics.inPhaseLeft, metrics.outPhaseLeft);
    metrics.inPhaseRight = std::abs (matrix.m10 + matrix.m11);
    metrics.outPhaseRight = std::abs (matrix.m10 - matrix.m11);
    metrics.peakRight = std::max (metrics.inPhaseRight, metrics.outPhaseRight);
    return metrics;
}

double selectSpeakerMetric (const SpeakerMetrics& metrics, AnalysisCanonicalMode mode, bool leftSide)
{
    if (leftSide)
        return mode == AnalysisCanonicalMode::inPhase ? metrics.inPhaseLeft : metrics.outPhaseLeft;

    return mode == AnalysisCanonicalMode::inPhase ? metrics.inPhaseRight : metrics.outPhaseRight;
}

std::vector<std::complex<float>> fftRealSignal (const std::vector<float>& signal,
                                                const juce::dsp::FFT& fft,
                                                int fftSize)
{
    std::vector<std::complex<float>> timeDomain ((size_t) fftSize);
    std::vector<std::complex<float>> frequencyDomain ((size_t) fftSize);

    for (size_t index = 0; index < signal.size() && index < timeDomain.size(); ++index)
        timeDomain[index] = { signal[index], 0.0f };

    fft.perform (timeDomain.data(), frequencyDomain.data(), false);
    return frequencyDomain;
}

std::vector<xtc::ComplexMatrix2x2> extractFilterMatricesFromImpulseResponses (const DesignedFilterSet& filters,
                                                                              const std::array<std::vector<float>, 4>& impulseResponses)
{
    std::vector<xtc::ComplexMatrix2x2> matrices;
    if (filters.fftSize <= 0)
        return matrices;

    const xtc::spatial::FftPlanCache::Lease fftPlan ((int) std::log2 ((double) filters.fftSize));
    const auto& fft = fftPlan.fft();
    const auto leftFromLeft = fftRealSignal (impulseResponses[(size_t) xtc::FilterPath::speakerLeftFromLeft], fft, filters.fftSize);
    const auto leftFromRight = fftRealSignal (impulseResponses[(size_t) xtc::FilterPath::speakerLeftFromRight], fft, filters.fftSize);
    const auto rightFromLeft = fftRealSignal (impulseResponses[(size_t) xtc::FilterPath::speakerRightFromLeft], fft, filters.fftSize);
    const auto rightFromRight = fftRealSignal (impulseResponses[(size_t) xtc::FilterPath::speakerRightFromRight], fft, filters.fftSize);

    matrices.reserve ((size_t) (filters.fftSize / 2 + 1));
    for (int bin = 0; bin <= filters.fftSize / 2; ++bin)
    {
        matrices.push_back ({
            (adaptive::Complex) leftFromLeft[(size_t) bin],
            (adaptive::Complex) leftFromRight[(size_t) bin],
            (adaptive::Complex) rightFromLeft[(size_t) bin],
            (adaptive::Complex) rightFromRight[(size_t) bin]
        });
    }

    return matrices;
}

bool hasCompleteImpulseMatrix (const std::array<std::vector<float>, 4>& impulses)
{
    return std::all_of (impulses.begin(),
                        impulses.end(),
                        [] (const auto& impulse) { return ! impulse.empty(); });
}

std::vector<double> buildFilterFrequencyAxis (const DesignedFilterSet& filters)
{
    const auto expectedBinCount = filters.fftSize > 0 ? (size_t) (filters.fftSize / 2 + 1) : 0u;
    if (filters.frequenciesHz.size() == expectedBinCount)
        return filters.frequenciesHz;

    std::vector<double> frequenciesHz (expectedBinCount);
    for (size_t bin = 0; bin < expectedBinCount; ++bin)
        frequenciesHz[bin] = filters.sampleRate * (double) bin / (double) filters.fftSize;
    return frequenciesHz;
}

StaticFirAnalysis buildStaticFirAnalysisFromRenderedMatrices (
    const adaptive::Design& design,
    const std::vector<double>& frequenciesHz,
    const std::vector<xtc::ComplexMatrix2x2>& filterMatrices,
    const std::vector<xtc::ComplexMatrix2x2>& exactSystemMatrices,
    AnalysisCanonicalMode mode)
{
    StaticFirAnalysis analysis;

    const auto usableBins = std::min (frequenciesHz.size(), filterMatrices.size());
    analysis.frequenciesHz.reserve (usableBins);
    analysis.regularisedFilterMatrices.reserve (usableBins);
    analysis.performanceMatrices.reserve (usableBins);
    analysis.speakerLeftDb.reserve (usableBins);
    analysis.speakerRightDb.reserve (usableBins);

    for (size_t index = 0; index < usableBins; ++index)
    {
        const auto frequencyHz = frequenciesHz[index];
        const auto& filterMatrix = filterMatrices[index];
        const auto metrics = computeSpeakerMetrics (filterMatrix);
        analysis.frequenciesHz.push_back (frequencyHz);
        analysis.regularisedFilterMatrices.push_back (filterMatrix);
        // The displayed R response must follow the BRIR selected in Analysis.
        // Reuse the rendered finite FIR and the same FFT-bin plant construction as
        // the renderer; complex interpolation would reintroduce common-delay error.
        const auto systemMatrix = index < exactSystemMatrices.size()
            ? exactSystemMatrices[index]
            : adaptive::sampleSystemMatrix (design, frequencyHz);
        analysis.performanceMatrices.push_back (systemMatrix * filterMatrix);
        analysis.speakerLeftDb.push_back (toDb (selectSpeakerMetric (metrics, mode, true)));
        analysis.speakerRightDb.push_back (toDb (selectSpeakerMetric (metrics, mode, false)));
    }

    return analysis;
}

std::vector<double> elementwiseMaximum (const std::vector<double>& left,
                                        const std::vector<double>& right)
{
    const auto size = std::min (left.size(), right.size());
    std::vector<double> result;
    result.reserve (size);
    for (size_t index = 0; index < size; ++index)
        result.push_back (std::max (left[index], right[index]));
    return result;
}

struct CrossDirectBandMean
{
    double leftDb = 0.0;
    double rightDb = 0.0;
    double meanDb = 0.0;
    bool valid = false;
};

CrossDirectBandMean meanCrossDirectInBand (const std::vector<double>& frequenciesHz,
                                           const std::vector<xtc::ComplexMatrix2x2>& matrices,
                                           double lowHz,
                                           double highHz)
{
    auto leftSum = 0.0;
    auto rightSum = 0.0;
    auto count = 0;
    const auto size = std::min (frequenciesHz.size(), matrices.size());

    for (size_t index = 0; index < size; ++index)
    {
        if (frequenciesHz[index] < lowHz || frequenciesHz[index] > highHz)
            continue;

        leftSum += crossOverDirectDb (matrices[index], true);
        rightSum += crossOverDirectDb (matrices[index], false);
        ++count;
    }

    if (count <= 0)
        return {};

    CrossDirectBandMean result;
    result.leftDb = leftSum / (double) count;
    result.rightDb = rightSum / (double) count;
    result.meanDb = 0.5 * (result.leftDb + result.rightDb);
    result.valid = true;
    return result;
}

// Shape comparison only: no coefficient, output trim or generator target is changed.
// One stereo offset preserves any left/right level imbalance in the residuals.
struct IpsilateralShapeError
{
    std::vector<double> frequenciesHz;
    std::array<std::vector<double>, 2> residualDb;
    std::array<double, 2> rmsDb {};
    double stereoRmsDb = 0.0, worstAbsoluteDb = 0.0, commonLevelDb = 0.0;
    size_t flooredSamples = 0;
    bool valid = false;
};

IpsilateralShapeError computeIpsilateralShapeError (
    const std::vector<double>& frequenciesHz,
    const std::vector<xtc::ComplexMatrix2x2>& plant,
    const std::vector<xtc::ComplexMatrix2x2>& installedResponse)
{
    IpsilateralShapeError result;
    if (frequenciesHz.size() != plant.size() || plant.size() != installedResponse.size()
        || frequenciesHz.empty() || frequenciesHz.front() > 20.0 || frequenciesHz.back() < 20000.0) return result;
    std::vector<size_t> bins;
    double maximumPlant = 0.0, maximumResponse = 0.0;
    for (size_t i = 0; i < frequenciesHz.size(); ++i)
    {
        const auto f = frequenciesHz[i];
        if (!std::isfinite(f) || f < 20.0 || f > 20000.0) continue;
        if (!result.frequenciesHz.empty() && f <= result.frequenciesHz.back()) return {};
        for (const auto magnitude : { std::abs(plant[i].m00), std::abs(plant[i].m11),
                                      std::abs(installedResponse[i].m00), std::abs(installedResponse[i].m11) })
            if (!std::isfinite(magnitude)) return {};
        maximumPlant = std::max({maximumPlant, std::abs(plant[i].m00), std::abs(plant[i].m11)});
        maximumResponse = std::max({maximumResponse, std::abs(installedResponse[i].m00), std::abs(installedResponse[i].m11)});
        bins.push_back(i);
        result.frequenciesHz.push_back(f);
    }
    if (bins.size() < 2 || maximumPlant <= 0.0 || maximumResponse <= 0.0) return {};

    // Relative numerical floors retain physical-scale and common-output-gain invariance.
    // Report floor usage; a silent plant/response above is unavailable, never perfect.
    const auto plantFloor = std::max(std::numeric_limits<double>::min(), maximumPlant * 1.0e-9);
    const auto responseFloor = std::max(std::numeric_limits<double>::min(), maximumResponse * 1.0e-9);
    std::vector<double> weights;
    weights.reserve(bins.size());
    double totalWeight = 0.0, weightedLevel = 0.0;
    for (size_t j = 0; j < bins.size(); ++j)
    {
        // Integrate in log frequency: every octave contributes equally, not every FFT bin.
        const auto f = result.frequenciesHz[j];
        const auto low = j == 0 ? 20.0 : std::sqrt(result.frequenciesHz[j - 1] * f);
        const auto high = j + 1 == bins.size() ? 20000.0 : std::sqrt(f * result.frequenciesHz[j + 1]);
        const auto weight = std::log(high / low);
        if (!std::isfinite(weight) || weight <= 0.0) return {};
        weights.push_back(weight);
        totalWeight += weight;
        const auto i = bins[j];
        const std::array<double, 2> original {std::abs(plant[i].m00), std::abs(plant[i].m11)};
        const std::array<double, 2> response {std::abs(installedResponse[i].m00), std::abs(installedResponse[i].m11)};
        for (size_t ear = 0; ear < 2; ++ear)
        {
            if (original[ear] < plantFloor || response[ear] < responseFloor) ++result.flooredSamples;
            const auto difference = 20.0 * (std::log10(std::max(responseFloor, response[ear]))
                                             - std::log10(std::max(plantFloor, original[ear])));
            result.residualDb[ear].push_back(difference);
            weightedLevel += weight * difference;
        }
    }
    result.commonLevelDb = weightedLevel / (2.0 * totalWeight);
    for (size_t ear = 0; ear < 2; ++ear)
    {
        double weightedSquaredError = 0.0;
        for (size_t j = 0; j < bins.size(); ++j)
        {
            auto& error = result.residualDb[ear][j];
            error -= result.commonLevelDb;
            weightedSquaredError += weights[j] * error * error;
            result.worstAbsoluteDb = std::max(result.worstAbsoluteDb, std::abs(error));
        }
        result.rmsDb[ear] = std::sqrt(weightedSquaredError / totalWeight);
    }
    result.stereoRmsDb = std::hypot(result.rmsDb[0], result.rmsDb[1]) / std::sqrt(2.0);
    result.valid = true;
    return result;
}

juce::String formatCrossDirectBandMean (const CrossDirectBandMean& mean)
{
    if (! mean.valid)
        return "n/a";

    return juce::String (mean.meanDb, 1)
         + " dB (L/R "
         + juce::String (mean.leftDb, 1)
         + "/"
         + juce::String (mean.rightDb, 1)
         + ")";
}

} // namespace

void XtcAnalysis::shareResponseRange (AnalysisPlotData& original, AnalysisPlotData& estimate)
{
    auto low = std::numeric_limits<double>::infinity();
    auto high = -low;
    const auto scan = [&] (double lowerHz, double upperHz)
    {
        for (const auto* plot : { &original, &estimate })
            for (const auto& series : plot->series)
                for (size_t i = 0; i < std::min (series.frequenciesHz.size(), series.valuesDb.size()); ++i)
                {
                    const auto hz = series.frequenciesHz[i], db = series.valuesDb[i];
                    if (hz >= lowerHz && hz <= upperHz && std::isfinite (db))
                    {
                        low = std::min (low, db);
                        high = std::max (high, db);
                    }
                }
    };
    scan (100.0, 10000.0);
    if (low > high) scan (minimumPlotFrequencyHz, 20000.0);
    if (low > high) return;
    low = std::max (low, high - 100.0);
    const auto padding = std::max (6.0, high - low) / 6.0;
    original.suggestedRangeDb = estimate.suggestedRangeDb = { low - padding, high + padding };
    original.lockSuggestedRangeDb = estimate.lockSuggestedRangeDb = true;
}

AnalysisResult XtcAnalysis::analyse (const BrirData&,
                                     const adaptive::Design& design,
                                     const DesignedFilterSet* staticFiltersOverride,
                                     AnalysisStaticMode staticMode,
                                     AnalysisCanonicalMode canonicalMode,
                                     AnalysisSmoothingMode smoothingMode)
{
    AnalysisResult result;
    juce::ignoreUnused (staticMode);

    if (! design.isValid())
    {
        result.status = "Load a BRIR and generate XTC to populate the plots.";
        return result;
    }

    const auto frequenciesHz = design.frequenciesHz;

    if (staticFiltersOverride == nullptr
        || ! staticFiltersOverride->isValid()
        || staticFiltersOverride->fftSize <= 0)
    {
        result.status = "Generate and apply a Static FIR to populate the analysis plots.";
        return result;
    }

    const DesignedFilterSet* staticFilters = staticFiltersOverride;
    const auto isFdrp = generation::isFdrp (staticFilters->effectiveGenerator);
    std::vector<double> publicStaticAnalysisFrequenciesHz;
    std::vector<xtc::ComplexMatrix2x2> publicStaticAnalysisFilterMatrices;
    std::vector<xtc::ComplexMatrix2x2> publicStaticAnalysisSystemMatrices;

    const std::array<std::vector<float>, 4>* analysisImpulses = nullptr;
    if (hasCompleteImpulseMatrix (staticFilters->impulseResponses))
        analysisImpulses = &staticFilters->impulseResponses;
    else if (hasCompleteImpulseMatrix (staticFilters->analysisImpulseResponses))
        analysisImpulses = &staticFilters->analysisImpulseResponses;
    else if (hasCompleteImpulseMatrix (staticFilters->rawSolverImpulseResponses))
        analysisImpulses = &staticFilters->rawSolverImpulseResponses;

    if (analysisImpulses == nullptr)
    {
        result.status = "The applied Static FIR has no complete analysis impulse matrix.";
        return result;
    }

    // Extract the finite FIR spectrum once and evaluate it against the
    // measurement-derived plant selected for this analysis.
    publicStaticAnalysisFrequenciesHz = buildFilterFrequencyAxis (*staticFilters);
    publicStaticAnalysisFilterMatrices =
        extractFilterMatricesFromImpulseResponses (*staticFilters, *analysisImpulses);
    const auto staticFirPlantData = adaptive::buildStaticFrequencyData (
        design, staticFilters->sampleRate, staticFilters->fftSize);
    if (staticFirPlantData.frequenciesHz.size() == publicStaticAnalysisFrequenciesHz.size()
        && staticFirPlantData.systemMatrices.size() == publicStaticAnalysisFrequenciesHz.size())
    {
        publicStaticAnalysisSystemMatrices = staticFirPlantData.systemMatrices;
    }
    else
    {
        publicStaticAnalysisSystemMatrices.reserve (publicStaticAnalysisFrequenciesHz.size());
        for (const auto frequencyHz : publicStaticAnalysisFrequenciesHz)
            publicStaticAnalysisSystemMatrices.push_back (adaptive::sampleSystemMatrix (design, frequencyHz));
    }
    if (std::isfinite (staticFilters->outputTrimLinear)
        && std::abs (staticFilters->outputTrimLinear - 1.0) > 1.0e-12)
    {
        for (auto& matrix : publicStaticAnalysisFilterMatrices)
            matrix = matrix * staticFilters->outputTrimLinear;
    }

    const auto referenceAnalysis = buildStaticFirAnalysisFromRenderedMatrices (
        design, publicStaticAnalysisFrequenciesHz, publicStaticAnalysisFilterMatrices,
        publicStaticAnalysisSystemMatrices, canonicalMode);
    const auto referenceAnalysisInPhase = buildStaticFirAnalysisFromRenderedMatrices (
        design, publicStaticAnalysisFrequenciesHz, publicStaticAnalysisFilterMatrices,
        publicStaticAnalysisSystemMatrices, AnalysisCanonicalMode::inPhase);
    const auto referenceAnalysisOutOfPhase = buildStaticFirAnalysisFromRenderedMatrices (
        design, publicStaticAnalysisFrequenciesHz, publicStaticAnalysisFilterMatrices,
        publicStaticAnalysisSystemMatrices, AnalysisCanonicalMode::outOfPhase);
    const auto& referencePerformanceMatrices = referenceAnalysis.performanceMatrices;
    const auto& referenceFrequenciesHz = referenceAnalysis.frequenciesHz;
    const auto& referenceInPhaseFrequenciesHz = referenceAnalysisInPhase.frequenciesHz;
    const auto& referenceOutOfPhaseFrequenciesHz = referenceAnalysisOutOfPhase.frequenciesHz;

    std::vector<AnalysisPlotData> plots;
    plots.reserve (9);
    result.status = "Design BRIR: " + design.designMeasurement->describe()
                  + "\nMode: Static"
                  + "\nGenerator: " + generation::name (staticFilters->effectiveGenerator)
                  + " (requested " + generation::name (staticFilters->generatorSettings.kind) + ")"
                  + "\nEstimate = C * H using the applied finite FIR.";
    if (staticFilters->generatorDiagnosticsJson.isNotEmpty())
        result.status << "\nGenerator diagnostics: " << staticFilters->generatorDiagnosticsJson;
    if (staticFilters->summary.isNotEmpty())
        result.status << "\n" << staticFilters->summary;

    const auto& filterMatricesForDisplay = publicStaticAnalysisFilterMatrices;

    const auto originalLlDb = matrixEntryMagnitudeDb (design.systemMatrices, 0);
    const auto originalLrDb = matrixEntryMagnitudeDb (design.systemMatrices, 1);
    const auto originalRlDb = matrixEntryMagnitudeDb (design.systemMatrices, 2);
    const auto originalRrDb = matrixEntryMagnitudeDb (design.systemMatrices, 3);
    const auto estimateLlDb = matrixEntryMagnitudeDb (referencePerformanceMatrices, 0);
    const auto estimateLrDb = matrixEntryMagnitudeDb (referencePerformanceMatrices, 1);
    const auto estimateRlDb = matrixEntryMagnitudeDb (referencePerformanceMatrices, 2);
    const auto estimateRrDb = matrixEntryMagnitudeDb (referencePerformanceMatrices, 3);
    const juce::Range<double> originalResponseRange { -80.0, 20.0 };
    const auto referenceSiLDisplayDb = smoothSeries (referenceInPhaseFrequenciesHz, referenceAnalysisInPhase.speakerLeftDb, smoothingMode);
    const auto referenceSiRDisplayDb = smoothSeries (referenceInPhaseFrequenciesHz, referenceAnalysisInPhase.speakerRightDb, smoothingMode);
    const auto referenceSoLDisplayDb = smoothSeries (referenceOutOfPhaseFrequenciesHz, referenceAnalysisOutOfPhase.speakerLeftDb, smoothingMode);
    const auto referenceSoRDisplayDb = smoothSeries (referenceOutOfPhaseFrequenciesHz, referenceAnalysisOutOfPhase.speakerRightDb, smoothingMode);
    const auto referenceSHatLeftDb = elementwiseMaximum (referenceAnalysisInPhase.speakerLeftDb,
                                                         referenceAnalysisOutOfPhase.speakerLeftDb);
    const auto referenceSHatRightDb = elementwiseMaximum (referenceAnalysisInPhase.speakerRightDb,
                                                          referenceAnalysisOutOfPhase.speakerRightDb);
    const auto referenceSHatLeftDisplayDb = smoothSeries (referenceFrequenciesHz, referenceSHatLeftDb, smoothingMode);
    const auto referenceSHatRightDisplayDb = smoothSeries (referenceFrequenciesHz, referenceSHatRightDb, smoothingMode);
    const auto referenceSpectralNormDb = matrixSpectralNormDb (filterMatricesForDisplay);
    const auto referenceSpectralNormDisplayDb = smoothSeries (referenceFrequenciesHz, referenceSpectralNormDb, smoothingMode);
    const auto perfectSpectralNormDb = toDbValues (
        staticFilters->publicStaticPerfectSpectralNormPerBin);
    const auto analyticalSpectralNormDb = toDbValues (
        staticFilters->publicStaticAnalyticalSpectralNormPerBin);
    const auto perfectSpectralNormDisplayDb = smoothSeries (
        staticFilters->frequenciesHz, perfectSpectralNormDb, smoothingMode);
    const auto analyticalSpectralNormDisplayDb = smoothSeries (
        staticFilters->frequenciesHz, analyticalSpectralNormDb, smoothingMode);

    constexpr double diagnosticLowHz = 2000.0;
    constexpr double diagnosticHighHz = 7000.0;
    const auto originalXd = meanCrossDirectInBand (frequenciesHz, design.systemMatrices,
                                                   diagnosticLowHz, diagnosticHighHz);
    const auto rawEstimateXd = meanCrossDirectInBand (referenceFrequenciesHz,
                                                      referencePerformanceMatrices,
                                                      diagnosticLowHz, diagnosticHighHz);
    result.status << "\n2-7 kHz X/D diagnostic: original "
                  << formatCrossDirectBandMean (originalXd)
                  << ", FIR estimate "
                  << formatCrossDirectBandMean (rawEstimateXd);

    result.status << ".";

    const auto speakerRowRange = computeSuggestedRange (
        referenceInPhaseFrequenciesHz,
        { referenceSiLDisplayDb,
          referenceSiRDisplayDb,
          referenceSoLDisplayDb,
          referenceSoRDisplayDb,
          referenceSHatLeftDisplayDb,
          referenceSHatRightDisplayDb },
        { -80.0, 12.0 });
    const auto maximumColorationRange = computeSuggestedRange (
        staticFilters->frequenciesHz,
        { referenceSpectralNormDisplayDb,
          perfectSpectralNormDisplayDb,
          analyticalSpectralNormDisplayDb },
        { -80.0, 12.0 });

    plots.push_back (makePlot ("Original response",
                               "Static BRIR-derived original response magnitude. Suffixes use source-to-destination order.",
                               originalResponseRange,
                               true,
                               {
                                   makeSeries ("C_LL", analysis_display::leftPrimaryColour(), frequenciesHz, originalLlDb, smoothingMode, true, AnalysisOutputSide::left),
                                   makeSeries ("C_LR", analysis_display::leftSecondaryColour(), frequenciesHz, originalRlDb, smoothingMode, true, AnalysisOutputSide::right),
                                   makeSeries ("C_RR", analysis_display::rightPrimaryColour(), frequenciesHz, originalRrDb, smoothingMode, true, AnalysisOutputSide::right),
                                   makeSeries ("C_RL", analysis_display::rightSecondaryColour(), frequenciesHz, originalLrDb, smoothingMode, true, AnalysisOutputSide::left)
                               }));

    plots.push_back (makePlot ("Estimate response",
                               "Estimated response R = C * H0 using the applied finite FIR. Suffixes use input-to-ear order.",
                               originalResponseRange,
                               true,
                               {
                                       makeSeries ("R_LL", analysis_display::leftPrimaryColour(), referenceFrequenciesHz, estimateLlDb, smoothingMode, true, AnalysisOutputSide::left),
                                       makeSeries ("R_LR", analysis_display::leftSecondaryColour(), referenceFrequenciesHz, estimateRlDb, smoothingMode, true, AnalysisOutputSide::right),
                                       makeSeries ("R_RR", analysis_display::rightPrimaryColour(), referenceFrequenciesHz, estimateRrDb, smoothingMode, true, AnalysisOutputSide::right),
                                       makeSeries ("R_RL", analysis_display::rightSecondaryColour(), referenceFrequenciesHz, estimateLrDb, smoothingMode, true, AnalysisOutputSide::left)
                               }));

    shareResponseRange (plots[0], plots[1]);

    const auto ipsilateralError = computeIpsilateralShapeError (
        referenceFrequenciesHz, publicStaticAnalysisSystemMatrices, referencePerformanceMatrices);
    if (ipsilateralError.valid)
    {
        const auto range = std::max(6.0, std::ceil(ipsilateralError.worstAbsoluteDb + 1.0));
        auto subtitle = juce::String("Actual C*H versus original C, after one common stereo level alignment for display only. Zero means unchanged shape; left/right level imbalance remains. This comparison is not the FDRP optimizer target.");
        if (ipsilateralError.flooredSamples != 0)
            subtitle << " Numerical floor used at " << (int)ipsilateralError.flooredSamples << " ear-frequency samples; see summary.";
        plots.push_back(makePlot("Ipsilateral Response Error", subtitle, {-range, range}, true,
            {
                makeSeries("Shape error L", analysis_display::leftPrimaryColour(), ipsilateralError.frequenciesHz,
                           ipsilateralError.residualDb[0], smoothingMode, true, AnalysisOutputSide::left),
                makeSeries("Shape error R", analysis_display::rightPrimaryColour(), ipsilateralError.frequenciesHz,
                           ipsilateralError.residualDb[1], smoothingMode, true, AnalysisOutputSide::right)
            }, {{ "Original shape", juce::Colour(0xff6f7f7b), 0.0, 1.0f }}));
        result.status << "\nIpsilateral shape error (20 Hz-20 kHz, equal-octave weights, unsmoothed): RMS "
                      << juce::String(ipsilateralError.stereoRmsDb, 2) << " dB; L/R "
                      << juce::String(ipsilateralError.rmsDb[0], 2) << "/" << juce::String(ipsilateralError.rmsDb[1], 2)
                      << " dB; worst |error| " << juce::String(ipsilateralError.worstAbsoluteDb, 2) << " dB."
                      << " Common C*H/C level difference " << juce::String(ipsilateralError.commonLevelDb, 2)
                      << " dB removed only from this shape comparison; playback gain is unchanged.";
        if (ipsilateralError.flooredSamples != 0)
            result.status << " Numerical floor: -180 dB relative to each stereo spectrum's band maximum, used at "
                          << (int)ipsilateralError.flooredSamples << " ear-frequency samples (deep nulls are floor-limited).";
    }
    else
        result.status << "\nIpsilateral shape error unavailable: missing, silent or non-finite direct response in the 20 Hz-20 kHz analysis band.";

    plots.push_back (makePlot ("Cross/Direct Ratio",
                               "cross/direct dB. Lower means the crosstalk path is smaller. The Static FIR chain is shown without an M/S pre-correction overlay.",
                               { -40.0, 6.0 },
                               false,
                               {
                                       makeSeries ("Original_L", analysis_display::leftPrimaryColour(), frequenciesHz, crossOverDirectDb (design.systemMatrices, true), smoothingMode, true, AnalysisOutputSide::left),
                                       makeSeries ("Estimate_L", analysis_display::leftSecondaryColour(), referenceFrequenciesHz, crossOverDirectDb (referencePerformanceMatrices, true), smoothingMode, true, AnalysisOutputSide::left),
                                       makeSeries ("Original_R", analysis_display::rightPrimaryColour(), frequenciesHz, crossOverDirectDb (design.systemMatrices, false), smoothingMode, true, AnalysisOutputSide::right),
                                       makeSeries ("Estimate_R", analysis_display::rightSecondaryColour(), referenceFrequenciesHz, crossOverDirectDb (referencePerformanceMatrices, false), smoothingMode, true, AnalysisOutputSide::right)
                               }));

    if (isFdrp && ! staticFilters->frequenciesHz.empty()
        && (! staticFilters->publicStaticRawSolveBetaLeftPerBin.empty()
            || ! staticFilters->publicStaticRawSolveBetaRightPerBin.empty()
            || ! staticFilters->publicStaticRawSolveAbsoluteRegularisationPerBin.empty()))
    {
        const auto& fallbackBeta = staticFilters->publicStaticRawSolveAbsoluteRegularisationPerBin;
        const auto& betaLeft = staticFilters->publicStaticRawSolveBetaLeftPerBin.empty()
            ? fallbackBeta
            : staticFilters->publicStaticRawSolveBetaLeftPerBin;
        const auto& betaRight = staticFilters->publicStaticRawSolveBetaRightPerBin.empty()
            ? fallbackBeta
            : staticFilters->publicStaticRawSolveBetaRightPerBin;
        const auto toBetaDb = [] (const std::vector<double>& betaValues)
        {
            std::vector<double> valuesDb;
            valuesDb.reserve (betaValues.size());
            for (const auto beta : betaValues)
            {
                const auto nonNegativeBeta = std::max (0.0,
                                                       std::isfinite (beta) ? beta : 0.0);
                valuesDb.push_back (10.0 * std::log10 (std::max (1.0e-24,
                                                                 nonNegativeBeta)));
            }
            return valuesDb;
        };
        auto betaLeftDb = toBetaDb (betaLeft);
        auto betaRightDb = toBetaDb (betaRight);

        if (! betaLeftDb.empty() || ! betaRightDb.empty())
        {
            plots.push_back (makePlot ("Static Solver Regularization",
                                       staticFilters->publicStaticPhysicalPlant
                                           ? "Scalar Tikhonov beta(f) in (aC)^H(aC)+beta I, shown as 10*log10(beta). Both ears use the same beta, including asymmetric BRIRs. Zero floor; -240 dB denotes beta=0. This is not acoustic level."
                                           : "Tikhonov beta(w), shown as 10*log10(beta) because beta is added to Cbar^H Cbar. Shared/common symmetric mode uses one scalar beta, so Beta_L and Beta_R coincide. A measured asymmetric BRIR uses speaker-energy-weighted diagonal beta_L/beta_R and the curves may differ. Minimum beta may deliberately replace the paper's beta=0 P bands. This is not acoustic level.",
                                       { -120.0, 20.0 },
                                       true,
                                       {
                                           makeSeries ("Beta_L", analysis_display::leftPrimaryColour(), staticFilters->frequenciesHz, std::move (betaLeftDb), smoothingMode, true, AnalysisOutputSide::left),
                                           makeSeries ("Beta_R", analysis_display::rightPrimaryColour(), staticFilters->frequenciesHz, std::move (betaRightDb), smoothingMode, true, AnalysisOutputSide::right)
                                       }));
        }
    }

    if (! isFdrp && ! staticFilters->generatorRegularizationPerBin.empty()
        && staticFilters->generatorRegularizationPerBin.size() == staticFilters->frequenciesHz.size())
    {
        std::vector<double> penaltyDb;
        penaltyDb.reserve (staticFilters->generatorRegularizationPerBin.size());
        for (const auto penalty : staticFilters->generatorRegularizationPerBin)
            penaltyDb.push_back (10.0 * std::log10 (std::max (1.0e-24, std::isfinite (penalty) ? penalty : 0.0)));
        plots.push_back (makePlot ("Generator Regularization",
            "Design penalty in plant-power units (10 log10); not acoustic level or a Gamma ceiling. Matrix penalties are summarized by their mean diagonal.",
            { -120.0, 20.0 }, false,
            { makeSeries ("Penalty", analysis_display::leftPrimaryColour(), staticFilters->frequenciesHz,
                          std::move (penaltyDb), AnalysisSmoothingMode::off) }));
    }

    plots.push_back (makePlot ("Raw Filter H",
                               "Actual finite-length Static FIR sent to the convolver. Suffixes use input-to-speaker order.",
                               { -30.0, 12.0 },
                               true,
                               {
                                   makeSeries ("H_LL", analysis_display::leftPrimaryColour(), referenceFrequenciesHz, matrixEntryMagnitudeDb (filterMatricesForDisplay, 0), smoothingMode, true, AnalysisOutputSide::left),
                                   makeSeries ("H_LR", analysis_display::leftSecondaryColour(), referenceFrequenciesHz, matrixEntryMagnitudeDb (filterMatricesForDisplay, 2), smoothingMode, true, AnalysisOutputSide::right),
                                   makeSeries ("H_RR", analysis_display::rightPrimaryColour(), referenceFrequenciesHz, matrixEntryMagnitudeDb (filterMatricesForDisplay, 3), smoothingMode, true, AnalysisOutputSide::right),
                                   makeSeries ("H_RL", analysis_display::rightSecondaryColour(), referenceFrequenciesHz, matrixEntryMagnitudeDb (filterMatricesForDisplay, 1), smoothingMode, true, AnalysisOutputSide::left)
                               }));

    const auto inverseLabel = staticFilters->publicStaticPhysicalPlant
        ? "Perfect inverse ||(aC)^-1||2" : "Perfect inverse ||Cbar^-1||2";
    std::vector<AnalysisSeries> maximumColorationSeries;
    const auto hasGammaScan = ! staticFilters->publicStaticGammaScanFrequenciesHz.empty()
        && staticFilters->publicStaticGammaScanFrequenciesHz.size() == staticFilters->publicStaticGammaScanPerfectNorms.size();
    if (isFdrp && hasGammaScan)
    {
        maximumColorationSeries.push_back (makeSeries (inverseLabel,
            juce::Colour (0xff7b879c), staticFilters->publicStaticGammaScanFrequenciesHz,
            toDbValues (staticFilters->publicStaticGammaScanPerfectNorms), AnalysisSmoothingMode::off, true));
    }
    else if (isFdrp && perfectSpectralNormDb.size() == staticFilters->frequenciesHz.size())
    {
        maximumColorationSeries.push_back (makeSeries (inverseLabel,
                                                       juce::Colour (0xff7b879c),
                                                       staticFilters->frequenciesHz,
                                                       perfectSpectralNormDb,
                                                       smoothingMode,
                                                       false));
    }
    if (isFdrp && analyticalSpectralNormDb.size() == staticFilters->frequenciesHz.size())
    {
        maximumColorationSeries.push_back (makeSeries ("Solver ||H_beta||2",
                                                       juce::Colour (0xffe76f51),
                                                       staticFilters->frequenciesHz,
                                                       analyticalSpectralNormDb,
                                                       smoothingMode));
    }
    maximumColorationSeries.push_back (makeSeries ("Installed FIR ||H_FIR||2",
                                                   juce::Colour (0xff1d3557),
                                                   referenceFrequenciesHz,
                                                   referenceSpectralNormDb,
                                                   smoothingMode));

    std::vector<AnalysisGuideLine> maximumColorationGuides;
    std::vector<AnalysisGuideLine> speakerRowGuides;
    if (isFdrp && staticFilters->publicStaticSpeakerEnvelopeCeilingLinear > 0.0)
    {
        const auto gammaCeilingDb = toDb (staticFilters->publicStaticSpeakerEnvelopeCeilingLinear);
        maximumColorationGuides.push_back ({ "Gamma ceiling",
                                             juce::Colour (0xffb23a48),
                                             gammaCeilingDb,
                                             ceilingGuideThickness });
        speakerRowGuides.push_back ({ "Gamma + 3.01 dB row bound",
                                      juce::Colour (0xff6f7f7b),
                                      gammaCeilingDb + toDb (std::sqrt (2.0)),
                                      ceilingGuideThickness });
    }

    plots.push_back (makePlot (isFdrp ? "Maximum Coloration" : "Filter Gain",
                               ! isFdrp ? juce::String ("Actual installed FIR worst-case stereo gain. This generator does not impose a flat filter envelope or a Gamma ceiling. Includes the common low-pass and stored output trim.")
                               : staticFilters->publicStaticLowPassPassbandHz > 0.0
                                   ? juce::String ("Gamma ") + juce::String (toDb (staticFilters->publicStaticSpeakerEnvelopeCeilingLinear), 2)
                                       + " dB; limiting sample " + juce::String (staticFilters->publicStaticGammaLimitingFrequencyHz, 2)
                                       + " Hz (20 Hz-20 kHz). "
                                       + (hasGammaScan ? "Raw selection-grid inverse; narrow minima are not smoothed."
                                                       : "Saved coarse inverse; regenerate to resolve narrow minima.")
                                       + " FIR includes the common 20 kHz low-pass."
                                       + (staticFilters->publicStaticPhysicalPlant
                                           ? " Physical C; common a=" + juce::String (staticFilters->publicStaticPhysicalPlantScale, 6)
                                               + ". Gamma is filter gain, not a flat ear-response guarantee."
                                           : " Legacy direct-path row normalisation.")
                                   : "Worst-case stereo gain. Solver and Installed FIR must stay at or below Gamma; FIR projection may lower Installed. Perfect inverse is an unregularized reference and may exceed Gamma.",
                               maximumColorationRange,
                               true,
                               std::move (maximumColorationSeries),
                               std::move (maximumColorationGuides)));

    plots.push_back (makePlot ("Speaker Row Diagnostics",
                               isFdrp ? "Installed FIR speaker-row gain for unnormalized in-phase [L+R] and out-of-phase [L-R] inputs. This is not the Gamma norm; the derived bound is Gamma + 3.01 dB."
                                      : "Actual installed FIR speaker gain for unnormalized in-phase [L+R] and out-of-phase [L-R] inputs. No Gamma or flat-envelope guarantee applies.",
                               speakerRowRange,
                               true,
                               {
                                   makeSeries ("In-phase S_i,L", analysis_display::leftPrimaryColour(), referenceInPhaseFrequenciesHz, referenceAnalysisInPhase.speakerLeftDb, smoothingMode, false, AnalysisOutputSide::left),
                                   makeSeries ("Out-of-phase S_o,L", analysis_display::leftSecondaryColour(), referenceOutOfPhaseFrequenciesHz, referenceAnalysisOutOfPhase.speakerLeftDb, smoothingMode, false, AnalysisOutputSide::left),
                                   makeSeries ("In-phase S_i,R", analysis_display::rightPrimaryColour(), referenceInPhaseFrequenciesHz, referenceAnalysisInPhase.speakerRightDb, smoothingMode, false, AnalysisOutputSide::right),
                                   makeSeries ("Out-of-phase S_o,R", analysis_display::rightSecondaryColour(), referenceOutOfPhaseFrequenciesHz, referenceAnalysisOutOfPhase.speakerRightDb, smoothingMode, false, AnalysisOutputSide::right),
                                   makeSeries ("Envelope S_hat,L", analysis_display::leftEnvelopeColour(), referenceFrequenciesHz, referenceSHatLeftDb, smoothingMode, true, AnalysisOutputSide::left),
                                   makeSeries ("Envelope S_hat,R", analysis_display::rightEnvelopeColour(), referenceFrequenciesHz, referenceSHatRightDb, smoothingMode, true, AnalysisOutputSide::right)
                               },
                               std::move (speakerRowGuides)));

    auto maximumGainDb = -std::numeric_limits<double>::infinity();
    for (size_t i = 0; i < referenceFrequenciesHz.size() && i < referenceSpectralNormDb.size(); ++i)
        if (referenceFrequenciesHz[i] >= 20.0 && referenceFrequenciesHz[i] <= 20000.0
            && std::isfinite (referenceSpectralNormDb[i]))
            maximumGainDb = std::max (maximumGainDb, referenceSpectralNormDb[i]);
    if (std::isfinite (maximumGainDb))
        result.status << "\nInstalled FIR maximum gain: " << juce::String (maximumGainDb, 2) << " dB (raw sampled 20 Hz-20 kHz).";
    result.plots = std::move (plots);
    return result;
}
} // namespace xtc
