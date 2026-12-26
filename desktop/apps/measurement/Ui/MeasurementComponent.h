#pragma once

#include "Persistence/AppStateStore.h"
#include "../Audio/MeasurementAudioEngine.h"
#include "Capture/BrirMeasurementProcessor.h"
#include "Capture/MicCalibrationData.h"
#include "Brir/BrirData.h"
#include "Brir/HeadTrackedBrirBundle.h"
#include "Brir/BrirSanityCheck.h"
#include "HeadTracking/HeadTrackingTypes.h"
#include "Common/MeasurementLiveMonitorComponent.h"
#include "Common/MeasurementResultPlotComponent.h"
#include "Common/MeasurementResultsControls.h"
#include "Common/MeasurementWorkflowHeader.h"
#include "Common/EarMeasurementSetup.h"
#include "Common/MeasurementExportJob.h"
#include "Common/MeasurementInputMemory.h"
#include "MeasurementDevicePanel.h"
#include "Measurements/MeasurementResultSet.h"
#include "Measurements/RoomCorrectionWorkspace.h"
#include "Measurements/MeasurementSweepPolicy.h"
#include "JuceIncludes.h"
#include "InlineFeatureHost.h"
#include "AsioAttributionComponent.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

namespace xtc
{
namespace head_tracking { class HeadTrackingService; }
class OmnidirectionalMeasurementComponent;
class HeadTrackedBundleExportJob;

namespace measurements
{
// Keeps newly analysed speaker passes private until every pass required by the
// current user action is ready. This prevents an interrupted two-pass capture
// from exposing a mixture of one new pass and one previously committed pass.
class BinauralPassTransaction final
{
public:
    using Pass = BrirMeasurementProcessor::MeasurementPassResult;

    void begin (bool requireLeft, bool requireRight) noexcept
    {
        discard();
        required = { requireLeft, requireRight };
        active = requireLeft || requireRight;
    }

    bool stage (int outputChannel, Pass pass)
    {
        if (! active || outputChannel < 0 || outputChannel >= (int) staged.size()
            || ! required[(size_t) outputChannel] || ! pass.available)
            return false;

        staged[(size_t) outputChannel] = std::move (pass);
        return true;
    }

    bool isComplete() const noexcept
    {
        if (! active)
            return false;

        for (size_t index = 0; index < required.size(); ++index)
            if (required[index] && ! staged[index].has_value())
                return false;
        return true;
    }

    const Pass* getStaged (int outputChannel) const noexcept
    {
        if (outputChannel < 0 || outputChannel >= (int) staged.size())
            return nullptr;
        const auto& pass = staged[(size_t) outputChannel];
        return pass.has_value() ? &*pass : nullptr;
    }

    bool isRequired (int outputChannel) const noexcept
    {
        return active && outputChannel >= 0 && outputChannel < (int) required.size()
            && required[(size_t) outputChannel];
    }

    bool commitInto (Pass& committedLeft, Pass& committedRight)
    {
        if (! isComplete())
            return false;

        // Completion is checked before either public pass is touched. Moving
        // avoids copying long impulse buffers on the message thread; no public
        // result model is rebuilt until this method returns.
        if (required[0])
            committedLeft = std::move (*staged[0]);
        if (required[1])
            committedRight = std::move (*staged[1]);
        discard();
        return true;
    }

    void discard() noexcept
    {
        staged[0].reset();
        staged[1].reset();
        required = { false, false };
        active = false;
    }

    bool isActive() const noexcept { return active; }

private:
    std::array<std::optional<Pass>, 2> staged;
    std::array<bool, 2> required { false, false };
    bool active = false;
};
}

class MeasurementComponent : public juce::Component,
                             private juce::Timer,
                             private juce::ChangeListener,
                             private juce::AudioIODeviceType::Listener,
                             private juce::AsyncUpdater
{
public:
    /** Set by the processor window. False means a sweep would pass through XTC. */
    std::function<bool()> xtcBypassSettled;
    using DevicePanelFactory = std::function<std::unique_ptr<MeasurementDevicePanel>()>;
    enum class PageMode
    {
        selectable = 0,
        binauralOnly,
        omnidirectionalOnly
    };

    explicit MeasurementComponent (AppStateStore&);
    MeasurementComponent (AppStateStore&,
                          MeasurementAudioEngine& processorMeasurementSession,
                          PageMode = PageMode::selectable,
                          DevicePanelFactory = {},
                          std::shared_ptr<measurements::RoomCorrectionWorkspace> = {},
                          head_tracking::HeadTrackingService* = nullptr);
    ~MeasurementComponent() override;

    int getPreferredContentHeight (int width) const;
    void setPreferredContentSizeChangedCallback (std::function<void()> callback);
    OmnidirectionalMeasurementComponent* getOmnidirectionalMeasurementComponent() noexcept { return omnidirectionalComponent.get(); }
    void paint (juce::Graphics&) override;
    void resized() override;
    void visibilityChanged() override;
    bool handleShortcutKeyPress (const juce::KeyPress&);
    void activatePage();
    bool canExportMeasurementResult (measurement_ui::MeasurementExportFormat format) const;
    // Told once on the message thread how an export ended. A closed save dialog
    // gives an empty message and no folder.
    using ExportReport = std::function<void (bool succeeded, juce::String message, juce::File folder)>;
    void exportMeasurementResult (measurement_ui::MeasurementExportFormat format, ExportReport report = {});

private:
    friend class HeadTrackedBundleExportJob;
    friend struct MeasurementComponentTestAccess;
    friend struct AsioInputTestAccess;
    friend struct MeasurementStereoWorkflowTestAccess;
    void initialiseComponent (const juce::String& audioInitialisationError);
    void applyTheme();
    void updateActionButtons();
    void updateWorkflowSummary();
    void handleBinauralInputSelectionChanged();
    void refreshPreferredContentSize();
    bool isMeasurementWorkActive() const noexcept;
    void setDeviceConfigurationLocked (bool locked);
    int getWorkspacePreferredHeight (int width) const;
    int getSidebarPreferredHeight (int width) const;
    bool isOmnidirectionalMode() const noexcept;
    void updateMeasurementMode();

    enum class PreviewStage
    {
        rawRecording = 0,
        deconvolvedIr,
        finalBrir
    };

    enum class CaptureWorkflow
    {
        none = 0,
        brirMeasurement,
        micCalibration
    };

    enum class HeadTrackedCaptureStage
    {
        inactive = 0,
        awaitingAnchor,
        capturingAnchor,
        complete
    };

    class MeasurementInputSelectorComponent;
    class MeasurementPassAnalysisJob;

    struct MeasurementPassAnalysisResult
    {
        int outputChannel = -1;
        std::array<int, 2> inputChannels { -1, -1 };
        BrirMeasurementProcessor::MeasurementPassResult pass;
    };

    // captureInputChannels is part of each pass. Keep its device and effective
    // correction too, so a later calibration or one-sided retake cannot rebind it.
    struct PassMicrophone
    {
        juce::String device;
        MicCalibrationCompensation correction;
    };
    using PassMicrophones = std::array<PassMicrophone, 2>;
    juce::String binauralInputDevice();
    bool matchesCorrection (const juce::String& device, const BrirMeasurementProcessor::MeasurementPassResult&) const;
    PassMicrophone capturedMicrophone (const BrirMeasurementProcessor::MeasurementPassResult&) const;
    void updateMatchingPassCorrections();

    // Both speakers on one time base with their own microphone corrections applied once.
    struct CorrectedPair
    {
        std::array<BrirMeasurementProcessor::MeasurementPassResult, 2> passes;
        BrirMeasurementProcessor::MeasurementProcessingResult result;
        BrirSanityReport sanity;
        bool usable() const noexcept { return result.ready && sanity.severity != BrirSanitySeverity::failure; }
        juce::String handoffIssue() const
        { return measurementHandoffIssue (sanity, passes[0].warnings, passes[1].warnings); }
    };
    struct AppliedCorrection
    {
        std::array<float, 2> gain { 1.0f, 1.0f };
        std::array<int, 2> shift { 0, 0 };
        juce::String device;
        std::array<int, 2> channels { -1, -1 };
        bool operator== (const AppliedCorrection&) const = default;
    };

    CorrectedPair buildCorrectedPair (const BrirMeasurementProcessor::MeasurementPassResult& left,
                                      const BrirMeasurementProcessor::MeasurementPassResult& right,
                                      const BrirMeasurementProcessor::ProcessingOptions&, const PassMicrophones&);
    BrirSanityReport analyseMeasuredPair (const BrirMeasurementProcessor::MeasurementProcessingResult&) const;
    AppliedCorrection currentCorrection() const;
    void useMicCalibration (std::shared_ptr<MicCalibrationData>, MicCalibrationCompensation);
    void setMicCalibrationToggle (bool on);
    void retryHeadTrackedPosition (const juce::String& reason);
    void updatePlayedLevel();
    int playedLevelHeight (int workspaceWidth) const;
    void beginLevelCheck();
    void beginMeasureSequence();
    void beginMicCalibrationCapture();
    void stopActiveAction();
    bool acquireMeasurementWorkflow (juce::String& error);
    void releaseMeasurementWorkflow() noexcept;
    void startMeasurementPass (int outputChannel);
    void startNextMeasurementPass();
    void handleMeasurementFinished (MeasurementCaptureResult result, int callbackGeneration);
    void handleMeasurementAnalysisFinished (MeasurementPassAnalysisResult,
                                            CaptureWorkflow,
                                            int callbackGeneration);
    void rebuildProcessedMeasurement();
    void publishProcessedMeasurement();
    void rebuildBinauralResultSet();
    void updateHeadTrackedCapture();
    void updateHeadTrackedCaptureGuide();
    void abandonHeadTrackedCapture();
    void abortHeadTrackedCaptureForPoseGuard (const juce::String& reason);
    bool acceptStableHeadPose (head_tracking::PoseSample& accepted, juce::String& error);
    bool validateHeadTrackedAnchorPose (int anchorIndex, const juce::String& checkpoint, juce::String& error) const;
    void beginHeadTrackedPositionCapture();
    void finishHeadTrackedPositionCapture();
    void exportHeadTrackedBrirBundle();
    void exportSelectedMeasurementSet();
    void finishExport (bool succeeded, const juce::String& message, const juce::File& folder = {});
    ExportReport exportReport;
    bool startSelectedMeasurementExport (std::shared_ptr<const measurements::MeasurementResultSet>,
                                         const juce::File&);
    void openImpulseWindowSettings();
    void showPathSelectionMenu (bool exportSelection, juce::Component& target);
    void updateResultSelectionControls();
    void applyMicCalibrationToPass (BrirMeasurementProcessor::MeasurementPassResult& pass, const MicCalibrationCompensation&);
    void updateSummary();
    void updateMicCalibrationStatus();
    void refreshPreviewInformationText();
    void updateStatus (const juce::String& message);
    void appendLog (const juce::String& message);
    void logCaptureDiagnostics (const MeasurementCaptureResult&);
    void logPassDiagnostics (const BrirMeasurementProcessor::MeasurementPassResult& pass, const juce::String& passName);
    void logFinalDiagnostics (const BrirMeasurementProcessor::MeasurementProcessingResult&);
    void updateSanityReport (const BrirMeasurementProcessor::MeasurementProcessingResult&);
    void updatePreview();
    void updateItdGuide (const std::array<std::vector<float>, 4>& previewChannels, PreviewStage stage);
    void updateLiveMonitor();
    void updateInputDiagnostics (bool forceDetails = false);
    void resetLiveIndicators();
    void exportMeasurement();
    juce::var captureProcessorRuntimeSnapshotSidecarEntry (const juce::String& eventName, int outputChannel) const;
    void commitStagedMeasurementRuntimeSnapshots (bool replaceLeft, bool replaceRight);
    void appendProcessorRuntimeSnapshotLog (const juce::var& entry, const juce::String& context);
    void writeProcessorRuntimeSnapshotSidecar (const juce::File& exportedWavFile);
    void exportMicCalibration();
    void showMicCalibrationLoadMenu();
    void loadMicCalibration();
    void clearMicCalibration();
    bool canApplyLoadedMicCalibration() const noexcept;
    void refreshMicCalibrationApplyToggle();
    void applyMicCalibrationToggleChanged();
    PreviewStage getSelectedPreviewStage() const noexcept;
    bool ensureMeasurementReady (bool requireStereo, bool requireSampleRateMatch, juce::String& error) const;
    BrirMeasurementProcessor::SweepDefinition buildSweepDefinition (double sampleRate) const;
    measurements::ResolvedMeasurementSweep resolveCurrentSweep (double sampleRate) const;
    BrirMeasurementProcessor::ProcessingOptions buildProcessingOptions() const;
    BrirMeasurementProcessor::PreparedSweep buildPreparedSweep (double sampleRate) const;
    void saveMeasurementPreferences() const;
    BrirMeasurementProcessor::LevelCheckBand selectedLevelCheckBand() const noexcept;
    std::array<std::vector<float>, 2> buildLevelCheckSignals (double sampleRate) const;
    juce::String describeActiveDevice() const;
    double getPlaybackGainLinear() const;
    double getMicCalibrationPlaybackGainLinear() const;
    std::array<std::vector<float>, 4> buildPreviewChannels (PreviewStage stage) const;
    std::array<int, 2> selectedBinauralInputChannels() const;
    void timerCallback() override;
    void changeListenerCallback (juce::ChangeBroadcaster* source) override;
    void audioDeviceListChanged() override;
    void handleAsyncUpdate() override;
    void refreshActivatedPage();

    AppStateStore& appStateStore;
    juce::ThreadPool measurementAnalysisPool { 1 };
    juce::ThreadPool headTrackedBundleExportPool { 1 };
    juce::ThreadPool selectedExportPool { 1 };
    std::unique_ptr<MeasurementAudioEngine> ownedAudioEngine;
    MeasurementAudioEngine& audioEngine;
    std::unique_ptr<MeasurementDevicePanel> measurementDevicePanel;
    bool processorIntegrated = false;
    head_tracking::HeadTrackingService* headTrackingService = nullptr;
    PageMode pageMode = PageMode::selectable;
    std::shared_ptr<measurements::RoomCorrectionWorkspace> roomCorrectionWorkspace;
    std::shared_ptr<BrirData> processedMeasurement;
    std::shared_ptr<MicCalibrationData> loadedMicCalibration;
    std::unique_ptr<juce::FileChooser> fileChooser;
    BrirMeasurementProcessor::MeasurementPassResult leftPass;
    BrirMeasurementProcessor::MeasurementPassResult rightPass;
    PassMicrophones passMicrophones;
    std::atomic<juce::uint64> inputDeviceListGeneration { 0 };
    juce::String measurementWorkflowInputDevice;
    measurements::BinauralPassTransaction stagedMeasurementPasses;
    BrirMeasurementProcessor::MeasurementPassResult micCalibrationPass;
    BrirMeasurementProcessor::PreparedSweep activePreparedSweep;
    measurements::AcousticTimingSequence activeIndependentTimingSequence;
    BrirMeasurementProcessor::MeasurementProcessingResult assembledResult;
    MicCalibrationCompensation loadedMicCalibrationCompensation;
    // The ear inputs the loaded correction belongs to.
    std::array<int, 2> correctionInputs { -1, -1 };
    juce::String correctionInputDevice;
    bool microphoneCorrectionNeedsReload = false;
    std::optional<bool> heldCorrectionState;
    juce::String reportedMissingInputs;
    BrirSanityReport latestSanityReport;
    measurements::MeasurementResultSet resultSet;
    std::uint64_t resultSelectionRevision = 0;
    juce::String latestSanitySummary;
    MeasurementActionType runningAction = MeasurementActionType::none;
    bool measureSequenceActive = false;
    bool headTrackedBundleExportInFlight = false;
    bool selectedExportInFlight = false;
    std::uint64_t selectedExportOperationId = 0;
    std::shared_ptr<int> selectedExportLease;
    HeadTrackedCaptureStage headTrackedCaptureStage = HeadTrackedCaptureStage::inactive;
    // Stored in canonical spatial order. Capture follows a separate order so
    // the centre and left extreme can establish the raw coordinate mapping.
    std::vector<HeadTrackedBrirAnchor> headTrackedAnchors;
    size_t headTrackedCaptureOrderIndex = 0;
    size_t headTrackedCapturingAnchorIndex = 0;
    std::array<BrirMeasurementProcessor::MeasurementPassResult, 2> centerPasses;
    std::vector<head_tracking::PoseSample> headTrackingPoseStabilitySamples;
    double headTrackedLeftRawLateralDelta = 0.0;
    std::vector<juce::String> headTrackedAnchorIssues;
    int headTrackedSnapshotCount = 0;
    double headTrackedRetryAt = 0.0;
    bool sweepPassedXtc = false;
    std::shared_ptr<HeadTrackedBrirBundle> completedHeadTrackedBundle;
    AppliedCorrection completedBundleCorrection;
    juce::String completedBundleIssue;
    CaptureWorkflow activeWorkflow = CaptureWorkflow::none;
    int measurementCallbackGeneration = 0;
    bool measurementAnalysisInFlight = false;
    bool measurementWorkflowLeaseHeld = false;
    std::uint64_t measurementWorkflowDeviceLifecycleGeneration = 0;
    std::vector<int> pendingMeasurementSources;
    size_t pendingMeasurementSourceIndex = 0;
    std::array<float, 2> livePeakDbfs { -90.0f, -90.0f };
    std::array<float, 2> liveRmsDbfs { -90.0f, -90.0f };
    std::array<bool, 2> clipLatched { false, false };
    std::array<std::vector<float>, 2> liveMonitorBlocks;
    juce::Array<juce::var> measurementPassRuntimeSnapshots;
    juce::Array<juce::var> stagedMeasurementPassRuntimeSnapshots;

    juce::Label titleLabel;
    measurement_ui::MeasurementWorkflowHeader workflowHeader;
    measurement_ui::EarMeasurementSetup earSetup;
    juce::Label measurementModeLabel;
    juce::Label statusLabel;
    juce::Label audioLabel;
    juce::Label actionsLabel,captureActionsLabel;
    juce::Label resultsLabel;
    juce::Label previewLabel;
    juce::Label calibrationLabel;
    juce::Label micCalibrationStatusLabel;
    juce::Label levelBandLabel;
    juce::Label playedLevelLabel;
    juce::Label measurementSourceLabel;
    juce::Label headTrackingMeasurementLabel;
    juce::Label headTrackingGuidanceLabel;
    juce::Label sweepRangeLabel;
    juce::Label sweepRangeToLabel;
    juce::Label sweepDurationLabel;
    juce::Label sweepGainLabel;
    juce::Label stageLabel;
    juce::Label previewModeLabel;
    juce::Label smoothingLabel;
    juce::Label itdGuideLabel;
    juce::Label logLabel;

    juce::ComboBox levelBandBox;
    juce::ComboBox measurementSourceBox;
    juce::ComboBox measurementModeBox;
    juce::ComboBox stageBox;
    juce::ComboBox previewModeBox;
    juce::ComboBox smoothingBox;
    juce::TextButton checkLevelsButton { juce::String::fromUTF8("레벨 확인") };
    juce::TextButton measureButton { juce::String::fromUTF8("측정") };
    juce::TextButton measureMicCalibrationButton { juce::String::fromUTF8("보정") };
    measurement_ui::MeasurementResultsControls resultsControls { true };
    juce::TextButton exportMicCalibrationButton { juce::String::fromUTF8("내보내기") };
    juce::TextButton impulseWindowButton { juce::String::fromUTF8("IR 시간 창") };
    juce::TextButton loadMicCalibrationButton { juce::String::fromUTF8("열기") };
    juce::TextButton clearMicCalibrationButton { juce::String::fromUTF8("마이크 보정 해제") };
    juce::Slider sweepDurationSlider { juce::Slider::LinearHorizontal, juce::Slider::TextBoxRight };
    juce::TextButton channelLevelsButton {juce::String::fromUTF8("채널 레벨...")};
    juce::Slider sweepGainSlider { juce::Slider::LinearHorizontal, juce::Slider::TextBoxRight };
    juce::Slider sweepStartSlider { juce::Slider::LinearHorizontal, juce::Slider::TextBoxRight };
    juce::Slider sweepEndSlider { juce::Slider::LinearHorizontal, juce::Slider::TextBoxRight };
    juce::ToggleButton applyMicCalibrationToggle { juce::String::fromUTF8("보정 사용") };
    juce::ToggleButton headTrackingMeasurementToggle { juce::String::fromUTF8("머리 추적 BRIR · 9개 위치") };

    std::unique_ptr<juce::AudioDeviceSelectorComponent> audioSelector;
    ui::AsioAttributionComponent standaloneAsioAttribution;
    juce::TextButton reconnectDeviceButton { juce::String::fromUTF8("다시 연결") };
    std::unique_ptr<MeasurementInputSelectorComponent> measurementInputSelector;
    std::unique_ptr<OmnidirectionalMeasurementComponent> omnidirectionalComponent;
    std::unique_ptr<measurement_ui::MeasurementResultPlotComponent> previewPlot;
    std::unique_ptr<measurement_ui::MeasurementLiveMonitorComponent> liveMonitor;
    bool liveIndicatorsDirty = false;
    juce::TextButton refreshDiagnosticsButton { juce::String::fromUTF8("보고서 새로 고침") };
    juce::Label inputDiagnosticSummary;
    juce::TextEditor inputDiagnosticDetails;
    juce::TextButton copyInputDiagnosticsButton { juce::String::fromUTF8("진단 복사") };
    MeasurementAudioEngine::InputDiagnostics observedInputDiagnostics;
    bool inputDiagnosticsObserved = false;
    bool diagnosticRawFresh = false;
    bool diagnosticPreviewFresh = false;
    double diagnosticCallbackAdvancedAt = 0.0;
    double diagnosticMeasurementAdvancedAt = 0.0;
    double diagnosticPreviewAdvancedAt = 0.0;
    juce::String audioInitialisationDiagnosticError;
    juce::String lastInputAnalysisFailure;
    std::uint64_t diagnosticUiTickCount = 0;
    double diagnosticUiLastTickMs = 0.0;
    juce::TextEditor terminalEditor;
    juce::StringArray terminalLines;
    bool hasInlineFeatureEditor() const noexcept;
    void handleInlineFeatureStackChanged();
    bool inlineLayoutWasActive = false;
    std::uint64_t inlineLayoutRevision = 0;
    juce::Point<int> inlinePreviousViewPosition;
    juce::Component::SafePointer<juce::Viewport> inlineOuterViewport;
    ui::InlineFeatureHost inlineFeatureHost { *this };
    int inlineSourceGeneration = 0;
    std::uint64_t inlineSessionGeneration = 0, inlineEditorRevision = 0, inlineWorkspaceRevision = 0;
    juce::String inlineSelectedPath;
    void openChannelLevels();
    void captureInlineEditorContext();
    bool inlineEditorContextIsCurrent() const;
    void validateInlineFeatureEditor();
    void invalidateInlineFeatureEditor();
    juce::String selectedPlotPathId;
    juce::String arrivalPreviewSummary;
    juce::String brirPreviewSummary;

    juce::Rectangle<int> diagnosticsCard;
    juce::Rectangle<int> audioCard;
    juce::Rectangle<int> actionsCard;
    juce::Rectangle<int> resultsCard;
    juce::Rectangle<int> previewCard;
    juce::Rectangle<int> logCard;
    std::function<void()> preferredContentSizeChangedCallback;
    bool deviceConfigurationLocked = false;
};
} // namespace xtc

