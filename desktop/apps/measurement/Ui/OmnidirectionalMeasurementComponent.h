#pragma once

#include "../Audio/MeasurementAudioEngine.h"
#include "Capture/BrirMeasurementProcessor.h"
#include "Measurements/OmnidirectionalCorrectionDesigner.h"
#include "Measurements/MeasurementResultSet.h"
#include "Measurements/MicrophoneCalibrationProfile.h"
#include "Measurements/RoomCorrectionWorkspace.h"
#include "Measurements/MeasurementSweepPolicy.h"
#include "Persistence/AppStateStore.h"
#include "JuceIncludes.h"
#include "InlineFeatureHost.h"
#include "Common/MeasurementResultPlotComponent.h"
#include "Common/MeasurementLiveMonitorComponent.h"
#include "Common/MeasurementResultsControls.h"
#include "Common/MeasurementWorkflowHeader.h"
#include "Common/MeasurementExportJob.h"
#include "Common/MeasurementResultHandoff.h"
#include "Common/MeasurementMicrophoneSelector.h"
#include "Common/MeasurementInputMemory.h"

#include <memory>
#include <cstdint>
#include <functional>
#include <optional>
#include <vector>

namespace xtc
{
namespace measurements
{
struct RoomCorrectionTargetSnapshot;
}

class OmnidirectionalMeasurementComponent final : public juce::Component,
                                                  private juce::ChangeListener,
                                                  private juce::AsyncUpdater
{
public:
    OmnidirectionalMeasurementComponent (AppStateStore&,
                                         MeasurementAudioEngine&,
                                         std::function<void(bool)> captureLockChanged = {},
                                         std::shared_ptr<measurements::RoomCorrectionWorkspace> = {});
    ~OmnidirectionalMeasurementComponent() override;

    int getPreferredContentHeight (int width) const noexcept;
    bool handleShortcutKeyPress (const juce::KeyPress&);
    bool refreshChannelChoices();
    void stopActiveAction();
    void updateLiveLevel (float rmsDbfs, float peakDbfs, bool clipped);
    void resetLiveLevel();
    juce::String getInputDiagnosticStatus() const { return summaryLabel.getText(); }
    int getSelectedDiagnosticInputChannel() const;
    bool canExportSelectedPaths() const;
    // Told once on the message thread how an export ended. A closed save dialog
    // gives an empty message and no folder.
    using ExportReport = std::function<void (bool succeeded, juce::String message, juce::File folder)>;
    void exportSelectedPaths (ExportReport report = {});
    juce::String getInputDiagnosticAnalysisFailure() const { return lastInputAnalysisFailure; }
    void syncAudioState();
    void setOutputRoutingProvider (std::function<RoutingState()>);
    // Live confirmation of physical ports from the processor, including same-count remaps.
    std::function<bool()> outputRoutingReady;
    void setSharedSessionBusy (bool);
    void setCorrectionDesignHandoff (
        std::function<void(const measurement_ui::MeasurementHandoffIdentity&)>, std::function<bool()> blocked);
    bool isActionActive() const noexcept { return captureActive || levelCheckActive || selectedExportInFlight; }

    const std::vector<int>& getSelectedMeasurementOutputs() const noexcept { return selectedMeasurementOutputs; }
    std::vector<int> getEligibleMeasurementOutputs() const { return eligibleMeasurementOutputs(); }
    void toggleMeasurementOutputSelection (int output);
    bool isMeasurementOutputSelectionLocked() const noexcept;
    std::function<void()> onMeasurementOutputSelectionChanged;
    std::function<void(bool)> onMeasurementOutputSelectionLockChanged;
    std::function<void()> onPreferredHeightChanged;

    void paint (juce::Graphics&) override;
    bool isInlineFeatureEditorActive() const noexcept { return inlineFeatureHost.active(); }
    void resized() override;
    void visibilityChanged() override;

private:
    measurement_ui::MeasurementResultHandoffState readResultHandoff() const;
    int resultsCardHeight (int totalWidth) const;
    std::function<void(const measurement_ui::MeasurementHandoffIdentity&)> correctionDesignRequested;
    std::function<bool()> correctionDesignBlocked;
    friend struct OmnidirectionalMeasurementTestAccess;
    friend struct RoomCorrectionPartialCaptureTestAccess;
    friend struct RcStageMeasurementTestAccess;
    friend struct OmniLabelTestAccess;
    friend struct RcUnitVerificationTestAccess;
    friend struct MeasurementOmniWorkflowTestAccess;
    class BatchCaptureAnalysisJob;
    class CalibrationLoadJob;
    class TargetSnapshotLoadJob;

    struct CaptureRecord
    {
        int playbackOutputChannel = -1;
        int routingOutputIndex = -1;
        int measurementInputChannel = -1;
        OutputRole outputRole = OutputRole::speaker;
        int capturedOutputChannelCount = 0;
        std::vector<OutputRole> capturedOutputRoles;
        bool visible = true;
        bool selectedForExport = true;
        bool topologyStale = false;
        std::uint64_t sourceAnalysisRevision = 0;
        juce::String responseCalibrationIdentity;
        juce::String capturedTopologyIdentifier;
        juce::String measurementPositionId;
        juce::String capturedUtc;
        BrirMeasurementProcessor::MeasurementPassResult pass;
        measurements::AcousticTimingMetadata acousticTiming;
        measurements::ImpulseWindowSettings impulseWindow;
    };

    struct CaptureAnalysisResult
    {
        int playbackOutputChannel = -1;
        int routingOutputIndex = -1;
        int measurementInputChannel = -1;
        OutputRole outputRole = OutputRole::speaker;
        int capturedOutputChannelCount = 0;
        std::vector<OutputRole> capturedOutputRoles;
        juce::String responseCalibrationIdentity;
        bool targetSliceAvailable = false;
        std::optional<double> initialTargetLevel;
        measurements::MicrophoneCalibrationState targetLevelCalibration;
        measurements::AcousticTimingResult timing;
        BrirMeasurementProcessor::MeasurementPassResult pass;
    };

    struct BatchCaptureTarget
    {
        int playbackOutputChannel = -1;
        int routingOutputIndex = -1;
        OutputRole outputRole = OutputRole::speaker;
        int capturedOutputChannelCount = 0;
        std::vector<OutputRole> capturedOutputRoles;
        measurements::AcousticTimingSchedule timingSchedule;
        bool allowReferenceAlignedTarget = false;
    };

    void refreshOutputRouting();
    void refreshOutputDisplayLabels();
    juce::String outputDisplayLabel (int output, OutputRole, bool topologyStale = false) const;
    void updateFixedTimingReference();
    bool checkOutputRouting();
    void beginCapture (bool verification = false);
    bool prepareVerificationExcitation (juce::String& error);
    juce::String verificationExcitationDescription() const;
    bool installVerificationResult (CaptureAnalysisResult&);
    void showMeasurementTargetMenu();
    void rebuildMeasurementOutputTiles();
    void selectMeasurementOutput (int output, bool selected);
    int measurementOutputTilesHeight (int width) const noexcept;
    void reconcileMeasurementTargets();
    void selectMeasurementTargets (int mode);
    void updateMeasurementTargetButton();
    bool outputNeedsMeasurement (int output) const;
    bool captureTopologyIsStale (const CaptureRecord&) const;
    void refreshStoredResultState();
    std::vector<int> eligibleMeasurementOutputs() const;
    void rebuildCapturesFromWorkspace();
    void beginLevelCheck();
    // Shown under the start button until the next attempt.
    void showRefusal (const juce::String& message);
    void updatePlayedLevel();
    int playedLevelHeight (int cardWidth) const;
    int fullCaptureCardHeight (int cardWidth) const;
    bool acquireMeasurementWorkflow();
    void releaseMeasurementWorkflow() noexcept;
    void startBatchCapture();
    void handleBatchCaptureFinished (MeasurementCaptureResult, int generation);
    void handleBatchAnalysisProgress (int completed, int total, int generation);
    void handleBatchAnalysisFinished (std::vector<CaptureAnalysisResult>, int generation);
    bool installCaptureAnalysisResult (CaptureAnalysisResult&);
    void rebuildCapturedChannelChoices (int selectRoutingOutput = -1);
    CaptureRecord* selectedRecord() noexcept;
    const CaptureRecord* selectedRecord() const noexcept;
    std::vector<measurement_ui::MeasurementPathSelectionItem> resultPathSelectionItems (bool forExport) const;
    void showResultPathSelectionMenu (bool forExport, juce::Component& target);
    void applyResultPathSelection (const std::vector<measurements::MeasurementPathKey>& keys,
                                   bool forExport,
                                   bool selected);
    void updateResultControls();
    void updateSummary();
    void updatePreview();
    bool updateResultTarget (const CaptureRecord&);
    void exportSelectedCaptureSet();
    void finishExport (bool succeeded, const juce::String& message, const juce::File& folder = {});
    ExportReport exportReport;
    bool startSelectedCaptureExport (std::shared_ptr<const measurements::MeasurementResultSet>,
                                     const juce::File&, measurements::MeasurementSetExportMetadata);
    void setCaptureConfigurationEnabled (bool);
    void updateCaptureConfigurationControls();
    void updateActionButtons();
    void updateWorkflowHeader();
    void resetCaptureSequenceState();
    void clearSelectedCapture();
    void openImpulseWindowSettings();
    void beginLoadMicrophoneCalibration();
    void installMicrophoneCalibrationLoad (int generation,
                                           measurements::MicrophoneCalibrationLoadResult);
    void clearMicrophoneCalibration();
    void publishMicrophoneCalibration (measurements::MicrophoneCalibrationState,
                                       const juce::String& successMessage = {});
    void updateMicrophoneCalibrationControls();
    bool refreshChannelChoicesInternal (bool shouldRequestStandaloneTargetSnapshotLoad);
    void requestStandaloneTargetSnapshotLoad();
    void installStandaloneTargetSnapshotLoad (int generation,
                                              bool loaded,
                                              measurements::RoomCorrectionTargetSnapshot);
    void changeListenerCallback (juce::ChangeBroadcaster*) override;
    void handleAsyncUpdate() override;
    bool currentMicrophoneInput (juce::String& deviceName, int& physicalChannel) const;
    juce::String currentMicrophoneIdentity() const;
    bool updateMeasurementInputIdentity (const juce::String&, bool verification);
    void setMissingInput (const juce::String& message);
    measurements::ResolvedMeasurementSweep resolveCurrentSweep (double sampleRate) const;
    void saveMeasurementPreferences() const;
    void loadTimingReferenceDistance();
    bool commitTimingReferenceDistance();
    std::optional<double> currentTimingReferenceDistanceMetres() const;
    juce::String captureLabel (const CaptureRecord&) const;
    const measurements::MeasurementResultSet& resultSet() const noexcept;

    std::function<RoutingState()> outputRoutingProvider;
    std::vector<double> outputPreviewGainsDb;
    std::vector<juce::String> outputSpeakerPositions;
    std::vector<OutputRole> outputPreviewRoles;

    AppStateStore& appStateStore;
    MeasurementAudioEngine& audioEngine;
    measurement_ui::MeasurementMicrophoneSelector microphoneSelector;
    std::function<void(bool)> captureLockChanged;
    std::shared_ptr<measurements::RoomCorrectionWorkspace> roomCorrectionWorkspace;
    juce::ThreadPool captureAnalysisPool { 1 };
    juce::ThreadPool calibrationLoadPool { 1 };
    juce::ThreadPool targetSnapshotLoadPool { 1 };
    juce::ThreadPool selectedExportPool { 1 };
    std::shared_ptr<int> selectedExportLease;
    std::uint64_t selectedExportOperation = 0;
    bool selectedExportInFlight = false;
    BrirMeasurementProcessor::PreparedSweep activeSweep;
    BrirMeasurementProcessor::ProcessingOptions activeProcessingOptions;
    std::vector<CaptureRecord> captures;
    std::vector<int> availablePlaybackChannels;
    std::vector<int> selectedMeasurementOutputs;
    bool measurementTargetsInitialised = false;
    std::uint64_t pendingDeviceLifecycleGeneration = 0;
    juce::String pendingTopologyIdentifier;
    juce::String pendingMeasurementPositionId;
    juce::String pendingMeasurementInputIdentity;
    mutable juce::String legacyIdentityInput;
    mutable std::uint64_t legacyIdentityGeneration = 0;
    juce::String displayedMeasurementPositionId;
    std::uint64_t observedWorkspaceReplacementGeneration = 0;
    std::vector<int> activeInputPhysicalChannels;
    juce::StringArray inputChannelDisplayNames;
    int selectedMicrophoneMenuId = 0;
    measurement_ui::MeasurementInputMemory inputMemory;
    juce::String inputDevice, missingInput;
    int processorTargetOutputCount = 0;
    std::vector<OutputRole> processorTargetRoles;
    int pendingMeasurementInputChannel = -1;
    int timingReferenceOutputIndex = -1;
    int pendingTimingReferenceOutputIndex = -1;
    int pendingTimingReferencePlaybackChannel = -1;
    measurements::AcousticTimingSequence activeTimingSequence;
    measurements::AcousticTimingSettings activeTimingSettings;
    bool verificationCapture = false;
    int pendingVerificationInputIndex = 0;
    double pendingVerificationPlaybackGainDb = -18.0;
    bool pendingVerificationLimited = false;
    std::vector<int> pendingVerificationOutputs;
    std::vector<float> pendingVerificationChannelGains;
    std::uint64_t pendingAppliedRevision = 0;
    juce::String pendingAppliedWorkspaceRevision;
    juce::String verificationStatus;
    juce::String workflowProblem;
    std::vector<BatchCaptureTarget> pendingBatchTargets;
    std::vector<juce::String> timingFailures;
    std::vector<int> unresolvedTimingOutputs;
    int captureGeneration = 0;
    bool captureActive = false;
    bool levelCheckActive = false;
    bool captureAnalysisInFlight = false;
    bool measurementWorkflowLeaseHeld = false;
    bool calibrationLoadActive = false;
    bool captureConfigurationEnabled = true;
    bool sharedSessionBusy = false;
    int calibrationLoadGeneration = 0;
    int calibrationLoadCaptureGeneration = 0;
    std::uint64_t calibrationLoadSessionGeneration = 0;
    int targetSnapshotLoadGeneration = 0;
    bool targetSnapshotLoadActive = false;
    bool targetSnapshotLoadFollowUp = false;
    int cachedStandaloneTargetOutputCount = 0;
    std::vector<OutputRole> cachedStandaloneTargetRoles;
    juce::String microphoneCalibrationLoadWarnings;
    int confirmedRestrictedOutputIndex = -1;
    int previousProcessorTargetOutputCount = -1;
    std::vector<OutputRole> previousProcessorTargetRoles;
    bool channelChoicesInitialised = false;
    bool workspaceRefreshPending = false;
    std::optional<std::uint64_t> lastPreviewWorkspacePlotRevision;

    juce::Label measurementOutputsTitle;
    juce::Label measurementOutputsHint;
    bool lastOutputSelectionLocked = false;
    std::vector<std::unique_ptr<juce::TextButton>> measurementOutputTiles;
    std::vector<int> measurementOutputTileIndices;
    juce::Rectangle<int> captureCard;
    juce::Rectangle<int> resultsCard;
    juce::Rectangle<int> previewCard;

    juce::Label captureTitle,captureActionsTitle,captureActionStatus;
    juce::Label resultsTitle;
    juce::Label previewTitle;
    juce::Label outputLabel;
    juce::Label targetOutputLabel;
    juce::Label measurementInputLabel;
    juce::Label timingReferenceOutputLabel;
    juce::Label timingReferenceDistanceLabel;
    juce::Label sweepRangeLabel;
    juce::Label sweepRangeToLabel;
    juce::Label durationLabel;
    juce::Label gainLabel;
    juce::Label levelBandLabel;
    juce::Label playedLevelLabel;
    juce::Label verificationInputLabel, verificationLevelNote;
    juce::Label capturedChannelLabel;
    juce::Label arrivalMethodLabel;
    juce::Label previewModeLabel;
    juce::Label smoothingLabel;
    juce::TextEditor summaryLabel;
    juce::String lastInputAnalysisFailure;
    juce::Label microphoneCalibrationTitle;
    juce::Label microphoneCalibrationStatusLabel;

    juce::ComboBox outputBox;
    juce::ComboBox targetOutputBox;
    juce::ComboBox measurementInputBox;
    juce::ComboBox timingReferenceOutputBox;
    juce::ComboBox levelBandBox;
    juce::ComboBox verificationInputBox;
    juce::ComboBox capturedChannelBox;
    juce::ComboBox arrivalMethodBox;
    juce::ComboBox previewModeBox;
    juce::ComboBox smoothingBox;
    juce::ComboBox microphoneCurveConventionBox;
    juce::Slider durationSlider { juce::Slider::LinearHorizontal, juce::Slider::TextBoxRight };
    juce::TextButton channelLevelsButton {"Channel levels..."};
    juce::Slider gainSlider { juce::Slider::LinearHorizontal, juce::Slider::TextBoxRight };
    juce::Slider sweepStartSlider { juce::Slider::LinearHorizontal, juce::Slider::TextBoxRight };
    juce::Slider sweepEndSlider { juce::Slider::LinearHorizontal, juce::Slider::TextBoxRight };
    juce::TextEditor timingReferenceDistanceEditor;
    juce::TextButton measurementTargetsButton { "Select outputs..." };
    juce::TextButton refreshChannelsButton { "Refresh" };
    juce::TextButton checkLevelsButton { "Check Levels" };
    juce::TextButton measureButton { "Measure" };
    juce::TextButton clearCaptureButton { "Clear Selected" };
    juce::TextButton impulseWindowButton { "IR Window" };
    juce::TextButton loadMicrophoneCalibrationButton { "Load Calibration File..." };
    juce::TextButton clearMicrophoneCalibrationButton { "Clear Calibration" };
    juce::ToggleButton applyMicrophoneFrequencyResponseToggle { "Apply frequency-response correction" };
    measurement_ui::MeasurementResultsControls resultsControls { false };
    measurement_ui::MeasurementWorkflowHeader workflowHeader;
    measurement_ui::MeasurementResultHandoff resultHandoff;
    std::unique_ptr<measurement_ui::MeasurementResultPlotComponent> previewPlot;
    std::unique_ptr<measurement_ui::MeasurementLiveMonitorComponent> liveMonitor;
    std::unique_ptr<juce::FileChooser> exportChooser;
    std::unique_ptr<juce::FileChooser> microphoneCalibrationChooser;
    ui::InlineFeatureHost inlineFeatureHost { *this };
    int inlineSourceGeneration = 0, inlineCapturedChannelId = 0;
    std::uint64_t inlineSessionGeneration = 0, inlineEditorRevision = 0, inlineWorkspaceRevision = 0;
    juce::String inlineSelectedPath;
    void openChannelLevels();
    void captureInlineEditorContext();
    bool inlineEditorContextIsCurrent() const;
    void validateInlineFeatureEditor();
    void invalidateInlineFeatureEditor();
    juce::String selectedPlotPathId;
};
} // namespace xtc
