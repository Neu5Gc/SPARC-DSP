#pragma once

#include "JuceIncludes.h"
#include "Measurements/MeasurementResultSet.h"
#include "Measurements/MicrophoneCalibrationProfile.h"
#include "Measurements/RoomCorrectionTargetCurve.h"
#include "Xtc/Evaluation/FractionalOctaveSmoothing.h"

#include <complex>
#include <functional>
#include <optional>
#include <vector>

namespace xtc::measurements
{
enum class ArrivalMethod
{
    directPeak = 0,
    leadingEdge,
    earlyEnergyCentroid
};

enum class CrossoverType
{
    off = 0,
    lowPass,
    highPass
};

enum class CorrectionConditioningMode
{
    legacy = 0,
    stable,
    referenceAligned // Full retained IR; no direct-peak FDW.
};

/** Stable designs keep a non-user-adjustable attenuation floor so malformed
    targets cannot request unbounded cuts. Persisted projects retain their
    stored value; this is only the default for newly created Stable entries. */
inline constexpr double stableDefaultMaximumCutDb = 30.0;
inline constexpr double stableDefaultFdwCycles = 6.0;
inline constexpr double technicalCorrectionSampleRate = 48000.0;
inline constexpr int technicalCorrectionFirLength = 4096;

enum class TimingReferenceKind
{
    captureInput = 0,
    acousticOutput
};

struct ArrivalCandidate
{
    ArrivalMethod method = ArrivalMethod::directPeak;
    bool valid = false;
    double measurementSample = 0.0;
    double timingReferenceSample = 0.0;
    double relativeDelaySamples = 0.0;
    double relativeDelayMs = 0.0;
    double estimatedDistanceMetres = 0.0;
    bool distanceEstimateValid = false;
    double confidence = 0.0;
    juce::String warning;
};

struct ArrivalAnalysis
{
    double sampleRate = 0.0;
    std::vector<ArrivalCandidate> candidates;
    juce::String warning;
};

struct CapturedResponse
{
    int outputChannel = -1;
    double sampleRate = 0.0;
    std::vector<float> measurementImpulse;
    std::vector<float> timingReferenceImpulse;
    TimingReferenceKind timingReferenceKind = TimingReferenceKind::captureInput;
};

struct AlignmentDelay
{
    int outputChannel = -1;
    bool valid = false;
    double measuredArrivalMs = 0.0;
    double appliedDelayMs = 0.0;
};

struct CorrectionSettings
{
    int firLength = 4096;
    FractionalOctaveSmoothingMode smoothingMode = FractionalOctaveSmoothingMode::octave6;
    double correctionLowHz = 20.0;
    double correctionHighHz = 20000.0;
    double maximumBoostDb = 6.0;
    double maximumCutDb = 18.0;
    CrossoverType crossoverType = CrossoverType::off;
    double crossoverFrequencyHz = 80.0;
    int linkwitzRileyOrder = 4;
    CorrectionConditioningMode conditioningMode = CorrectionConditioningMode::legacy;
    double stableFdwCycles = stableDefaultFdwCycles;
    /** Opt-in measured-system crossover target. Legacy projects keep their
        existing target-curve semantics until explicitly converted. */
    bool technicalTarget = false;

    bool operator== (const CorrectionSettings&) const = default;
};

/** A scalar graph helper for the technical workflow. It is deliberately kept
    separate from TargetCurveModel: it represents the acoustic LP/HP target,
    not a collection of manual target-curve points. NaN denotes invalid input. */
double technicalCorrectionTargetDb (double frequencyHz,
                                    double targetLevelDb,
                                    CrossoverType,
                                    double crossoverFrequencyHz,
                                    int linkwitzRileyOrder,
                                    double sampleRate = technicalCorrectionSampleRate) noexcept;

struct TechnicalCorrectionMeasurement
{
    std::vector<float> measurementImpulse;
    double sampleRate = 0.0;
    bool isSubwoofer = false;
};

/** A deliberately conservative starting point, not an automatic optimizer.
    The UI presents its values for review before changing a design. */
struct TechnicalCorrectionRecommendation
{
    bool valid = false;
    double targetLevelDb = 0.0;
    CrossoverType crossoverType = CrossoverType::off;
    double crossoverFrequencyHz = 80.0;
    int linkwitzRileyOrder = 4;
    double correctionLowHz = 20.0;
    juce::String reasoning;
    juce::String error;
};

TechnicalCorrectionRecommendation recommendTechnicalCorrection (
    const std::vector<TechnicalCorrectionMeasurement>&,
    const std::function<bool()>& shouldCancel = {},
    const MicrophoneCalibrationState* = nullptr);

// Offline wall-clock diagnostics only; not serialized or used by DSP policy.
struct CorrectionDesignTimings
{
    double conditioningMs = 0, measuredSpectrumMs = 0, measuredSmoothingMs = 0;
    double conditionedSpectrumAndSmoothingMs = 0, broadEnvelopeMs = 0;
    double reconstructionMs = 0, diagnosticsMs = 0;
};

struct CorrectionDesignResult
{
    bool valid = false;
    double sampleRate = 0.0;
    double referenceLevelDb = 0.0;
    std::vector<float> impulseResponse;
    std::vector<double> frequenciesHz;
    std::vector<double> measuredSmoothedDb;
    std::vector<double> designConditionedDb;
    std::vector<double> targetDb;
    std::vector<double> requestedFilterDb;
    std::vector<double> boostProtectionDb;
    std::vector<double> actualFilterDb;
    std::vector<double> predictedDb;
    std::vector<std::complex<double>> measuredComplex;
    std::vector<std::complex<double>> filterComplex;
    std::vector<std::complex<double>> predictedComplex;
    juce::String summary;
    juce::String error;
    CorrectionDesignTimings timings;
};

juce::String toDisplayString (ArrivalMethod);
juce::String toDisplayString (CrossoverType);
juce::String toDisplayString (CorrectionConditioningMode);

ArrivalAnalysis analyseArrival (const CapturedResponse&, double speedOfSoundMetresPerSecond = 343.0);
const ArrivalCandidate* findArrivalCandidate (const ArrivalAnalysis&, ArrivalMethod) noexcept;

std::vector<AlignmentDelay> calculateAlignmentDelays (const std::vector<CapturedResponse>&,
                                                       ArrivalMethod,
                                                       double speedOfSoundMetresPerSecond = 343.0);

double linkwitzRileyMagnitude (CrossoverType,
                              int order,
                              double frequencyHz,
                              double crossoverFrequencyHz,
                              double sampleRate) noexcept;

CorrectionDesignResult designMinimumPhaseCorrection (const std::vector<float>& measurementImpulse,
                                                      double sampleRate,
                                                      const CorrectionSettings&,
                                                      double appliedDelayMs = 0.0,
                                                      const MicrophoneCalibrationState* = nullptr);

/** Designs against an explicit project target. directPeakSample is required by
    Stable conditioning and ignored by Legacy conditioning. */
CorrectionDesignResult designMinimumPhaseCorrection (
    const std::vector<float>& measurementImpulse,
    double sampleRate,
    const CorrectionSettings&,
    const TargetCurveModel&,
    int directPeakSample,
    double appliedDelayMs = 0.0,
    const std::vector<float>* stableConditionedImpulse = nullptr,
    const MicrophoneCalibrationState* = nullptr);

/** Background-preview variant that cooperatively stops between expensive
    analysis stages when shouldCancel returns true. */
CorrectionDesignResult designMinimumPhaseCorrectionCancellable (
    const std::vector<float>& measurementImpulse,
    double sampleRate,
    const CorrectionSettings&,
    const TargetCurveModel&,
    int directPeakSample,
    double appliedDelayMs,
    const std::vector<float>* stableConditionedImpulse,
    const std::function<bool()>& shouldCancel,
    const MicrophoneCalibrationState* = nullptr,
    bool directSmoothingReference = false); // Offline numerical oracle; no saved/UI policy.

/** Rebuilds derived plot diagnostics from a persisted FIR without changing the
    FIR samples. This keeps project loading deterministic while avoiding
    persistence of recomputable spectra. */
CorrectionDesignResult rebuildCorrectionDiagnosticsFromStoredFilter (
    const std::vector<float>& measurementImpulse,
    double sampleRate,
    const CorrectionSettings&,
    const TargetCurveModel&,
    int directPeakSample,
    double appliedDelayMs,
    const std::vector<float>& storedFilterImpulse,
    const MicrophoneCalibrationState* = nullptr);

/** Computes the expensive Stable FDW input independently so control-path
    callers can cache it by measurement revision and conditioning settings. */
std::vector<float> prepareStableCorrectionConditioning (
    const std::vector<float>& measurementImpulse,
    double sampleRate,
    int directPeakSample,
    double fdwCycles,
    juce::String& error);

std::vector<float> prepareStableCorrectionConditioningCancellable (
    const std::vector<float>& measurementImpulse,
    double sampleRate,
    int directPeakSample,
    double fdwCycles,
    juce::String& error,
    const std::function<bool()>& shouldCancel);

/** Returns the legacy median reference level used to seed the first shared
    target without constructing a FIR. */
std::optional<double> estimateDefaultCorrectionTargetLevel (
    const std::vector<float>& measurementImpulse,
    double sampleRate,
    double correctionLowHz = 20.0,
    double correctionHighHz = 20000.0,
    const MicrophoneCalibrationState* = nullptr);

/** Resolves the stored presentation window for filter design without mutating
    the measurement. Window-off preserves the raw response exactly. */
bool prepareCorrectionInput (const MeasurementPath&,
                             std::vector<float>& preparedImpulse,
                             juce::String& error);
} // namespace xtc::measurements
