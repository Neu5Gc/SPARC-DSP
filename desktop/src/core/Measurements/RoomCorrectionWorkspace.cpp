#include "RoomCorrectionWorkspace.h"

#include "Measurements/OmnidirectionalMeasurementPolicy.h"

#include <juce_cryptography/juce_cryptography.h>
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

// An installed gain passes through JSON text, so its last digits can differ.
bool sameGain (double a, double b) { return std::abs (a - b) < 1.0e-6; }

juce::String outputFilter (const OutputChannelConfig& output)
{
    return output.convolution.mode == InputConvolutionMode::off ? juce::String()
        : output.convolution.filePath + "|" + juce::String (output.convolution.sourceChannelIndex);
}

// Projects can re-home the WAV. Identify the mono float samples written by
// exportCorrectionFilter, independent of the asset path and INFO metadata.
juce::String firIdentity (const float* samples, int count, double sampleRate)
{
    return juce::String (sampleRate) + ":" + juce::SHA256 (samples, (size_t) count * sizeof (float)).toHexString();
}

bool matchesInstalledFir (const juce::var& item, const OutputChannelConfig& output)
{
    // In-memory gain-only snapshots have no FIR. Persisted records without
    // an identity are discarded on restore, before a row can be associated.
    if (! item.hasProperty ("firIdentity")) return true;
    const auto& filter = output.convolution;
    if (filter.mode != InputConvolutionMode::customFile || filter.sourceChannelIndex > 0
        || ! juce::File::isAbsolutePath (filter.filePath)) return false;
    auto stream = juce::File (filter.filePath).createInputStream();
    if (! stream) return false;
    std::unique_ptr<juce::AudioFormatReader> reader (juce::WavAudioFormat().createReaderFor (stream.release(), true));
    if (! reader || reader->numChannels != 1 || ! reader->usesFloatingPointData || reader->bitsPerSample != 32
        || reader->lengthInSamples <= 0 || reader->lengthInSamples > 65536) return false;
    juce::AudioBuffer<float> samples (1, (int) reader->lengthInSamples);
    return reader->read (&samples, 0, samples.getNumSamples(), 0, true, false)
        && firIdentity (samples.getReadPointer (0), samples.getNumSamples(), reader->sampleRate) == item["firIdentity"].toString();
}

/** The row of a stored gain, or -1. */
int storedGainRow (const juce::var& item, const RoutingState& routing)
{
    // The rows move when a device lists its ports in another order. Two equal names are ambiguous.
    const auto position = item["position"].toString();
    const auto rows = (int) routing.outputChannels.size();
    const auto named = [&] (int row) { return routing.outputChannels[(size_t) row].speakerPosition == position; };
    const auto stored = item["output"];
    if (! stored.isInt()) return -1;
    if (juce::isPositiveAndBelow ((int) stored, rows) && named ((int) stored)) return (int) stored;
    int row = -1;
    for (int i = 0; position.isNotEmpty() && i < rows; ++i)
        if (named (i)) { if (row >= 0) return -1; row = i; }
    return row;
}
} // namespace

void RoomCorrectionWorkspace::stageApply(juce::String requestId, Snapshot value)
{
    pendingAppliedId = std::move(requestId); pendingApplied = std::move(value);
}
void RoomCorrectionWorkspace::discardPendingApply (const juce::String& requestId)
{
    if (pendingAppliedId != requestId) return;
    pendingApplied.reset();
    pendingAppliedId.clear();
}
void RoomCorrectionWorkspace::recordOutputGains(Snapshot& applying, const RoutingState& user) const
{
    juce::Array<juce::var> gains;
    for (const auto& entry : applying.designs)
    {
        const auto output = entry.key.target.logicalIndex;
        if (! entry.included || ! entry.preview || entry.key.target.domain != MeasurementTargetDomain::hardwareOutput
            || ! juce::isPositiveAndBelow (output, (int) user.outputChannels.size())) continue;
        auto* item = new juce::DynamicObject();
        item->setProperty ("output", output);
        item->setProperty ("position", user.outputChannels[(size_t) output].speakerPosition);
        item->setProperty ("user", user.outputChannels[(size_t) output].dsp.gainDb);
        item->setProperty ("installed", entry.preview->appliedGainDb);
        const auto& design = entry.preview->design;
        if (! design.impulseResponse.empty())
            item->setProperty ("firIdentity", firIdentity (design.impulseResponse.data(),
                (int) design.impulseResponse.size(), design.sampleRate));
        gains.add (juce::var (item));
    }
    if (const auto* earlier = applied ? applied->stagedWorkflow["outputGains"].getArray() : nullptr)
        for (const auto& item : *earlier)
            if (std::none_of (gains.begin(), gains.end(), [&item] (const auto& x)
                { return x["output"] == item["output"]
                    || (item["position"].toString().isNotEmpty() && x["position"] == item["position"]); }))
                gains.add (item);
    // The live recipe shares this object, so change a copy.
    applying.stagedWorkflow = applying.stagedWorkflow.isObject() ? applying.stagedWorkflow.clone() : juce::var (new juce::DynamicObject());
    applying.stagedWorkflow.getDynamicObject()->setProperty ("outputGains", gains);
}

bool RoomCorrectionWorkspace::hasUnobservedFilter (int output) const
{
    // A partial apply may carry forward older gain records. Only the new
    // filters are known to have been present without a routing observation.
    return appliedAwaitingFollow && applied
        && std::any_of (applied->designs.begin(), applied->designs.end(), [output] (const auto& entry)
        {
            return entry.included && entry.preview && ! entry.preview->design.impulseResponse.empty()
                && entry.key.target.domain == MeasurementTargetDomain::hardwareOutput
                && entry.key.target.logicalIndex == output;
        });
}

RoutingState RoomCorrectionWorkspace::withUserGains(RoutingState routing) const
{
    const auto* stored = applied ? applied->stagedWorkflow["outputGains"].getArray() : nullptr;
    if (stored == nullptr) return routing;
    const auto live = routing.outputChannels;
    for (const auto& item : *stored)
    {
        const auto user = item["user"], installed = item["installed"];
        const auto number = [] (const juce::var& v) { return v.isDouble() || v.isInt() || v.isInt64(); };
        const auto row = storedGainRow (item, routing);
        if (row < 0 || ! number (user) || ! number (installed)) continue;
        // The first observation validates content. Thereafter followOutputGains
        // tracks this exact file, including a single transition to removed.
        const auto& output = live[(size_t) row];
        const auto bound = (size_t) row < followedFilters.size() ? followedFilters[(size_t) row] : juce::String();
        const bool removedAfterApply = bound.isEmpty() && output.convolution.mode == InputConvolutionMode::off
            && row == (int) item["output"] && hasUnobservedFilter (row);
        if (! removedAfterApply
            && (bound.isEmpty() ? ! matchesInstalledFir (item, output)
                                : output.convolution.mode != InputConvolutionMode::off && outputFilter (output) != bound))
            continue;
        const auto userDb = (double) user, installedDb = (double) installed;
        // 0 dB is also the default and the reset value, so it does not tell a cut from the user's choice.
        // An unchanged number keeps its exact value.
        if (installedDb < 0.0 && std::isfinite (userDb) && userDb >= installedDb && userDb <= 24.0
            && sameGain (installedDb, live[(size_t) row].dsp.gainDb) && ! sameGain (userDb, installedDb))
            routing.outputChannels[(size_t) row].dsp.gainDb = userDb;
    }
    return routing;
}

void RoomCorrectionWorkspace::followOutputGains (const RoutingState& live, const std::vector<bool>& hidden)
{
    const auto& rows = live.outputChannels;
    const auto shown = [&] (int row)
    {
        return juce::isPositiveAndBelow (row, (int) rows.size()) && ! (row < (int) hidden.size() && hidden[(size_t) row]);
    };
    // A device with fewer outputs can leave default rows without a name.
    const auto placeholder = [&] (int row)
    { return rows[(size_t) row].speakerPosition.isEmpty() && outputFilter (rows[(size_t) row]).isEmpty(); };
    const auto before = followedFilters;
    appliedAwaitingFollow = false;
    const auto earlier = [&] (int row) { return row < (int) before.size() ? before[(size_t) row] : juce::String(); };
    followedFilters.resize (std::max (before.size(), rows.size()));
    for (int i = 0; i < (int) followedFilters.size(); ++i)
    {
        auto& filter = followedFilters[(size_t) i];
        if (shown (i) && ! placeholder (i)) { filter = outputFilter (rows[(size_t) i]); continue; }
        // The output waits for its row, unless it moved to another one.
        for (int j = 0; j < (int) rows.size(); ++j)
            if (shown (j) && earlier (j) != earlier (i) && outputFilter (rows[(size_t) j]) == earlier (i)) filter.clear();
    }

    const auto* stored = applied ? applied->stagedWorkflow["outputGains"].getArray() : nullptr;
    if (stored == nullptr) return;
    juce::Array<juce::var> kept;
    bool changed = false;
    const auto add = [&] (const juce::var& item, int row)
    {
        if (std::any_of (kept.begin(), kept.end(), [row] (const auto& x) { return (int) x["output"] == row; })) return;
        const auto& name = rows[(size_t) row].speakerPosition;
        if ((int) item["output"] == row && item["position"].toString() == name) { kept.add (item); return; }
        auto moved = item.clone();
        moved.getDynamicObject()->setProperty ("output", row);
        moved.getDynamicObject()->setProperty ("position", name);
        kept.add (moved);
        changed = true;
    };
    for (const auto& item : *stored)
    {
        if (! item.isObject() || ! item["output"].isInt() || (int) item["output"] < 0) { changed = true; continue; }
        const auto output = (int) item["output"];
        // On first observation a matching name locates the candidate WAV; if the
        // output was renamed before the first observation, fall back to exact FIR identity.
        const auto filter = earlier (output);
        auto named = filter.isEmpty() ? storedGainRow (item, live) : -1;
        if (filter.isEmpty() && item.hasProperty ("firIdentity")
            && (named < 0 || ! shown (named) || ! matchesInstalledFir (item, rows[(size_t) named])))
        {
            named = -1;
            if (shown (output) && matchesInstalledFir (item, rows[(size_t) output]))
                named = output;
            else
                for (int i = 0; i < (int) rows.size(); ++i)
                    if (shown (i) && matchesInstalledFir (item, rows[(size_t) i])) { named = i; break; }
        }
        const auto count = kept.size();
        bool found = false;
        for (int i = 0; i < (int) rows.size(); ++i)
        {
            const auto now = outputFilter (rows[(size_t) i]);
            // Another output that had this FIR before has its own entry, or lost it.
            if (now.isEmpty() || ! shown (i)
                || ! (filter.isEmpty() ? i == named : now == filter && (i == output || earlier (i) != filter))) continue;
            found = true;
            if (sameGain ((double) item["installed"], rows[(size_t) i].dsp.gainDb)
                && (filter.isNotEmpty() || matchesInstalledFir (item, rows[(size_t) i]))) add (item, i);
        }
        if (! found && (! shown (output) || (placeholder (output) && item["position"].toString().isNotEmpty()))) kept.add (item);
        changed = changed || kept.size() == count;
    }
    if (! changed) return;
    // Saved copies share this object, so change a copy.
    applied->stagedWorkflow = applied->stagedWorkflow.clone();
    applied->stagedWorkflow.getDynamicObject()->setProperty ("outputGains", kept);
}

bool RoomCorrectionWorkspace::hasUnrecordedCut (const RoutingState& live, int output) const
{
    return applied && applied->stagedWorkflow["outputGains"].isVoid()
        && juce::isPositiveAndBelow (output, (int) live.outputChannels.size())
        && outputFilter (live.outputChannels[(size_t) output]).isNotEmpty()
        && std::any_of (applied->designs.begin(), applied->designs.end(), [&] (const auto& entry)
           {
               // The combined stages install the gain the user had set.
               return entry.included && entry.preview && ! entry.preview->composedStages && entry.preview->appliedGainDb < 0.0
                   && entry.key.target.domain == MeasurementTargetDomain::hardwareOutput && entry.key.target.logicalIndex == output
                   && sameGain (entry.preview->appliedGainDb, live.outputChannels[(size_t) output].dsp.gainDb);
           });
}
void RoomCorrectionWorkspace::completeApply(const juce::String& requestId)
{
    if (pendingApplied && requestId == pendingAppliedId) {
        applied = std::move(pendingApplied); discardPendingApply (requestId); followedFilters.clear();
        appliedAwaitingFollow = true;
        appliedId = requestId; verification.reset(); publishChange();
    }
}
void RoomCorrectionWorkspace::setVerificationSnapshot(Snapshot value, juce::String revision)
{
    verification = std::move(value); verificationAppliedId = std::move(revision); publishChange();
}
void RoomCorrectionWorkspace::restoreRuntimeSnapshots(std::optional<Snapshot> a, std::optional<Snapshot> v, juce::String revision)
{
    if (const auto* gains = a ? a->stagedWorkflow["outputGains"].getArray() : nullptr)
    {
        juce::Array<juce::var> identified;
        for (const auto& item : *gains)
            if (item["firIdentity"].isString() && item["firIdentity"].toString().isNotEmpty())
                identified.add (item);
        if (identified.size() != gains->size())
        {
            a->stagedWorkflow = a->stagedWorkflow.clone();
            if (identified.isEmpty()) a->stagedWorkflow.getDynamicObject()->removeProperty ("outputGains");
            else a->stagedWorkflow.getDynamicObject()->setProperty ("outputGains", identified);
        }
    }
    applied = std::move(a); verification = std::move(v); appliedId = std::move(revision);
    followedFilters.clear(); appliedAwaitingFollow = false; pendingApplied.reset(); pendingAppliedId.clear(); publishChange();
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
                    && ! path.impulseSamples.empty()
                    && isUsableAcousticTiming (path.acousticTiming);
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
