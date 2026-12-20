#include "AcousticTimingAnalysis.h"
#include "CommonClockSampler.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace xtc::measurements
{
namespace
{
bool isFinitePositive (double value) noexcept
{
    return std::isfinite (value) && value > 0.0;
}

int secondsToSamples (double seconds, double sampleRate) noexcept
{
    if (! std::isfinite (seconds) || ! isFinitePositive (sampleRate))
        return -1;

    const auto samples = std::round (seconds * sampleRate);
    return samples >= 0.0 && samples <= (double) std::numeric_limits<int>::max() ? (int) samples : -1;
}

juce::String arrivalFailure (const char* name,
                             const BrirMeasurementProcessor::SweepArrivalDetection& detection)
{
    return detection.rejectionReason.isNotEmpty()
        ? juce::String (name) + " marker: " + detection.rejectionReason
        : juce::String (name) + " marker arrival was not detected";
}
} // namespace

bool isUsableAcousticTiming (const AcousticTimingMetadata& timing) noexcept
{
    if (timing.referenceOutputIndex < 0) return false;
    if (timing.status == AcousticTimingStatus::referenceAligned)
        return std::isfinite (timing.referenceOriginSample) && timing.clockDriftAvailable
            && std::isfinite (timing.clockDriftPpm)
            && std::abs (timing.clockDriftPpm) <= referenceAlignmentMaximumDriftPpm
            && std::isfinite (timing.confidence) && timing.confidence > 0.0 && timing.confidence <= 1.0
            && std::isfinite (timing.snrDb) && timing.snrDb >= referenceAlignmentMinimumSnrDb;
    return timing.status == AcousticTimingStatus::valid
        && std::isfinite (timing.relativeDelaySamples) && std::isfinite (timing.relativeDelayMs);
}

std::optional<double> estimateSignedRelativeAcousticDistanceMetres (
    const AcousticTimingMetadata& timing) noexcept
{
    if (timing.status != AcousticTimingStatus::valid || ! std::isfinite (timing.relativeDelayMs))
        return std::nullopt;

    const auto distanceMetres = timing.relativeDelayMs * acousticSpeedOfSoundMetresPerSecond / 1000.0;
    return std::isfinite (distanceMetres) ? std::optional<double> { distanceMetres } : std::nullopt;
}

std::optional<double> estimateTargetAcousticDistanceMetres (
    const AcousticTimingMetadata& timing,
    int referenceOutputIndex,
    double referenceDistanceMetres) noexcept
{
    if (referenceOutputIndex < 0 || timing.referenceOutputIndex != referenceOutputIndex
        || ! std::isfinite (referenceDistanceMetres) || referenceDistanceMetres < 0.0)
        return std::nullopt;

    const auto relativeDistanceMetres = estimateSignedRelativeAcousticDistanceMetres (timing);
    if (! relativeDistanceMetres.has_value())
        return std::nullopt;

    const auto targetDistanceMetres = referenceDistanceMetres + *relativeDistanceMetres;
    return std::isfinite (targetDistanceMetres) && targetDistanceMetres >= 0.0
        ? std::optional<double> { targetDistanceMetres } : std::nullopt;
}

AcousticTimingSequence prepareAcousticTimingSequence (double sampleRate,
                                                       const BrirMeasurementProcessor::PreparedSweep& targetSweep,
                                                       const AcousticTimingSettings& settings)
{
    AcousticTimingSequence result;

    if (! isFinitePositive (sampleRate))
    {
        result.error = "A positive finite sample rate is required";
        return result;
    }

    if (targetSweep.playbackSignal.empty() || ! isFinitePositive (targetSweep.definition.sampleRate)
        || std::abs (targetSweep.definition.sampleRate - sampleRate) > 1.0e-6)
    {
        result.error = "Target sweep must contain playback data at the requested sample rate";
        return result;
    }

    if (! isFinitePositive (settings.markerStartHz) || ! isFinitePositive (settings.markerDurationSeconds)
        || ! std::isfinite (settings.markerFadeSeconds) || settings.markerFadeSeconds < 0.0
        || ! std::isfinite (settings.initialSilenceSeconds) || settings.initialSilenceSeconds < 0.0
        || ! std::isfinite (settings.gapSeconds) || settings.gapSeconds < 0.0
        || ! std::isfinite (settings.maximumRouteSeconds) || settings.maximumRouteSeconds < 0.0)
    {
        result.error = "Marker timing settings must be finite and non-negative";
        return result;
    }

    if (! isFinitePositive (settings.markerEndHz))
    {
        result.error = "Marker end frequency must be finite and positive";
        return result;
    }

    const auto markerEndHz = juce::jmin (settings.markerEndHz, juce::jmin (15000.0, sampleRate * 0.4));
    if (markerEndHz <= settings.markerStartHz)
    {
        result.error = "Marker band is not available at this sample rate";
        return result;
    }

    const auto initialSilence = secondsToSamples (settings.initialSilenceSeconds, sampleRate);
    const auto gap = secondsToSamples (settings.gapSeconds, sampleRate);
    const auto routeGuard = secondsToSamples (settings.maximumRouteSeconds, sampleRate);
    const auto markerTail = secondsToSamples (0.050, sampleRate);
    const auto finalTail = secondsToSamples (0.100, sampleRate);
    if (initialSilence < 0 || gap < 0 || routeGuard < 0 || markerTail < 0 || finalTail < 0)
    {
        result.error = "Timing sequence length is out of range";
        return result;
    }

    BrirMeasurementProcessor::SweepDefinition markerDefinition;
    markerDefinition.sampleRate = sampleRate;
    markerDefinition.durationSeconds = settings.markerDurationSeconds;
    markerDefinition.startHz = settings.markerStartHz;
    markerDefinition.endHz = markerEndHz;
    markerDefinition.fadeSeconds = settings.markerFadeSeconds;
    markerDefinition.preRollSamples = 256;
    markerDefinition.tailSamples = markerTail;
    result.markerSweep = BrirMeasurementProcessor::prepareSweep (markerDefinition);
    if (result.markerSweep.playbackSignal.empty())
    {
        result.error = "Marker sweep preparation failed";
        return result;
    }

    const auto preStart = (long long) initialSilence;
    // Keep the explicit gap and a separate route-latency guard. Without the
    // guard, a legal delayed marker can overlap the following target segment.
    const auto targetStart = preStart + (long long) result.markerSweep.playbackSignal.size()
                           + gap + routeGuard;
    // PreparedSweep::playbackSignal already contains its configured tail.
    const auto targetEnd = targetStart + (long long) targetSweep.playbackSignal.size();
    const auto postStart = targetEnd + gap + routeGuard;
    const auto finalEventEnd = settings.postMarkerEnabled
        ? postStart + (long long) result.markerSweep.playbackSignal.size()
        : targetEnd;
    const auto total = finalEventEnd + finalTail + routeGuard;
    if (preStart > std::numeric_limits<int>::max() || targetStart > std::numeric_limits<int>::max()
        || postStart > std::numeric_limits<int>::max() || total > std::numeric_limits<int>::max())
    {
        result.error = "Timing sequence is too long";
        return result;
    }

    result.schedule.preMarkerStartSample = (int) preStart;
    result.schedule.targetStartSample = (int) targetStart;
    result.schedule.postMarkerStartSample = settings.postMarkerEnabled ? (int) postStart : -1;
    result.schedule.totalCaptureSamples = (int) total;
    result.valid = true;
    return result;
}

std::optional<AcousticTimingSchedule> offsetAcousticTimingSchedule (
    const AcousticTimingSchedule& schedule,
    long long offsetSamples) noexcept
{
    if (offsetSamples < 0
        || schedule.preMarkerStartSample < 0
        || schedule.targetStartSample <= schedule.preMarkerStartSample
        || schedule.totalCaptureSamples <= schedule.targetStartSample)
        return std::nullopt;

    const auto shift = [offsetSamples] (int sample) -> std::optional<int>
    {
        if (sample < 0)
            return sample == -1 ? std::optional<int> (-1) : std::nullopt;
        const auto shifted = offsetSamples + (long long) sample;
        if (shifted > std::numeric_limits<int>::max())
            return std::nullopt;
        return (int) shifted;
    };

    const auto pre = shift (schedule.preMarkerStartSample);
    const auto target = shift (schedule.targetStartSample);
    const auto post = shift (schedule.postMarkerStartSample);
    const auto total = shift (schedule.totalCaptureSamples);
    if (! pre || ! target || ! post || ! total)
        return std::nullopt;

    return AcousticTimingSchedule { *pre, *target, *post, *total };
}

std::optional<AcousticTimingTransaction> extractAcousticTimingTransaction (
    const std::vector<float>& batchRecording,
    const AcousticTimingSchedule& schedule)
{
    const auto start = schedule.preMarkerStartSample;
    const auto end = schedule.totalCaptureSamples;
    if (start < 0
        || schedule.targetStartSample <= start
        || end <= schedule.targetStartSample
        || (size_t) end > batchRecording.size()
        || (schedule.postMarkerStartSample >= 0
            && (schedule.postMarkerStartSample <= schedule.targetStartSample
                || schedule.postMarkerStartSample >= end)))
        return std::nullopt;

    AcousticTimingTransaction transaction;
    transaction.recording.assign (batchRecording.begin() + start,
                                  batchRecording.begin() + end);
    transaction.schedule.preMarkerStartSample = 0;
    transaction.schedule.targetStartSample = schedule.targetStartSample - start;
    transaction.schedule.postMarkerStartSample =
        schedule.postMarkerStartSample >= 0
            ? schedule.postMarkerStartSample - start
            : -1;
    transaction.schedule.totalCaptureSamples = end - start;
    return transaction;
}

std::vector<float> extractAcousticTimingTargetRecording (
    const std::vector<float>& continuousRecording,
    const AcousticTimingSchedule& schedule)
{
    const auto start = schedule.targetStartSample;
    const auto end = schedule.postMarkerStartSample >= 0
        ? schedule.postMarkerStartSample
        : schedule.totalCaptureSamples;
    if (start < 0 || end <= start
        || (size_t) end > continuousRecording.size())
        return {};

    return { continuousRecording.begin() + start,
             continuousRecording.begin() + end };
}

AcousticTimingResult analyseAcousticTiming (const std::vector<float>& recording,
                                            const BrirMeasurementProcessor::PreparedSweep& markerSweep,
                                            const BrirMeasurementProcessor::PreparedSweep& targetSweep,
                                            const AcousticTimingSchedule& schedule,
                                            const AcousticTimingSettings& settings)
{
    AcousticTimingResult result;
    if (recording.empty())
    {
        result.failureReason = "No acoustic timing recording is available";
        return result;
    }

    const auto sampleRate = targetSweep.definition.sampleRate;
    if (! isFinitePositive (sampleRate) || ! isFinitePositive (markerSweep.definition.sampleRate)
        || std::abs (markerSweep.definition.sampleRate - sampleRate) > 1.0e-6
        || markerSweep.playbackSignal.empty() || targetSweep.playbackSignal.empty()
        || schedule.preMarkerStartSample < 0 || schedule.targetStartSample <= schedule.preMarkerStartSample
        || (settings.postMarkerEnabled && schedule.postMarkerStartSample <= schedule.targetStartSample)
        || (! settings.postMarkerEnabled && schedule.postMarkerStartSample != -1)
        || schedule.totalCaptureSamples <= 0 || schedule.preMarkerStartSample >= (int) recording.size()
        || schedule.targetStartSample >= (int) recording.size()
        || (settings.postMarkerEnabled && schedule.postMarkerStartSample >= (int) recording.size())
        || ! std::isfinite (settings.maximumRouteSeconds) || settings.maximumRouteSeconds < 0.0
        || ! std::isfinite (settings.minimumSnrDb) || ! std::isfinite (settings.minimumCompetingPeakSeparationDb)
        || ! std::isfinite (settings.minimumCompetingPeakExclusionSeconds)
        || settings.minimumCompetingPeakExclusionSeconds <= 0.0
        || ! std::isfinite (settings.targetEarliestPlausiblePeakRelativeDb)
        || settings.targetEarliestPlausiblePeakRelativeDb > 0.0
        || ! std::isfinite (settings.targetPeakGroupingEnergyQuantile)
        || settings.targetPeakGroupingEnergyQuantile <= 0.0
        || settings.targetPeakGroupingEnergyQuantile > 1.0
        || ! std::isfinite (settings.targetPeakGroupingCycles)
        || settings.targetPeakGroupingCycles <= 0.0
        || ! std::isfinite (settings.targetMaximumPeakGroupingSeconds)
        || settings.targetMaximumPeakGroupingSeconds < settings.minimumCompetingPeakExclusionSeconds
        || ! std::isfinite (settings.driftWarningPpm) || ! std::isfinite (settings.driftRejectPpm)
        || settings.driftWarningPpm < 0.0 || settings.driftRejectPpm < settings.driftWarningPpm)
    {
        result.status = AcousticTimingStatus::invalid;
        result.failureReason = "Acoustic timing inputs or settings are invalid";
        return result;
    }

    const auto maximumRouteDelaySamples = secondsToSamples (settings.maximumRouteSeconds, sampleRate);
    if (maximumRouteDelaySamples < 0)
    {
        result.status = AcousticTimingStatus::invalid;
        result.failureReason = "Maximum route delay is out of range";
        return result;
    }

    // Before the pre/post affine fit is known, a valid negative clock skew can
    // move later events slightly ahead of their nominal sample. Search only the
    // maximum displacement allowed by the reject threshold; the fitted drift is
    // still validated below before any timing result becomes usable.
    const auto driftSearchMarginSamples = juce::jmax (
        2,
        (int) std::ceil ((double) schedule.totalCaptureSamples
                         * settings.driftRejectPpm
                         * 1.0e-6));
    const auto maximumSearchDelay = (long long) maximumRouteDelaySamples + driftSearchMarginSamples;
    if (maximumSearchDelay > std::numeric_limits<int>::max())
    {
        result.status = AcousticTimingStatus::invalid;
        result.failureReason = "Expanded route-latency search range is out of range";
        return result;
    }
    BrirMeasurementProcessor::SweepArrivalSearchSettings markerSearchSettings;
    markerSearchSettings.minimumRouteDelaySamples = -driftSearchMarginSamples;
    markerSearchSettings.maximumRouteDelaySamples = (int) maximumSearchDelay;
    markerSearchSettings.minimumSnrDb = settings.minimumSnrDb;
    markerSearchSettings.minimumCompetingPeakSeparationDb = settings.minimumCompetingPeakSeparationDb;
    markerSearchSettings.minimumCompetingPeakExclusionSeconds =
        settings.minimumCompetingPeakExclusionSeconds;
    auto targetSearchSettings = markerSearchSettings;
    targetSearchSettings.preferEarliestPlausiblePeak = ! settings.preferStrongestTargetPeak;
    targetSearchSettings.requireCompetingPeakSeparation = ! settings.preferStrongestTargetPeak;
    targetSearchSettings.requireResponseClusterSnr = settings.preferStrongestTargetPeak;
    targetSearchSettings.earliestPlausiblePeakRelativeDb =
        settings.targetEarliestPlausiblePeakRelativeDb;
    targetSearchSettings.adaptCompetingPeakExclusionToResponse = true;
    targetSearchSettings.responseBandwidthEnergyQuantile =
        settings.targetPeakGroupingEnergyQuantile;
    targetSearchSettings.responseBandwidthCycles = settings.targetPeakGroupingCycles;
    targetSearchSettings.maximumCompetingPeakExclusionSeconds =
        settings.targetMaximumPeakGroupingSeconds;
    std::vector<int> markerStarts { schedule.preMarkerStartSample };
    if (settings.postMarkerEnabled)
        markerStarts.push_back (schedule.postMarkerStartSample);
    const auto markerDetections = BrirMeasurementProcessor::detectSweepArrivals (recording, markerSweep,
                                                                                   markerStarts, markerSearchSettings);
    const auto targetDetections = BrirMeasurementProcessor::detectSweepArrivals (recording, targetSweep,
                                                                                   { schedule.targetStartSample },
                                                                                   targetSearchSettings);
    if (markerDetections.empty() || targetDetections.empty())
    {
        result.status = AcousticTimingStatus::invalid;
        result.failureReason = "Sweep arrival search returned incomplete results";
        return result;
    }

    result.pre = markerDetections[0];
    result.target = targetDetections[0];
    if (! result.pre.valid)
    {
        result.status = AcousticTimingStatus::invalid;
        result.failureReason = arrivalFailure ("Pre", result.pre);
        return result;
    }
    const auto referenceAlignedCandidate = ! result.target.valid
        && settings.allowReferenceAlignedTarget && settings.postMarkerEnabled
        && result.target.ambiguousPeak && std::isfinite (result.target.snrDb)
        && result.target.snrDb >= std::max (referenceAlignmentMinimumSnrDb, settings.minimumSnrDb)
        && std::isfinite (result.target.responseClusterSnrDb)
        && result.target.responseClusterSnrDb >= std::max (referenceAlignmentMinimumSnrDb, settings.minimumSnrDb);
    if (! result.target.valid && ! referenceAlignedCandidate)
    {
        result.status = AcousticTimingStatus::invalid;
        result.failureReason = "Target sweep: " + result.target.rejectionReason;
        if (result.target.effectiveUpperFrequencyHz > 0.0)
            result.failureReason += " Response bandwidth " + juce::String (result.target.effectiveUpperFrequencyHz, 1)
                + " Hz; grouped arrival radius " + juce::String (1000.0 * result.target.competingPeakExclusionSamples / sampleRate, 1)
                + " ms; competing peak separation " + juce::String (result.target.competingPeakSeparationDb, 1)
                + " dB (required " + juce::String (settings.minimumCompetingPeakSeparationDb, 1)
                + " dB). Inspect the retained response before changing timing policy.";
        return result;
    }

    if (referenceAlignedCandidate
        && (schedule.totalCaptureSamples > (int) recording.size()
            || ! std::all_of (recording.begin(), recording.end(),
                             [] (float value) { return std::isfinite (value); })))
    {
        result.status = AcousticTimingStatus::invalid;
        result.failureReason = "Reference alignment requires a complete finite capture transaction.";
        return result;
    }

    double scale = 1.0;
    if (settings.postMarkerEnabled)
    {
        if (markerDetections.size() < 2)
        {
            result.status = AcousticTimingStatus::invalid;
            result.failureReason = "Post marker arrival search returned no result";
            return result;
        }
        result.post = markerDetections[1];
        if (! result.post.valid)
        {
            result.status = AcousticTimingStatus::invalid;
            result.failureReason = arrivalFailure ("Post", result.post);
            return result;
        }

        const auto expectedSpan = result.post.expectedEventSample - result.pre.expectedEventSample;
        const auto detectedSpan = result.post.detectedSample - result.pre.detectedSample;
        if (! std::isfinite (expectedSpan) || ! std::isfinite (detectedSpan) || expectedSpan <= 0.0)
        {
            result.status = AcousticTimingStatus::invalid;
            result.failureReason = "Marker events cannot establish clock drift";
            return result;
        }
        scale = detectedSpan / expectedSpan;
        if (! std::isfinite (scale) || scale <= 0.0)
        {
            result.status = AcousticTimingStatus::invalid;
            result.failureReason = "Measured clock scale is invalid";
            return result;
        }
        result.clockDriftAvailable = true;
        result.clockDriftPpm = (scale - 1.0) * 1.0e6;
        if (std::abs (result.clockDriftPpm) > settings.driftRejectPpm)
        {
            result.status = AcousticTimingStatus::invalid;
            result.failureReason = "Clock drift exceeds the rejection threshold";
            return result;
        }
        if (std::abs (result.clockDriftPpm) > settings.driftWarningPpm)
            result.warning = "Clock drift exceeds the warning threshold";
    }

    const auto expectedReference = result.pre.detectedSample
                                 + scale * (result.target.expectedEventSample - result.pre.expectedEventSample);
    result.referenceOriginSample = expectedReference - schedule.targetStartSample;
    if (referenceAlignedCandidate)
    {
        const auto maximumPreroll = std::floor (0.5 * sampleRate);
        if (! isFinitePositive (targetSweep.definition.startHz)
            || ! std::isfinite (maximumPreroll) || maximumPreroll < 256.0
            || maximumPreroll > (double) std::numeric_limits<int>::max())
        {
            result.status = AcousticTimingStatus::invalid;
            result.failureReason = "The reference-aligned sweep cannot establish a bounded preroll.";
            return result;
        }
        // The inverse sweep has finite pre-ringing even before the physical
        // arrival. Retain two cycles at the sweep start, bounded to 0.5 seconds,
        // instead of discarding that useful complex-response prefix.
        const auto prerollSeconds = targetSweep.definition.startHz < 4.0
            ? 0.5 : 2.0 / targetSweep.definition.startHz;
        const auto prerollSamples = (long long) std::ceil (
            juce::jlimit (256.0, maximumPreroll, sampleRate * prerollSeconds));
        const auto expectedOffset = (long long) result.target.expectedEventSample - schedule.targetStartSample;
        const auto cropStart = std::max (0LL, expectedOffset - driftSearchMarginSamples - prerollSamples);
        if (! std::isfinite (result.referenceOriginSample)
            || cropStart > std::numeric_limits<int>::max())
        {
            result.status = AcousticTimingStatus::invalid;
            result.failureReason = "The reference-aligned response origin is out of range.";
            return result;
        }
        result.targetCropStartSample = (int) cropStart;
        result.targetDirectPeakSample = -1;
        result.confidence = std::min (result.pre.confidence, result.post.confidence);
        result.snrDb = std::min ({ result.pre.snrDb, result.post.snrDb, result.target.snrDb,
                                  result.target.responseClusterSnrDb });
        if (! std::isfinite (result.confidence) || result.confidence <= 0.0
            || ! std::isfinite (result.snrDb) || result.snrDb < referenceAlignmentMinimumSnrDb
            || std::abs (result.clockDriftPpm) > referenceAlignmentMaximumDriftPpm)
        {
            result.status = AcousticTimingStatus::invalid;
            result.failureReason = "Reference alignment does not meet its signal or clock confidence limits.";
            return result;
        }
        result.status = AcousticTimingStatus::referenceAligned;
        if (result.warning.isNotEmpty()) result.warning += " ";
        result.warning += "Reference-aligned response: target direct arrival and acoustic distance are unknown.";
        return result;
    }
    if (settings.preferStrongestTargetPeak && result.target.ambiguousPeak)
    {
        if (result.warning.isNotEmpty()) result.warning += " ";
        result.warning += "Strongest IR peak selected; other response peaks are within "
            + juce::String (settings.minimumCompetingPeakSeparationDb, 1)
            + " dB. Peak timing includes filtering and reflections; it is not a direct-distance estimate.";
    }
    result.relativeDelaySamples = result.target.detectedSample - expectedReference;
    result.relativeDelayMs = result.relativeDelaySamples * 1000.0 / sampleRate;
    result.targetDirectPeakSample = (int) std::round (result.target.detectedSample - schedule.targetStartSample);
    result.confidence = juce::jmin (result.pre.confidence, result.target.confidence);
    result.snrDb = juce::jmin (result.pre.snrDb, result.target.snrDb);
    if (settings.preferStrongestTargetPeak)
        result.snrDb = juce::jmin (result.snrDb, result.target.responseClusterSnrDb);
    if (settings.postMarkerEnabled)
    {
        result.confidence = juce::jmin (result.confidence, result.post.confidence);
        result.snrDb = juce::jmin (result.snrDb, result.post.snrDb);
    }
    if (! std::isfinite (result.relativeDelaySamples) || ! std::isfinite (result.relativeDelayMs)
        || ! std::isfinite (result.confidence) || ! std::isfinite (result.snrDb))
    {
        result.status = AcousticTimingStatus::invalid;
        result.failureReason = "Acoustic timing analysis produced non-finite values";
        return result;
    }

    result.status = AcousticTimingStatus::valid;
    return result;
}

static std::vector<float> sampleOnOutputClock (const std::vector<float>& native, double anchor, double ratio)
{
    if (ratio == 1.0) return native;
    const detail::CommonClockSampler sampler (ratio);
    std::vector<float> output (native.size());
    for (size_t n = 0; n < output.size(); ++n)
    {
        const auto p = anchor + ((double) n - anchor) * ratio;
        if (p >= 31.0 && p + 33.0 < (double) native.size())
            output[n] = sampler.sample (native, p);
    }
    return output;
}

std::vector<float> applyIndependentClockToCompanion (
    const std::vector<float>& native, const AcousticTimingRecovery& solved)
{
    if (!solved || native.size() != solved.recording.size()
        || !std::all_of (native.begin(), native.end(), [] (float x) { return std::isfinite (x); }))
        return {};
    return sampleOnOutputClock (native, solved.nativeAnchor, solved.nativeRateRatio);
}

AcousticTimingRecovery recoverIndependentAcousticTiming (
    const std::vector<float>& recording,
    const BrirMeasurementProcessor::PreparedSweep& markerSweep,
    const BrirMeasurementProcessor::PreparedSweep& targetSweep,
    const AcousticTimingSchedule& schedule,
    const AcousticTimingSettings& settings)
{
    AcousticTimingRecovery result;
    result.schedule = schedule;
    const auto fail = [&result] (juce::String error)
    {
        result.recording.clear();
        result.error = std::move (error);
        result.timing.status = AcousticTimingStatus::invalid;
        result.timing.failureReason = result.error;
        return result;
    };
    if (! settings.postMarkerEnabled || schedule.postMarkerStartSample <= schedule.targetStartSample
        || schedule.preMarkerStartSample < 0 || schedule.targetStartSample <= schedule.preMarkerStartSample
        || schedule.totalCaptureSamples <= schedule.postMarkerStartSample
        || recording.size() < (size_t) schedule.totalCaptureSamples
        || recording.size() > (size_t) std::numeric_limits<int>::max()
        || markerSweep.inverseFilter.empty() || targetSweep.inverseFilter.empty()
        || ! isFinitePositive (targetSweep.definition.sampleRate)
        || markerSweep.definition.sampleRate != targetSweep.definition.sampleRate
        || ! std::isfinite (settings.driftRejectPpm) || settings.driftRejectPpm < 0.0
        || settings.driftRejectPpm > 1000.0 || ! std::isfinite (settings.maximumRouteSeconds)
        || settings.maximumRouteSeconds < 0.0
        || ! std::all_of (recording.begin(), recording.end(), [] (float x) { return std::isfinite (x); }))
        return fail ("Independent microphone recovery requires a complete finite capture and two timing markers.");

    const auto sampleRate = targetSweep.definition.sampleRate;
    const auto expectedSpan = (double) schedule.postMarkerStartSample - schedule.preMarkerStartSample;
    const auto margin = std::max (2, (int) std::ceil (schedule.totalCaptureSamples * settings.driftRejectPpm * 1.0e-6));
    const auto route = secondsToSamples (settings.maximumRouteSeconds, sampleRate);
    if (route < 0 || route > std::numeric_limits<int>::max() - margin)
        return fail ("Independent microphone route-latency bounds are invalid.");
    BrirMeasurementProcessor::SweepArrivalSearchSettings search;
    search.minimumRouteDelaySamples = -margin;
    search.maximumRouteDelaySamples = route + margin;
    search.minimumSnrDb = settings.minimumSnrDb;
    search.minimumCompetingPeakSeparationDb = settings.minimumCompetingPeakSeparationDb;
    search.minimumCompetingPeakExclusionSeconds = settings.minimumCompetingPeakExclusionSeconds;
    const detail::CommonClockSampler interpolator (1.0);
    struct Markers { bool valid = false; double pre = 0.0, post = 0.0; juce::String error; };
    const auto markers = [&] (const std::vector<float>& samples)
    {
        Markers found;
        std::vector<float> response;
        const auto detected = BrirMeasurementProcessor::detectSweepArrivals (
            samples, markerSweep,
            { schedule.preMarkerStartSample, schedule.postMarkerStartSample }, search, &response);
        if (detected.size() != 2)
        { found.error = "Both strict timing markers are required for clock recovery."; return found; }
        const auto& pre = detected[0]; const auto& post = detected[1];
        if (! pre.valid || ! post.valid || pre.ambiguousPeak || post.ambiguousPeak
            || pre.confidence <= 0.0 || post.confidence <= 0.0)
        { found.error = ! pre.valid ? arrivalFailure ("Pre", pre) : arrivalFailure ("Post", post); return found; }
        const auto refine = [&] (double centre)
        {
            if (centre < 33.0 || centre + 34.0 >= (double) response.size())
                return std::numeric_limits<double>::quiet_NaN();
            const auto sign = response[(size_t) centre] >= 0.0f ? 1.0 : -1.0;
            double lo = centre - 0.75, hi = centre + 0.75;
            for (int iteration = 0; iteration < 32; ++iteration)
            {
                const auto a = lo + (hi - lo) / 3.0, b = hi - (hi - lo) / 3.0;
                if (sign * interpolator.sample (response, a) < sign * interpolator.sample (response, b)) lo = a;
                else hi = b;
            }
            return 0.5 * (lo + hi);
        };
        // The two markers are identical. A bandpass impulse has adjacent lobes
        // of opposite polarity: its largest discrete sample can switch lobes
        // with the ADC sampling phase. Estimate the span from the same signed
        // waveform in both markers, not from two independent peak magnitudes.
        found.pre = refine (pre.detectedSample);
        constexpr int halfWindow = 64, searchRadius = 8;
        const auto first = (int) pre.detectedSample, second = (int) post.detectedSample;
        if (first < halfWindow || second < halfWindow + searchRadius + 33
            || second + halfWindow + searchRadius + 34 >= (int) response.size())
        { found.error = "Timing markers lack correlation support."; return found; }
        const auto similarity = [&] (double offset)
        {
            double cross = 0.0, powerA = 0.0, powerB = 0.0;
            for (int i = -halfWindow; i <= halfWindow; ++i)
            {
                const double a = response[(size_t) (first + i)];
                const double b = interpolator.sample (response, second + i + offset);
                cross += a * b; powerA += a * a; powerB += b * b;
            }
            return cross / std::max (1.e-30, std::sqrt (powerA * powerB));
        };
        int best = 0;
        double score = similarity (0.0);
        for (int lag = -searchRadius; lag <= searchRadius; ++lag)
        {
            const double candidate = similarity ((double) lag);
            if (candidate > score) { score = candidate; best = lag; }
        }
        double left = best - 0.75, right = best + 0.75;
        for (int iteration = 0; iteration < 25; ++iteration)
        {
            const auto a = left + (right - left) / 3.0, b = right - (right - left) / 3.0;
            if (similarity (a) < similarity (b)) left = a;
            else right = b;
        }
        const auto offset = 0.5 * (left + right);
        if (std::abs (offset) >= searchRadius || similarity (offset) < 0.9)
        { found.error = "The two reference marker waveforms do not match."; return found; }
        found.post = found.pre + (second - first) + offset;
        found.valid = std::isfinite (found.pre) && std::isfinite (found.post) && found.post > found.pre;
        if (! found.valid) found.error = "Timing markers lack finite interpolation support.";
        return found;
    };
    const auto original = markers (recording);
    if (! original.valid) return fail (original.error);
    auto ratio = (original.post - original.pre) / expectedSpan;
    result.originalClockDriftPpm = (ratio - 1.0) * 1.0e6;
    if (! isFinitePositive (ratio) || std::abs (result.originalClockDriftPpm) > settings.driftRejectPpm)
        return fail ("Independent microphone clock drift exceeds the rejection threshold.");
    // Less than .001 sample over the marker baseline is numerical noise, not
    // permission to filter an otherwise exact common-clock recording.
    if (std::abs ((ratio - 1.0) * expectedSpan) < 0.001) ratio = 1.0;
    if (ratio == 1.0)
        result.recording = recording;
    else
    {
        // Convolution peaks at N-1; the mono deconvolver removes floor((N-1)/2).
        // The remaining delay is ceil((N-1)/2), including even-length sweeps.
        const auto inverseLatency = (int) markerSweep.inverseFilter.size() / 2;
        const auto anchor = original.pre - inverseLatency; // native capture coordinate, NOT deconvolution coordinate
        const auto position = [anchor, ratio] (double n) { return anchor + (n - anchor) * ratio; };
        // Only transaction-edge silence can need padding. Every marker/target
        // and its full route guard must retain the complete sinc support.
        const auto usefulFirst = (double) schedule.preMarkerStartSample + markerSweep.definition.preRollSamples;
        const auto usefulLast = (double) schedule.postMarkerStartSample + markerSweep.playbackSignal.size() + route;
        if (position (usefulFirst) < 32.0 || position (usefulLast) + 33.0 >= (double) recording.size())
            return fail ("Independent microphone capture lacks full affine interpolation support.");
        result.nativeAnchor = anchor;
        result.nativeRateRatio = ratio;
        result.recording = sampleOnOutputClock (recording, anchor, ratio);
        result.applied = true;
    }
    const auto corrected = markers (result.recording);
    if (! corrected.valid) return fail ("Clock-corrected " + corrected.error);
    result.residualClockDriftPpm = ((corrected.post - corrected.pre) / expectedSpan - 1.0) * 1.0e6;
    if (! std::isfinite (result.residualClockDriftPpm) || std::abs (result.residualClockDriftPpm) > 2.0)
        return fail ("Clock-corrected markers do not validate one affine clock map (residual > 2 ppm).");
    result.timing = analyseAcousticTiming (result.recording, markerSweep, targetSweep, schedule, settings);
    if (result.timing.status != AcousticTimingStatus::valid && result.timing.status != AcousticTimingStatus::referenceAligned)
        return fail ("Clock-corrected target timing: " + result.timing.failureReason);
    // Retain sub-sample marker coordinates in the corrected clock rather than
    // reintroducing a one-sample integer span error into relative propagation.
    result.timing.pre.detectedSample = corrected.pre;
    result.timing.post.detectedSample = corrected.post;
    result.timing.pre.routeLatencySamples = corrected.pre - result.timing.pre.expectedEventSample;
    result.timing.post.routeLatencySamples = corrected.post - result.timing.post.expectedEventSample;
    const auto correctedRatio = (corrected.post - corrected.pre) / expectedSpan;
    const auto expectedReference = corrected.pre + correctedRatio
        * (result.timing.target.expectedEventSample - result.timing.pre.expectedEventSample);
    result.timing.referenceOriginSample = expectedReference - schedule.targetStartSample;
    if (result.timing.status == AcousticTimingStatus::valid)
    {
        result.timing.relativeDelaySamples = result.timing.target.detectedSample - expectedReference;
        result.timing.relativeDelayMs = result.timing.relativeDelaySamples * 1000.0 / sampleRate;
    }
    result.timing.clockDriftAvailable = true;
    result.timing.clockDriftPpm = result.originalClockDriftPpm;
    if (result.timing.warning.isNotEmpty()) result.timing.warning += " ";
    if (std::abs (result.originalClockDriftPpm) > settings.driftWarningPpm)
        result.timing.warning += "Clock drift exceeds the warning threshold. ";
    result.timing.warning += "Native independent microphone: one offline affine clock recovery; original drift "
        + juce::String (result.originalClockDriftPpm, 3) + " ppm, residual "
        + juce::String (result.residualClockDriftPpm, 3) + " ppm. Physical reference arrival retained; not a device-latency certification.";
    return result;
}

juce::String toDisplayString (AcousticTimingStatus status)
{
    switch (status)
    {
        case AcousticTimingStatus::legacyUnknown: return "Unknown (legacy measurement)";
        case AcousticTimingStatus::valid:         return "Valid";
        case AcousticTimingStatus::invalid:       return "Invalid";
        case AcousticTimingStatus::unavailable:   return "Unavailable";
        case AcousticTimingStatus::referenceAligned: return "Reference aligned (distance unknown)";
    }
    return "Unavailable";
}
} // namespace xtc::measurements
