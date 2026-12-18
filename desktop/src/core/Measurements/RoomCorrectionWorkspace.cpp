#include "RoomCorrectionWorkspace.h"

#include "Measurements/OmnidirectionalMeasurementPolicy.h"

#include <algorithm>
#include <cmath>

namespace xtc::measurements
{
namespace
{
int correctionAnalysisSize (const MeasurementPath& path,
                            const CorrectionSettings& settings) noexcept
{
    const auto boundedFirLength = juce::jlimit (256, 16384, settings.firLength);
    const auto boundedImpulseLength = (int) std::min (
        path.impulseSamples.size(), (size_t) (1 << 27));
    auto required = std::max ({ 4096, boundedFirLength * 4,
                                boundedImpulseLength * 2 });
    auto result = 1;
    while (result < required && result < (1 << 29))
        result <<= 1;
    return result;
}

bool normaliseCorrectionCurtains (CorrectionSettings& settings,
                                  const MeasurementPath& path) noexcept
{
    if (! std::isfinite (path.sampleRate) || path.sampleRate <= 0.0)
        return false;

    const auto fftSize = correctionAnalysisSize (path, settings);
    const auto binWidthHz = path.sampleRate / (double) fftSize;
    const auto highLimitHz = path.sampleRate * 0.45;
    if (! std::isfinite (binWidthHz) || binWidthHz <= 0.0
        || ! std::isfinite (highLimitHz) || highLimitHz <= 20.0)
        return false;

    const auto lowMaximumHz = std::max (10.0, highLimitHz - binWidthHz);
    const auto requestedLowHz = std::isfinite (settings.correctionLowHz)
        ? settings.correctionLowHz : 20.0;
    const auto normalisedLowHz = juce::jlimit (
        10.0, lowMaximumHz, requestedLowHz);
    const auto highMinimumHz = std::max (20.0, normalisedLowHz + binWidthHz);
    if (highMinimumHz > highLimitHz)
        return false;
    const auto requestedHighHz = std::isfinite (settings.correctionHighHz)
        ? settings.correctionHighHz : highLimitHz;
    const auto normalisedHighHz = juce::jlimit (
        highMinimumHz, highLimitHz, requestedHighHz);
    const auto changed = settings.correctionLowHz != normalisedLowHz
                      || settings.correctionHighHz != normalisedHighHz;
    settings.correctionLowHz = normalisedLowHz;
    settings.correctionHighHz = normalisedHighHz;
    return changed;
}

bool sameEffectiveFrequencyCalibration (
    const MicrophoneCalibrationState& left,
    const MicrophoneCalibrationState& right)
{
    if (! left.applyFrequencyResponse && ! right.applyFrequencyResponse)
        return true;
    if (left.applyFrequencyResponse != right.applyFrequencyResponse
        || ! left.profile.has_value() || ! right.profile.has_value())
        return false;
    return left.profile->points == right.profile->points
        && left.profile->convention == right.profile->convention;
}
} // namespace

void RoomCorrectionWorkspace::stageApply(juce::String requestId, Snapshot value)
{
    pendingAppliedId = std::move(requestId); pendingApplied = std::move(value);
}
void RoomCorrectionWorkspace::completeApply(const juce::String& requestId)
{
    if (pendingApplied && requestId == pendingAppliedId) {
        applied = std::move(pendingApplied); pendingApplied.reset();
        appliedId = requestId; verification.reset(); publishChange();
    }
}
void RoomCorrectionWorkspace::setVerificationSnapshot(Snapshot value, juce::String revision)
{
    verification = std::move(value); verificationAppliedId = std::move(revision); publishChange();
}
void RoomCorrectionWorkspace::restoreRuntimeSnapshots(std::optional<Snapshot> a, std::optional<Snapshot> v, juce::String revision)
{
    applied = std::move(a); verification = std::move(v); appliedId = std::move(revision);
    pendingApplied.reset(); pendingAppliedId.clear(); publishChange();
}

bool RoomCorrectionWorkspace::replaceTarget (MeasurementTargetKey target,
                                             std::vector<MeasurementPath> replacement,
                                             juce::String& error)
{
    auto candidate = results;
    const auto nextRevision = workspaceRevision + 1;
    for (auto& path : replacement)
        path.analysisRevision = nextRevision;
    if (! candidate.replaceTarget (target, std::move (replacement), error))
        return false;

    results = std::move (candidate);
    workspaceRevision = nextRevision;
    ++measurementContextRevision;
    reconcileDesignEntries();
    if (! targetCurveInitialised)
    {
        const auto& paths = results.pathsInDisplayOrder();
        const auto seed = std::find_if (
            paths.begin(), paths.end(),
            [] (const auto& path)
            {
                return omnidirectionalPolicyForRole (path.outputRole).allowCorrection
                    && ! path.impulseSamples.empty();
            });
        if (seed != paths.end())
        {
            const auto defaults = CorrectionSettings {};
            const auto correctionHighHz = std::min (
                defaults.correctionHighHz, seed->sampleRate * 0.45);
            if (const auto level = estimateDefaultCorrectionTargetLevel (
                    seed->impulseSamples,
                    seed->sampleRate,
                    defaults.correctionLowHz,
                    correctionHighHz,
                    &micCalibration);
                level.has_value())
            {
                targetCurve = TargetCurveModel::makeFlat();
                targetCurve.targetLevelDb = *level;
                targetCurveInitialised = true;
            }
        }
    }
    for (auto& entry : designEntries)
        if (entry.key.target == target)
            entry.restrictedRoleAuthorised = false;
    publishPlotChange();
    return true;
}

void RoomCorrectionWorkspace::clearTarget (MeasurementTargetKey target)
{
    results.clearTarget (target);
    ++workspaceRevision;
    ++measurementContextRevision;
    reconcileDesignEntries();
    publishPlotChange();
}

void RoomCorrectionWorkspace::setMeasurementInputIdentity(juce::String identity)
{
    if (inputIdentity == identity) return;
    const bool changed = inputIdentity.isNotEmpty();
    inputIdentity=std::move(identity);
    if(changed) beginNewMeasurementPosition(); else publishChange();
}

void RoomCorrectionWorkspace::beginNewMeasurementPosition()
{
    positionId = juce::Uuid().toString();
    ++workspaceRevision;
    ++measurementContextRevision;
    clearDesignPreviews();
    publishPlotChange();
}

void RoomCorrectionWorkspace::clear()
{
    results.clear();
    stagedWorkflow = juce::var();
    designEntries.clear();
    targetCurve = TargetCurveModel::makeFlat();
    targetCurveInitialised = false;
    technicalSuggestionPending = false;
    micCalibration = {};
    ++workspaceRevision;
    ++measurementContextRevision;
    publishPlotChange();
}

bool RoomCorrectionWorkspace::replaceSnapshot (Snapshot replacement,
                                               juce::String& error)
{
    juce::String calibrationError;
    if (! replacement.microphoneCalibration.isValid (calibrationError))
    {
        error = "Project microphone calibration is invalid: "
              + calibrationError;
        return false;
    }

    if (replacement.targetCurveInitialised)
    {
        std::string targetError;
        if (! TargetCurveModel::validateAndNormalize (
                replacement.targetCurve, targetError))
        {
            error = "Project target is invalid: " + juce::String (targetError);
            return false;
        }
    }

    ++replacementEpoch;
    stagedWorkflow = replacement.stagedWorkflow;
    inputIdentity = replacement.measurementInputIdentity;
    positionId = replacement.measurementPositionId.isNotEmpty() ? replacement.measurementPositionId : juce::Uuid().toString();
    results = std::move (replacement.measurements);
    designEntries = std::move (replacement.designs);
    for (auto& entry : designEntries)
        entry.restrictedRoleAuthorised = false;
    targetCurve = std::move (replacement.targetCurve);
    targetCurveInitialised = replacement.targetCurveInitialised;
    micCalibration = std::move (replacement.microphoneCalibration);
    ++workspaceRevision;
    ++measurementContextRevision;
    reconcileDesignEntries();
    technicalSuggestionPending = false;
    error.clear();
    publishPlotChange();
    return true;
}

bool RoomCorrectionWorkspace::replaceSnapshotIfUnchanged (
    Snapshot replacement,
    std::uint64_t expectedChangeRevision,
    juce::String& error)
{
    if (workspaceChangeRevision != expectedChangeRevision)
    {
        error = "The Room Correction workspace changed while the project was opening.";
        return false;
    }

    return replaceSnapshot (std::move (replacement), error);
}

bool RoomCorrectionWorkspace::setPathFlags (MeasurementPathKey key,
                                            bool visible,
                                            bool selectedForExport)
{
    auto* path = results.findPath (key);
    if (path == nullptr)
        return false;
    if (path->visible == visible && path->selectedForExport == selectedForExport)
        return true;
    path->visible = visible;
    path->selectedForExport = selectedForExport;
    publishChange();
    return true;
}

bool RoomCorrectionWorkspace::setPathWindow (MeasurementPathKey key,
                                             ImpulseWindowSettings settings)
{
    auto* path = results.findPath (key);
    if (path == nullptr)
        return false;
    path->impulseWindow = settings;
    path->analysisRevision = ++workspaceRevision;
    ++measurementContextRevision;
    if (auto* design = findDesign (measurementPathStableId (key)))
        design->preview.reset();
    publishPlotChange();
    return true;
}

bool RoomCorrectionWorkspace::setTargetCurve (TargetCurveModel replacement,
                                              juce::String& error)
{
    std::string targetError;
    if (! TargetCurveModel::validateAndNormalize (replacement, targetError))
    {
        error = juce::String (targetError);
        return false;
    }
    if (targetCurveInitialised && targetCurve == replacement)
    {
        error.clear();
        return true;
    }

    targetCurve = std::move (replacement);
    targetCurveInitialised = true;
    for (auto& entry : designEntries)
        entry.preview.reset();
    ++workspaceRevision;
    error.clear();
    publishPlotChange();
    return true;
}

bool RoomCorrectionWorkspace::setMicrophoneCalibration (
    MicrophoneCalibrationState replacement,
    juce::String& error)
{
    if (! replacement.isValid (error))
        return false;
    if (micCalibration == replacement)
    {
        error.clear();
        return true;
    }

    const auto frequencyResponseChanged =
        ! sameEffectiveFrequencyCalibration (micCalibration, replacement);
    micCalibration = std::move (replacement);
    if (frequencyResponseChanged)
    {
        for (auto& entry : designEntries)
            entry.preview.reset();
        ++workspaceRevision;
    }
    error.clear();
    if (frequencyResponseChanged)
        publishPlotChange();
    else
        publishChange();
    return true;
}

RoomCorrectionWorkspace::Snapshot RoomCorrectionWorkspace::snapshot() const
{
    return {
        results,
        designEntries,
        targetCurve,
        targetCurveInitialised,
        micCalibration,
        workspaceRevision,
        measurementContextRevision,
        workspacePlotRevision,
        positionId,
        inputIdentity,
        stagedWorkflow
    };
}

RoomCorrectionDesignEntry* RoomCorrectionWorkspace::findDesign (
    const juce::String& stableId) noexcept
{
    const auto found = std::find_if (
        designEntries.begin(), designEntries.end(),
        [&stableId] (const auto& entry) { return entry.stableId == stableId; });
    return found != designEntries.end() ? &*found : nullptr;
}

const RoomCorrectionDesignEntry* RoomCorrectionWorkspace::findDesign (
    const juce::String& stableId) const noexcept
{
    const auto found = std::find_if (
        designEntries.begin(), designEntries.end(),
        [&stableId] (const auto& entry) { return entry.stableId == stableId; });
    return found != designEntries.end() ? &*found : nullptr;
}

bool RoomCorrectionWorkspace::setDesignSettings (const juce::String& stableId,
                                                 CorrectionSettings settings)
{
    auto* entry = findDesign (stableId);
    if (entry == nullptr)
        return false;
    if (const auto* path = results.findPath (entry->key))
    {
        normaliseCorrectionCurtains (settings, *path);
        if (path->acousticTiming.status == AcousticTimingStatus::referenceAligned)
            settings.conditioningMode = CorrectionConditioningMode::referenceAligned;
        else if (settings.conditioningMode == CorrectionConditioningMode::referenceAligned)
            settings.conditioningMode = CorrectionConditioningMode::stable;
    }
    if (entry->settings == settings)
        return true;
    entry->settings = std::move (settings);
    entry->preview.reset();
    ++workspaceRevision;
    publishPlotChange();
    return true;
}

bool RoomCorrectionWorkspace::setDesignIncluded (const juce::String& stableId,
                                                 bool included)
{
    auto* entry = findDesign (stableId);
    if (entry == nullptr)
        return false;
    if (entry->included == included)
        return true;
    entry->included = included;
    ++workspaceRevision;
    for (auto& design : designEntries) design.preview.reset();
    publishPlotChange();
    return true;
}

bool RoomCorrectionWorkspace::setRestrictedRoleAuthorised (
    const juce::String& stableId,
    bool authorised)
{
    auto* entry = findDesign (stableId);
    if (entry == nullptr)
        return false;
    if (entry->restrictedRoleAuthorised == authorised)
        return true;
    entry->restrictedRoleAuthorised = authorised;
    publishChange();
    return true;
}

bool RoomCorrectionWorkspace::setDesignPreview (
    const juce::String& stableId,
    RoomCorrectionDesignPreview preview)
{
    auto* entry = findDesign (stableId);
    if (entry == nullptr)
        return false;
    entry->preview = std::move (preview);
    publishPlotChange();
    return true;
}

void RoomCorrectionWorkspace::clearDesignPreviews()
{
    const auto hadPreview = std::any_of (
        designEntries.begin(), designEntries.end(),
        [] (const auto& entry) { return entry.preview.has_value(); });
    if (! hadPreview)
        return;
    for (auto& entry : designEntries)
        entry.preview.reset();
    ++workspaceRevision;
    publishPlotChange();
}

void RoomCorrectionWorkspace::reconcileDesignEntries()
{
    const auto& paths = results.pathsInDisplayOrder();
    designEntries.erase (
        std::remove_if (
            designEntries.begin(), designEntries.end(),
            [&paths] (const auto& entry)
            {
                return std::none_of (
                    paths.begin(), paths.end(),
                    [&entry] (const auto& path)
                    {
                        return measurementPathStableId (path.key) == entry.stableId;
                    });
            }),
        designEntries.end());

    for (const auto& path : paths)
    {
        const auto stableId = measurementPathStableId (path.key);
        auto* entry = findDesign (stableId);
        if (entry == nullptr)
        {
            auto created = RoomCorrectionDesignEntry { path.key, stableId };
            created.settings.conditioningMode = path.acousticTiming.status == AcousticTimingStatus::referenceAligned
                ? CorrectionConditioningMode::referenceAligned : CorrectionConditioningMode::stable;
            created.settings.maximumCutDb = stableDefaultMaximumCutDb;
            created.settings.technicalTarget = ! targetCurveInitialised
                || (targetCurve.tiltDbPerOctave == 0.0 && ! targetCurve.bassShelf.enabled
                    && targetCurve.manualOffsets.empty());
            if (created.settings.technicalTarget)
            {
                created.settings.firLength = 4096;
                created.settings.correctionHighHz = 200.0;
                created.settings.maximumBoostDb = 3.0;
                technicalSuggestionPending = true;
            }
            normaliseCorrectionCurtains (created.settings, path);
            designEntries.push_back (std::move (created));
            continue;
        }
        const auto referenceAligned = path.acousticTiming.status == AcousticTimingStatus::referenceAligned;
        if (referenceAligned || entry->settings.conditioningMode == CorrectionConditioningMode::referenceAligned)
            entry->settings.conditioningMode = referenceAligned ? CorrectionConditioningMode::referenceAligned
                                                               : CorrectionConditioningMode::stable;
        if (normaliseCorrectionCurtains (entry->settings, path))
        {
            entry->preview.reset();
        }
        if (entry->preview && entry->preview->sourceRevision != path.analysisRevision)
            entry->preview.reset();
    }
}

void RoomCorrectionWorkspace::publishChange()
{
    ++workspaceChangeRevision;
    sendChangeMessage();
}

void RoomCorrectionWorkspace::publishPlotChange()
{
    ++workspacePlotRevision;
    publishChange();
}
} // namespace xtc::measurements
