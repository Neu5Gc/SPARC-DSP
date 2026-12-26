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
    void discardPendingApply (const juce::String& requestId);
    /** Stores the output gains the user had set next to the ones this set installs. They are part of
        the workflow data of the applied snapshot ("outputGains"), so projects keep them. Outputs
        outside this set keep their earlier entry. */
    void recordOutputGains(Snapshot& applying, const RoutingState& user) const;
    /** These outputs with the gains the user had set. A cut made by the applied set is undone while the
        output still has exactly the installed gain. Any other gain is the user's own. */
    RoutingState withUserGains(RoutingState) const;
    /** Call on every routing change. An entry stays with the output that has its installed FIR and gain,
        whatever its row or name, and is gone for good once that gain or FIR changes. A linked copy gets
        its own entry. Hidden rows do not show their stored settings now, so their entries wait.
        Publishes nothing: the routing change itself marks the project as edited. */
    void followOutputGains(const RoutingState& live, const std::vector<bool>& hidden = {});
    /** The applied set was saved without "outputGains", and this output still has the cut it installed. */
    bool hasUnrecordedCut(const RoutingState& live, int output) const;
    void completeApply(const juce::String& requestId);
    bool hasUnobservedFilter (int output) const;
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
    std::vector<juce::String> followedFilters; // The FIR of every row at the last followOutputGains().
    bool appliedAwaitingFollow = false; // True between completeApply() and the first followOutputGains().
};
} // namespace xtc::measurements
