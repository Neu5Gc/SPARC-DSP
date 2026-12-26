#pragma once
#include "Measurements/RoomCorrectionSystemDesign.h"
#include "Measurements/RoomCorrectionPrediction.h"

namespace xtc::measurements
{
struct RoomCorrectionFeedSettings
{
    enum class Mode { automatic, legacy, directional, stereo, bypass };
    Mode mode = Mode::automatic;
    bool redirectBass = true;
    bool sideFirst = false;
    bool operator== (const RoomCorrectionFeedSettings&) const = default;
};
struct RoomCorrectionFeed
{
    OutputSourceSelect source = OutputSourceSelect::off;
    double bassGain = 1.0, lfeGain = 1.0;
    double frontAverage() const noexcept;
};
struct RoomCorrectionFeeds
{
    std::vector<RoomCorrectionFeed> outputs;
    juce::String error;
};
// Control/worker preflight. No measurements or renderer construction required.
RoomCorrectionFeeds resolveRoomCorrectionFeeds (const RoutingState&, const RoomCorrectionFeedSettings& = {});

struct RoomCorrectionStageSettings
{
    RoomCorrectionFeedSettings feeds;
    CorrectionSettings crossover;
    CorrectionSettings correction;
    double targetLevelDb = 0.0;
    TargetCurveModel fullRangeTarget;
    RoomCorrectionAlignmentSettings alignment;
    bool alignSubwoofers = true;
    // New generation only; stored coefficients are never rewritten.
    bool useCommonDirectSoundHighFrequency = false;
    // Offline validation oracle; not a saved/user-facing DSP policy.
    bool useDirectSmoothingReference = false;
    // Offline A/B oracle for the pre-2026-09-24 conditioner; never persisted.
    bool useLegacyDesignConditioning = false;

    RoomCorrectionStageSettings()
    {
        crossover.smoothingMode = correction.smoothingMode = FractionalOctaveSmoothingMode::octave12;
        crossover.correctionLowHz = 40.0;
        crossover.correctionHighHz = 160.0;
        crossover.conditioningMode = CorrectionConditioningMode::referenceAligned;
        correction.conditioningMode = CorrectionConditioningMode::referenceAligned;
    }
};
struct RoomCorrectionStageOutput
{
    MeasurementPath measurement;
    juce::String speakerPosition;
    int outputIndex = -1;
    CorrectionDesignResult crossover, correction, composed;
    RoomCorrectionSystemResponse predicted;
    std::vector<double> directSoundFrequenciesHz, directSoundMagnitudeDb;
    double mixDelayMs = 0.0;
    double userGainDb = 0.0;
    double maximumCombinedBoostDb = 0.0; // PEQ + composed FIR; excludes user gain.
    double boostBudgetExceededDb = 0.0;
    double crossoverTailEnergyFraction = 0.0; // Energy in final 1/8 of finite LR FIR.
    bool inverted = false; // Not baked into the FIR; install exactly once.
};
struct RoomCorrectionStageResult
{
    bool valid = false;
    bool cancelled = false;
    std::vector<float> commonHighFrequencyFilter;
    std::shared_ptr<const RoomCorrectionPrediction> prediction;
    std::vector<RoomCorrectionStageOutput> outputs;
    std::vector<double> frequenciesHz;
    std::vector<std::complex<double>> integratedLfe, mainAverage, combined;
    double commonSpeakerDelayMs = 0.0;
    juce::String plantSignature;
    CorrectionSettings crossoverRecipe;
    RoomCorrectionAlignmentSettings alignmentRecipe;
    RoomCorrectionFeedSettings feedSettings;
    bool matchesIntegration (const RoomCorrectionStageSettings&) const noexcept;
    double crossoverTargetLevelDb = 0.0;
    bool hasCrossover = false;
    MicrophoneCalibrationState microphoneCalibration;
    juce::String error, warning;
};

/** Reconstruct plots for an already-composed preset FIR without redesigning it.
    The stored FIR and its complete length are authoritative. */
CorrectionDesignResult rebuildRoomCorrectionStageDiagnostics (
    const std::vector<float>& preparedMeasurement, double sampleRate,
    const CorrectionSettings&, const TargetCurveModel&, double appliedDelayMs,
    const std::vector<float>& storedFilter,
    const MicrophoneCalibrationState* = nullptr);

/** Offline-only immutable-snapshot operations. All gains remain user-owned.
    Delay values are absolute Mix delays, never increments to an old RC delay.
    Bounds: <=16 outputs, <=262144 measurement samples, <=16384 taps/stage.
    SUBs share one correction derived from their actual integrated response.
    Without SUBs, crossover is identity. Full correction uses fullRangeTarget.
    Final FIR is the complete linear convolution, never cropped to a stage length. */
RoomCorrectionStageResult designRoomCorrectionSubIntegration (
    const std::vector<MeasurementPath>&, const RoutingState&, const RoomCorrectionStageSettings&,
    const std::function<bool()>& shouldCancel = {}, const MicrophoneCalibrationState* = nullptr);
RoomCorrectionStageResult designRoomCorrectionCrossover (
    const std::vector<MeasurementPath>&, const RoutingState&, const RoomCorrectionStageSettings&,
    const std::function<bool()>& shouldCancel = {}, const MicrophoneCalibrationState* = nullptr,
    const RoomCorrectionStageResult* integratedSubs = nullptr);
RoomCorrectionStageResult designRoomCorrectionFullCorrection (
    const RoomCorrectionStageResult& crossover, const RoutingState&, const RoomCorrectionStageSettings&,
    const std::function<bool()>& shouldCancel = {}, const MicrophoneCalibrationState* = nullptr);
} // namespace xtc::measurements
