#pragma once

#include "JuceIncludes.h"

#include <array>
#include <cstdint>
#include <optional>
#include <vector>

namespace xtc::measurements { struct MeasurementPath; }

namespace xtc::BrirMeasurementProcessor
{
enum class LevelCheckBand
{
    speaker = 0,
    lowFrequency,
    fullRange
};

std::array<double, 2> levelCheckBandLimitsHz (LevelCheckBand) noexcept;
struct StageDiagnostics
{
    float peakAbs = 0.0f;
    double rmsLinear = 0.0;

    bool isNearZero (float threshold = 1.0e-6f) const noexcept
    {
        return peakAbs < threshold;
    }
};

struct SweepDefinition
{
    double sampleRate = 0.0;
    double durationSeconds = 5.0;
    double startHz = 20.0;
    double endHz = 20000.0;
    double fadeSeconds = 0.01;
    int preRollSamples = 0;
    int tailSamples = 0;
};

struct PreparedSweep
{
    SweepDefinition definition;
    std::vector<float> playbackSignal;
    std::vector<float> sweepCore;
    std::vector<float> inverseFilter;
};

struct ProcessingOptions
{
    double excitationGainLinear = 1.0; // Remove once after deconvolution; never scale raw capture diagnostics.
    int outputLength = 8192;
    int preRollSamples = 256;
    // Deconvolved sample coordinate supplied by a validated continuous-capture
    // timing transaction. Negative keeps the legacy direct-peak search.
    int directPeakHintSample = -1;
    bool fdwEnabled = false;
    double fdwCycles = 6.0;
    float nearZeroThreshold = 1.0e-6f;
    // Mono-only target-deconvolution coordinate. Retains the complete early
    // response when only a reference time origin, not direct arrival, is known.
    int cropStartHintSample = -1;
};

struct SweepArrivalSearchSettings
{
    int minimumRouteDelaySamples = 0;
    int maximumRouteDelaySamples = 0;
    double minimumSnrDb = 12.0;
    double minimumCompetingPeakSeparationDb = 6.0;
    double minimumCompetingPeakExclusionSeconds = 0.001;
    bool preferEarliestPlausiblePeak = false;
    double earliestPlausiblePeakRelativeDb = -12.0;
    bool adaptCompetingPeakExclusionToResponse = false;
    double responseBandwidthEnergyQuantile = 0.90;
    double responseBandwidthCycles = 2.0;
    double maximumCompetingPeakExclusionSeconds = 0.050;
    // Markers require an isolated peak. Room responses may have strong ringing
    // or reflections; their competing-peak separation is diagnostic only.
    bool requireCompetingPeakSeparation = true;
    bool requireResponseClusterSnr = false;
};

struct SweepArrivalDetection
{
    bool valid = false;
    double detectedSample = 0.0;
    double expectedEventSample = 0.0;
    double routeLatencySamples = 0.0;
    double confidence = 0.0;
    double snrDb = -180.0;
    double competingPeakSeparationDb = -180.0;
    double effectiveUpperFrequencyHz = 0.0;
    int competingPeakExclusionSamples = 0;
    int competingPeakSample = -1;
    juce::String rejectionReason;
    // Peak separation is insufficient; only a strict-marker policy rejects it.
    bool ambiguousPeak = false;
    double responseClusterSnrDb = -180.0;
};

struct MeasurementPassResult
{
    double appliedExcitationGainLinear = 1.0;
    bool available = false;
    juce::String error;
    double sampleRate = 0.0;
    int directChannel = 0;
    std::array<int, 2> captureInputChannels { 0, 1 };
    std::array<std::vector<float>, 2> rawInputs;
    std::array<std::vector<float>, 2> deconvolvedResponses;
    std::array<std::vector<float>, 2> finalResponses;
    std::array<StageDiagnostics, 2> rawDiagnostics;
    std::array<StageDiagnostics, 2> deconvolvedDiagnostics;
    std::array<StageDiagnostics, 2> finalDiagnostics;
    juce::StringArray warnings;
    int directPeakSample = 0;
    int globalDirectPeakSample = 0;
    int expectedWindowDirectPeakSample = 0;
    double expectedWindowDirectPeakRelativeDb = -180.0;
    bool directPeakUsedExpectedWindow = false;
    int cropStartSample = 0;
    std::array<int, 2> finalWindowCenterSamples { 0, 0 };
    bool anyFinalNearZero = false;
    // Inter-speaker timing needs a known sweep origin and two passes of one run. Between runs the
    // routing, filters or device latency may change. Empty when the run cannot vouch for one time base.
    std::optional<std::uint64_t> measurementRun;
    int sweepOriginSample = -1;
    int speakerDelaySamples = 0;
    bool missingDirectArrival = false;
    juce::StringArray notes;
    std::optional<std::array<double, 2>> sweepRangeHz;
};

struct MeasurementProcessingResult
{
    bool ready = false;
    double sampleRate = 0.0;
    std::array<std::vector<float>, 4> finalChannels;
    std::array<StageDiagnostics, 4> finalDiagnostics;
    bool anyNearZero = false;
    bool speakerArrivalDifferenceMeasured = false;
    std::array<int, 2> directPeakSamples { -1, -1 };
};

// Checks sweep scaling only. With no frequency, require identical excitation ranges.
bool haveComparableSweepLevels (const measurements::MeasurementPath&, const measurements::MeasurementPath&,
                                std::optional<double> frequencyHz = {}) noexcept;
PreparedSweep prepareSweep (const SweepDefinition&);
int expectedDeconvolvedPeakOffset (const PreparedSweep&) noexcept;
/** Analyse an already deconvolved response with the same policy used by live
    sweeps. Coordinates, including expectedEventSample, are in this response. */
SweepArrivalDetection analyseDeconvolvedSweepArrival (
    const std::vector<float>& response,
    double sampleRate,
    int expectedEventSample,
    const SweepArrivalSearchSettings&);

std::vector<SweepArrivalDetection> detectSweepArrivals (
    const std::vector<float>& recording,
    const PreparedSweep&,
    const std::vector<int>& scheduledSweepStartSamples,
    const SweepArrivalSearchSettings&,
    std::vector<float>* deconvolvedResponse = nullptr);
std::vector<float> createBandPassedPinkNoise (double sampleRate, double durationSeconds);
std::vector<float> createBandPassedPinkNoise (double sampleRate, double durationSeconds, int randomSeed);
std::vector<float> createBandPassedPinkNoise (double sampleRate,
                                              double durationSeconds,
                                              LevelCheckBand,
                                              int randomSeed);
std::vector<float> createBandPassedPinkNoise (double sampleRate,
                                              double durationSeconds,
                                              double lowCutHz,
                                              double highCutHz,
                                              int randomSeed);
bool hasUsableDirectArrival (const std::vector<float>& response, double sampleRate,
                             int expectedSample, int directSample) noexcept;
MeasurementPassResult processCapturedPass (const std::array<std::vector<float>, 2>& recordedInputs,
                                           double sampleRate,
                                           int directChannel,
                                           const PreparedSweep&,
                                           const ProcessingOptions&);
// Processes a single omnidirectional microphone capture. The direct channel is
// always channel 0. Channel 1 in the returned result is a compatibility mirror
// of channel 0, produced without a second deconvolution or finalisation pass.
MeasurementPassResult processCapturedMonoPass (const std::vector<float>& recordedInput,
                                               double sampleRate,
                                               const PreparedSweep&,
                                               const ProcessingOptions&);
MeasurementPassResult rebuildPassFinalStage (const MeasurementPassResult&, const ProcessingOptions&);
// Rebuild both passes before applying microphone compensation, even after a one-sided retake.
std::array<MeasurementPassResult, 2> rebuildBinauralPair (
    const MeasurementPassResult& left, const MeasurementPassResult& right, const ProcessingOptions&);
MeasurementProcessingResult assembleMeasurement (const MeasurementPassResult* leftPass,
                                                const MeasurementPassResult* rightPass);
} // namespace xtc::BrirMeasurementProcessor
