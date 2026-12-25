#pragma once

#include "JuceIncludes.h"
#include "Measurements/AcousticTimingAnalysis.h"
#include "Xtc/Evaluation/FractionalOctaveSmoothing.h"

#include <cmath>
#include <optional>
#include <vector>

namespace xtc
{
struct WaveformPreviewSeries
{
    std::vector<float> minimumValues;
    std::vector<float> maximumValues;
    std::vector<float> rmsValues;
    float peakAbs = 0.0f;
};

struct MagnitudePreviewSeries
{
    std::vector<double> frequenciesHz;
    std::vector<double> rawValuesDb;
};

/** A UI-only, bounded representation of a magnitude series on a logarithmic
    frequency axis. It never alters the analysis series supplied to it. */
MagnitudePreviewSeries buildLogarithmicMagnitudeDisplaySeries (const MagnitudePreviewSeries& source,
                                                               const std::vector<double>& valuesDb,
                                                               double minimumFrequencyHz,
                                                               double maximumFrequencyHz,
                                                               int maximumPointCount);

struct ImpulsePreviewFocusRequest
{
    int responseSampleCount = 0;
    double sampleRate = 0.0;
    std::optional<int> directPeakSample;
    std::optional<int> explicitLeftBoundarySample;
    std::optional<int> explicitRightBoundarySample;
};

/** Presentation-only timing data for an impulse plot.  Samples remain in their
    stored capture-relative positions. */
struct ImpulsePreviewTimingSeries
{
    bool visible = true;
    bool hardwareOutput = false;
    int hardwareOutputIndex = -1;
    int responseSampleCount = 0;
    int rewStyleIrStartSample = -1;
    measurements::AcousticTimingMetadata acousticTiming;
};

struct ImpulsePreviewTimingAlignment
{
    bool commonReferenceAvailable = false;
    bool useStoredSampleTimeline = false;
    int referenceOutputIndex = -1;
    double originRelativeDelayMs = 0.0;
    juce::String warning;
};

/** Validates a single timing reference across every visible hardware-output
    response.  Missing or mixed metadata deliberately leaves responses
    unaligned rather than choosing an arbitrary origin. */
ImpulsePreviewTimingAlignment resolveImpulsePreviewTimingAlignment (
    const std::vector<ImpulsePreviewTimingSeries>& series) noexcept;

/** Converts a stored sample to presentation time. Valid hardware paths use
    their detected direct peak; reference-aligned paths use the stored fractional
    reference origin. Both subtract the measured reference speaker's delay when
    available. BRIR callers pass one common start for all curves. */
double mapImpulsePreviewSampleToMs (int sample,
                                    int rewStyleIrStartSample,
                                    double sampleRate,
                                    const ImpulsePreviewTimingAlignment& alignment,
                                    const measurements::AcousticTimingMetadata& timing) noexcept;

/** Inverse of mapImpulsePreviewSampleToMs(), clamped to the stored response. */
int mapImpulsePreviewMsToSample (double timeMs,
                                 int rewStyleIrStartSample,
                                 int responseSampleCount,
                                 double sampleRate,
                                 const ImpulsePreviewTimingAlignment& alignment,
                                 const measurements::AcousticTimingMetadata& timing) noexcept;

/** Returns the smallest 1-2-5 x 10^n step that is at least targetStep. */
double chooseLinear125Step (double targetStep) noexcept;

/** Selects the initial impulse presentation range without inspecting UI state. */
juce::Range<double> calculateImpulsePreviewFocusRange (const ImpulsePreviewFocusRequest& request) noexcept;

WaveformPreviewSeries buildWaveformPreviewSeries (const std::vector<float>& samples, int pointCount);
WaveformPreviewSeries buildWaveformPreviewSeriesForRange (const std::vector<float>& samples,
                                                          int startSample,
                                                          int endSampleExclusive,
                                                          int pointCount);
MagnitudePreviewSeries buildMagnitudePreviewSeries (const std::vector<float>& samples,
                                                    double sampleRate,
                                                    double gainLinear = 1.0);
std::vector<double> smoothMagnitudePreviewSeries (const MagnitudePreviewSeries& series,
                                                  FractionalOctaveSmoothingMode smoothingMode,
                                                  double minimumFrequencyHz = 20.0);

template <typename ChannelContainer, typename ChannelSelector>
double calculateAnalysisPreviewGain (const ChannelContainer& channels,
                                     ChannelSelector&& selectChannel,
                                     double referencePeakLinear = 0.5) noexcept
{
    auto peak = 0.0;
    for (const auto& item : channels)
    {
        const auto& channel = selectChannel (item);
        for (const auto sample : channel)
            if (std::isfinite (sample))
                peak = juce::jmax (peak, std::abs ((double) sample));
    }

    return peak > 1.0e-9 && std::isfinite (referencePeakLinear) && referencePeakLinear > 0.0
        ? referencePeakLinear / peak
        : 1.0;
}

template <typename ChannelContainer>
double calculateAnalysisPreviewGain (const ChannelContainer& channels,
                                     double referencePeakLinear = 0.5) noexcept
{
    return calculateAnalysisPreviewGain (channels,
                                         [] (const auto& channel) -> const auto& { return channel; },
                                         referencePeakLinear);
}
}
