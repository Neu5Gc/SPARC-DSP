#pragma once

#include "JuceIncludes.h"
#include "HeadphoneItdPolicy.h"
#include "Measurements/EtcEnvelope.h"
#include "Measurements/BrirVoicing.h"
#include "Measurements/OmnidirectionalCorrectionDesigner.h"
#include <array>
#include <functional>
#include <optional>
#include <vector>

namespace xtc::spatial
{
// SOFA convention: positive azimuth points left; elevation points up.
struct SpatialDirection
{
    juce::String id;
    double azimuthDegrees = 0.0, elevationDegrees = 0.0, distanceMetres = 1.0;
    bool lowFrequencyEffects = false;
};

struct StereoBrir
{
    SpatialDirection direction;
    double sampleRate = 48000.0;
    std::array<std::vector<float>, 2> ears; // left, right; never independently normalised
    std::vector<float> omnidirectionalImpulse;
};

struct StereoBrirLoadResult
{
    StereoBrir response;
    juce::int64 sourceSamples = 0;
    juce::String error;
    explicit operator bool() const noexcept { return error.isEmpty() && ! response.ears[0].empty(); }
};

// Offline import. Channel indices are explicit for multichannel WAV containers;
// the default two-channel file is L ear then R ear. No sample-rate conversion.
StereoBrirLoadResult loadStereoBrir (const SpatialDirection&, const juce::File&,
                                    juce::AudioFormatManager&, int leftChannel = 0, int rightChannel = 1,
                                    int prefixSamples = 0, const std::function<bool()>& shouldCancel = {},
                                    const juce::String& expectedSha256 = {});
// With expectedSha256, a bounded byte snapshot is hashed and decoded directly;
// a changed native renderer source fails instead of silently acquiring new taps.
// prefixSamples == 0 retains the legacy full-file import limit. A positive
// prefix reads only that many samples from sample zero, without a fade or shift.
bool loadOmnidirectionalImpulse (StereoBrir&, const juce::File&, juce::AudioFormatManager&,
                                juce::String& error, int channel = 0);

struct BrirDirectArrival
{
    int onsetSample = -1, peakSample = -1, globalPeakSample = -1;
    double snrDb = -180.0, confidence = 0.0;
    juce::String error;
    explicit operator bool() const noexcept { return error.isEmpty() && onsetSample >= 0 && peakSample >= onsetSample; }
};

// Offline, 48 kHz. Detect the first credible 0.25 ms energy rise above a
// quiet-prefix/noise threshold, then select the maximum only in onset..+5 ms.
// Normalisation is internal to detection; no caller-owned samples are changed.
BrirDirectArrival detectBrirDirectArrival (const std::vector<float>&, double minimumSnrDb = 12.0,
                                           const std::function<bool()>& shouldCancel = {});

struct HeadCentreSettings
{
    double earSpacingCm = 17.5;
    double speedOfSoundMetresPerSecond = 343.0;
    double minimumSnrDb = 12.0;
    int guardSamples = 128;
    HeadphoneItdPolicy itdPolicy = HeadphoneItdPolicy::measuredMean;
    bool symmetriseItd = false; // Opt-in; existing speaker alignment is unchanged.
    bool directSoundWindow = false; // Headphone preparation opts in; legacy speakers retain full-range peaks.
    bool removePreOnset = false; // Explicit headphone-only validated onset minus 256 samples.
    bool attenuateNoiseTail = false; // Linked ears, first 100 ms after later direct peak protected.
    bool retainAnalysis = false; // Offline QA snapshots; never consumed by audio callbacks.
};

struct BrirTimingReport
{
    juce::String directionId;
    bool valid = false;
    std::array<double, 2> directPeakSamples {}, modelEarOffsetSamples {}, confidence {};
    std::array<int, 2> directOnsetSamples { -1, -1 }, globalPeakSamples { -1, -1 };
    bool directSoundWindow = false;
    double estimatedHeadCentreSample = 0.0, appliedShiftSamples = 0.0;
    double measuredItdSamples = 0.0, targetItdSamples = 0.0;
    std::array<double, 2> appliedEarShiftSamples {};
    double pairedMeanItdSamples = 0.0, modelPredictedItdSamples = 0.0, modelWeight = 0.0;
    int modelSupportPairs = 0;
    juce::String timingSource;
    juce::String warning;
};

struct BrirChannelAnalysis
{
    std::array<std::vector<float>, 2> before; // Effective original AFTER optional common system EQ.
    std::vector<acoustic::EtcTrace> etc;
    int removedPrefixSamples = 0;
    double removedPrefixEnergyDb = -300.0, noiseEnergyChangeDb = 0.0;
};

struct PreparedSpatialBrir
{
    // Original remains caller-owned and unmodified. These are rendering copies.
    std::vector<StereoBrir> responses;
    std::vector<BrirTimingReport> timing;
    std::vector<BrirChannelAnalysis> analysis;
    double commonHeadCentreSample = 0.0;
    double effectiveEarSpacingCm = 0.0; // Equivalent sphere diameter, not anatomical identification.
    bool headModelFitted = false, itdSymmetrised = false;
    // Present only after enabled bass replacement. One level is used for the
    // whole set; this is a reported design decision, never an output trim.
    std::optional<double> bassReplacementLevelDb;
    bool bassReplacementLevelEstimated = false;
    std::vector<acoustic::BrirVoicingQa> voicingQa;
    juce::String voicingReport;
    juce::String etcReport; // Per-band before/after ETC sampled on worker, before alignment.
    juce::String error;
    explicit operator bool() const noexcept { return error.isEmpty() && ! responses.empty(); }
};

// Default: one common fractional shift per stereo pair preserves measured ITD.
// Symmetric mode: mirror-pair measured ITD magnitude mean first, fitted sphere
// for missing pairs. Separate ear shifts retain direction-dependent centre offsets.
// A common guard delays all responses enough to retain the entire raw support.
// Directional peak failures fail the set. LFE is retained, explicitly untimed.
PreparedSpatialBrir alignBrirHeadCentres (const std::vector<StereoBrir>&,
                                         const HeadCentreSettings& = {},
                                         const std::function<bool()>& shouldCancel = {});

struct SpatialOmniCorrectionSettings
{
    bool enabled = false;
    measurements::CorrectionSettings design; // caller chooses bass/fullband limits
    std::optional<double> commonTargetLevelDb;
    acoustic::EtcSettings directDecay; // When enabled, extract ORIR direct content before FIR design.
    SpatialOmniCorrectionSettings();
};

struct SpatialOmniCorrectionResult
{
    PreparedSpatialBrir prepared;
    std::vector<measurements::CorrectionDesignResult> designs; // one per response
    double commonTargetLevelDb = 0.0;
    juce::String report, error;
    explicit operator bool() const noexcept { return error.isEmpty() && (bool) prepared; }
};

// One mono correction per direction is convolved identically into both ears.
// Uses one target level across the set; no independent ear/channel gain trims.
// Enabled correction requires matching omni data for every non-LFE direction.
SpatialOmniCorrectionResult applyOmniCorrection (const PreparedSpatialBrir&,
                                                const SpatialOmniCorrectionSettings&,
                                                const std::function<bool()>& shouldCancel = {});

// Offline target CSV: frequencyHz,timeMs,levelDb, relative to each band's direct
// energy. Header optional; blank lines and # comments accepted; strict finite values.
bool loadHeadphoneEtcTarget (const juce::File&, acoustic::EtcSettings&, juce::String& error,
                             const std::function<bool()>& shouldCancel = {});

// Headphone generation order: raw -> optional identical-ear system EQ -> peak
// onset + 5 ms peak detection -> optional linked-ear ETC -> symmetric alignment.
// ETC cannot change the timing decisions; headphone output EQ belongs downstream.
// Never reads a capture timing reference or mutates original measurements.
PreparedSpatialBrir prepareHeadphoneBrirs (const std::vector<StereoBrir>&,
                                           const HeadCentreSettings& = {},
                                           const SpatialOmniCorrectionSettings& = {},
                                           const std::function<bool()>& shouldCancel = {},
                                           const acoustic::EtcSettings& etc = {});

// Optional headphone-only offline voicing, after alignment and before output EQ.
PreparedSpatialBrir voicePreparedHeadphoneBrirs (const PreparedSpatialBrir&,
    const acoustic::BrirVoicingSettings&, const juce::String& donorFile,
    const std::function<bool()>& shouldCancel = {});

// A single robust physical-level reference for measured or generated responses.
// Uses the bass estimator below without requiring measured arrival metadata.
// No input coefficient is changed; LFE directions are excluded.
std::optional<double> estimateSpatialBassReferenceLevel (const PreparedSpatialBrir&, double centreHz,
    juce::String& error, const std::function<bool()>& shouldCancel = {});

enum class BassReplacementTiming { disabled, preserveMeasuredItd, commonHeadCentre };
struct BassReplacementSettings
{
    // Must be selected explicitly. No policy is inferred from the measurement.
    BassReplacementTiming timing = BassReplacementTiming::disabled;
    double cutoffHz = 80.0;
    // Unset: median of per-ear robust crossover-neighbourhood levels, shared
    // across every timed direction/ear. Explicit override uses that same level.
    std::optional<double> commonLevelDb;
    int lowPassTaps = 4097;
};

// Complementary linear-phase split: (delta-LP)*BRIR + LP*aligned delta.
// Equal delta amplitude across directions/ears, original high band retained.
// Auto level uses 1/6-oct power smoothing at 17 logarithmic anchors spanning
// one octave around cutoff, then medians over anchors and eligible ears. This
// preserves common scale, not the original ear/channel level differences.
PreparedSpatialBrir replaceSpatialBass (const PreparedSpatialBrir&,
                                        const BassReplacementSettings&,
                                        const std::function<bool()>& shouldCancel = {});
} // namespace xtc::spatial
