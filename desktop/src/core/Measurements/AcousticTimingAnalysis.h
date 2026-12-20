#pragma once

#include "Capture/BrirMeasurementProcessor.h"
#include "Measurements/MeasurementSweepPolicy.h"

#include <optional>

namespace xtc::measurements
{
inline constexpr double acousticSpeedOfSoundMetresPerSecond = 343.0;
inline constexpr double referenceAlignmentMinimumSnrDb = 12.0;
inline constexpr double referenceAlignmentMaximumDriftPpm = 400.0;

enum class AcousticTimingStatus
{
    legacyUnknown,
    valid,
    invalid,
    unavailable,
    // Reference markers establish a common IR origin; target direct arrival is unknown.
    referenceAligned
};

struct AcousticTimingSettings
{
    double markerStartHz = 5000.0;
    double markerEndHz = 15000.0;
    double markerDurationSeconds = 0.250;
    double markerFadeSeconds = 0.005;
    double initialSilenceSeconds = measurementStartSilenceSeconds;
    double gapSeconds = 0.100;
    double maximumRouteSeconds = 0.250;
    double minimumSnrDb = 12.0;
    double minimumCompetingPeakSeparationDb = 6.0;
    double minimumCompetingPeakExclusionSeconds = 0.001;
    double targetEarliestPlausiblePeakRelativeDb = -12.0;
    double targetPeakGroupingEnergyQuantile = 0.90;
    double targetPeakGroupingCycles = 2.0;
    double targetMaximumPeakGroupingSeconds = 0.050;
    double driftWarningPpm = 250.0;
    double driftRejectPpm = 400.0;
    bool postMarkerEnabled = true;
    bool allowReferenceAlignedTarget = false;
    // Default room-response policy. False retains the former strict/earliest
    // detector for diagnostics; pre/post timing markers are always strict.
    bool preferStrongestTargetPeak = true;
};

struct AcousticTimingMetadata
{
    AcousticTimingStatus status = AcousticTimingStatus::legacyUnknown;
    int referenceOutputIndex = -1;
    double relativeDelaySamples = 0.0;
    double relativeDelayMs = 0.0;
    double confidence = 0.0;
    double snrDb = 0.0;
    bool clockDriftAvailable = false;
    double clockDriftPpm = 0.0;
    juce::String message;
    // Crop-relative stored-IR coordinate, used only by referenceAligned.
    double referenceOriginSample = 0.0;
};

/** Usable complex-response timing, independent of physical-distance validity. */
bool isUsableAcousticTiming (const AcousticTimingMetadata&) noexcept;

/** Converts valid relative peak timing to an equivalent signed distance.
    Electronics, filtering and reflections can contribute; this is not a
    guaranteed geometric propagation distance. */
std::optional<double> estimateSignedRelativeAcousticDistanceMetres (
    const AcousticTimingMetadata&) noexcept;

/** Adds a known reference distance to valid relative timing when both timing
    records identify the same reference output. Negative derived distances are
    unavailable rather than coerced to zero. */
std::optional<double> estimateTargetAcousticDistanceMetres (
    const AcousticTimingMetadata&,
    int referenceOutputIndex,
    double referenceDistanceMetres) noexcept;

struct AcousticTimingSchedule
{
    int preMarkerStartSample = -1;
    int targetStartSample = -1;
    int postMarkerStartSample = -1;
    int totalCaptureSamples = 0;
};

struct AcousticTimingSequence
{
    bool valid = false;
    BrirMeasurementProcessor::PreparedSweep markerSweep;
    AcousticTimingSchedule schedule;
    juce::String error;
};

struct AcousticTimingTransaction
{
    std::vector<float> recording;
    AcousticTimingSchedule schedule;
};

/** Places a validated relative schedule on a longer capture timeline. */
std::optional<AcousticTimingSchedule> offsetAcousticTimingSchedule (
    const AcousticTimingSchedule&,
    long long offsetSamples) noexcept;

/** Extracts one target's independent marker/target/marker transaction from a
    larger batch capture and rebases its schedule to the extracted recording. */
std::optional<AcousticTimingTransaction> extractAcousticTimingTransaction (
    const std::vector<float>& batchRecording,
    const AcousticTimingSchedule&);

struct AcousticTimingResult
{
    AcousticTimingStatus status = AcousticTimingStatus::unavailable;
    BrirMeasurementProcessor::SweepArrivalDetection pre;
    BrirMeasurementProcessor::SweepArrivalDetection target;
    BrirMeasurementProcessor::SweepArrivalDetection post;
    double relativeDelaySamples = 0.0;
    double relativeDelayMs = 0.0;
    int targetDirectPeakSample = 0;
    double confidence = 0.0;
    double snrDb = 0.0;
    bool clockDriftAvailable = false;
    double clockDriftPpm = 0.0;
    juce::String warning;
    juce::String failureReason;
    // Target-only deconvolution coordinates, before the stored IR is cropped.
    double referenceOriginSample = 0.0;
    int targetCropStartSample = -1;
};

AcousticTimingSequence prepareAcousticTimingSequence (double sampleRate,
                                                       const BrirMeasurementProcessor::PreparedSweep& targetSweep,
                                                       const AcousticTimingSettings& settings = {});

AcousticTimingResult analyseAcousticTiming (const std::vector<float>& recording,
                                            const BrirMeasurementProcessor::PreparedSweep& markerSweep,
                                            const BrirMeasurementProcessor::PreparedSweep& targetSweep,
                                            const AcousticTimingSchedule& schedule,
                                            const AcousticTimingSettings& settings = {});

/** Native independent-microphone recording only: performs one offline affine
    conversion, never a second conversion of a servo-resampled stream. The
    physical pre-marker arrival stays fixed and the nominal schedule is retained.
    timing coordinates refer to corrected samples; clockDriftPpm retains the
    original measurement. A failed recovery must not export the raw response. */
struct AcousticTimingRecovery
{
    std::vector<float> recording;
    AcousticTimingSchedule schedule;
    AcousticTimingResult timing;
    double originalClockDriftPpm = 0.0, residualClockDriftPpm = 0.0;
    double nativeAnchor = 0.0, nativeRateRatio = 1.0;
    bool applied = false;
    juce::String error;
    explicit operator bool() const noexcept { return error.isEmpty() && ! recording.empty(); }
};
AcousticTimingRecovery recoverIndependentAcousticTiming (
    const std::vector<float>& recording,
    const BrirMeasurementProcessor::PreparedSweep& markerSweep,
    const BrirMeasurementProcessor::PreparedSweep& targetSweep,
    const AcousticTimingSchedule& schedule,
    const AcousticTimingSettings& settings = {});

/** Apply the solved microphone clock to a second channel from the same ADC
    transaction, preserving its physical interaural delay and polarity. */
std::vector<float> applyIndependentClockToCompanion (
    const std::vector<float>& native, const AcousticTimingRecovery& solved);

/** Extracts the marker-free target interval while retaining the configured
    route-latency guard after target playback. */
std::vector<float> extractAcousticTimingTargetRecording (
    const std::vector<float>& continuousRecording,
    const AcousticTimingSchedule&);

juce::String toDisplayString (AcousticTimingStatus);
} // namespace xtc::measurements
