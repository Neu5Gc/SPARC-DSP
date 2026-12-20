#pragma once

#include "Measurements/MeasurementResultSet.h"
#include "Measurements/MicrophoneCalibrationProfile.h"
#include "Measurements/OmnidirectionalCorrectionDesigner.h"
#include "Measurements/RoomCorrectionTargetCurve.h"

#include <cstdint>
#include <optional>
#include <vector>

namespace xtc::measurements
{
struct RoomCorrectionDesignPreview
{
    std::uint64_t sourceRevision = 0;
    double appliedDelayMs = 0.0;
    CorrectionDesignResult design;
    double appliedGainDb = 0.0;
    bool composedStages = false;
};

struct RoomCorrectionDesignEntry
{
    MeasurementPathKey key;
    juce::String stableId;
    CorrectionSettings settings;
    bool included = true;
    bool restrictedRoleAuthorised = false;
    std::optional<RoomCorrectionDesignPreview> preview;
};

/** Message-thread workspace shared by Room Correction Measurements and Filter
    Design. Async jobs must work from copies returned by snapshot(). */
class RoomCorrectionWorkspace final : public juce::ChangeBroadcaster
{
public:
    struct Snapshot
    {
        MeasurementResultSet measurements;
        std::vector<RoomCorrectionDesignEntry> designs;
        TargetCurveModel targetCurve;
        bool targetCurveInitialised = false;
        MicrophoneCalibrationState microphoneCalibration;
        std::uint64_t revision = 0;
        // Changes only when measurement samples/window identity changes. This
        // keeps FFT cache identity independent from target/UI edits.
        std::uint64_t measurementContextRevision = 0;
        // Changes only when Correction plot input changes. Project/UI metadata
        // such as Ready to Apply does not invalidate the plot cache.
        std::uint64_t plotRevision = 0;
        juce::String measurementPositionId;
        juce::String measurementInputIdentity;
        juce::var stagedWorkflow;
    };

    void setStagedWorkflow (juce::var value) { stagedWorkflow = std::move (value); publishChange(); }
    const juce::var& getStagedWorkflow() const noexcept { return stagedWorkflow; }
    const juce::String& measurementPositionId() const noexcept { return positionId; }
    void beginNewMeasurementPosition();
    const juce::String& measurementInputIdentity() const noexcept { return inputIdentity; }
    void setMeasurementInputIdentity(juce::String identity);
    std::uint64_t replacementGeneration() const noexcept { return replacementEpoch; }

    void stageApply(juce::String requestId, Snapshot snapshot);
    void completeApply(const juce::String& requestId);
    const std::optional<Snapshot>& appliedSnapshot() const noexcept { return applied; }
    const std::optional<Snapshot>& verificationSnapshot() const noexcept { return verification; }
    const juce::String& appliedRevision() const noexcept { return appliedId; }
    void setVerificationSnapshot(Snapshot value, juce::String revision);
    void restoreRuntimeSnapshots(std::optional<Snapshot> appliedValue, std::optional<Snapshot> verificationValue, juce::String revision);
    bool replaceTarget (MeasurementTargetKey,
                        std::vector<MeasurementPath>,
                        juce::String& error);
    void clearTarget (MeasurementTargetKey);
    void clear();
    bool replaceSnapshot (Snapshot, juce::String& error);
    /** Installs a loaded project only if no workspace mutation occurred while
        the asynchronous load was in flight. */
    bool replaceSnapshotIfUnchanged (Snapshot,
                                     std::uint64_t expectedChangeRevision,
                                     juce::String& error);

    bool setPathFlags (MeasurementPathKey, bool visible, bool selectedForExport);
    bool setPathWindow (MeasurementPathKey, ImpulseWindowSettings);
    bool setTargetCurve (TargetCurveModel, juce::String& error);
    bool setMicrophoneCalibration (MicrophoneCalibrationState,
                                   juce::String& error);

    const MeasurementResultSet& measurementResults() const noexcept { return results; }
    // Read-only message-thread UI queries must not copy stored impulse/FIR data.
    // Background work must continue to use an owning snapshot().
    const std::vector<RoomCorrectionDesignEntry>& designEntriesForUi() const noexcept { return designEntries; }
    const TargetCurveModel& sharedTargetCurve() const noexcept { return targetCurve; }
    const MicrophoneCalibrationState& microphoneCalibration() const noexcept
    {
        return micCalibration;
    }
    bool hasInitialisedTargetCurve() const noexcept { return targetCurveInitialised; }
    std::uint64_t measurementRevision() const noexcept { return measurementContextRevision; }
    std::uint64_t revision() const noexcept { return workspaceRevision; }
    /** Monotonic identity for every published mutation, including UI/project
        metadata that does not invalidate correction analysis. */
    std::uint64_t changeRevision() const noexcept { return workspaceChangeRevision; }
    std::uint64_t plotRevision() const noexcept { return workspacePlotRevision; }
    Snapshot snapshot() const;
    bool needsTechnicalSuggestion() const noexcept { return technicalSuggestionPending; }
    void dismissTechnicalSuggestion() noexcept { technicalSuggestionPending = false; }

    RoomCorrectionDesignEntry* findDesign (const juce::String& stableId) noexcept;
    const RoomCorrectionDesignEntry* findDesign (const juce::String& stableId) const noexcept;
    bool setDesignSettings (const juce::String&, CorrectionSettings);
    bool setDesignIncluded (const juce::String&, bool);
    bool setRestrictedRoleAuthorised (const juce::String&, bool);
    bool setDesignPreview (const juce::String&, RoomCorrectionDesignPreview);
    void clearDesignPreviews();

private:
    void reconcileDesignEntries();
    void publishChange();
    void publishPlotChange();

    std::optional<Snapshot> applied, verification, pendingApplied;
    juce::String appliedId, pendingAppliedId, verificationAppliedId;
    juce::String inputIdentity;
    std::uint64_t replacementEpoch = 0;
    juce::String positionId = juce::Uuid().toString();
    bool technicalSuggestionPending = false;
    juce::var stagedWorkflow;
    MeasurementResultSet results;
    std::vector<RoomCorrectionDesignEntry> designEntries;
    TargetCurveModel targetCurve;
    bool targetCurveInitialised = false;
    MicrophoneCalibrationState micCalibration;
    std::uint64_t workspaceRevision = 0;
    std::uint64_t measurementContextRevision = 0;
    std::uint64_t workspaceChangeRevision = 0;
    std::uint64_t workspacePlotRevision = 0;
};
} // namespace xtc::measurements
