#pragma once

#include "JuceIncludes.h"
#include "GeneratorSettingsComponent.h"
#include "XtcSessionStatus.h"

#include "Audio/Engine/AudioEngine.h"
#include "Brir/BrirData.h"
#include "Brir/HeadTrackedBrirBundle.h"
#include "HeadTracking/HeadTrackingService.h"
#include "HeadTracking/YawCellSelector.h"
#include "Persistence/AppStateStore.h"
#include "Persistence/SystemPresetSerializer.h"
#include "Xtc/Adaptive/AdaptiveStaticFilterRenderer.h"
#include "Xtc/Adaptive/AdaptiveXtcTypes.h"
#include "Xtc/Design/FilterDesignTypes.h"
#include "Xtc/SharedDummyHead/SharedDummyHeadTypes.h"
#include "Xtc/XtcModeIds.h"
#include "HeadTrackingMonitorState.h"
#include "RuntimePeakMeterComponent.h"
#include "MeasurementCacheLoadCoordinator.h"

#include <atomic>
#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>

namespace xtc
{
namespace ui {class InlineFeatureHost;}
class MainComponent : public juce::Component,
                      private juce::ChangeListener,
                      private juce::Timer
{
public:
    using AnalysisStateChangedCallback = std::function<void()>;

    MainComponent (AppStateStore&, AudioEngine&, head_tracking::HeadTrackingService&,
                   bool restoreCachedInputs = true);
    ~MainComponent() override;

    int getPreferredContentHeight (int width) const;
    void setSpatializerHeaderHeight (int height);
    juce::Rectangle<int> getSpatializerHeaderBounds (int width) const;
    bool hitTest (int x, int y) override;
    void setPreferredContentSizeChangedCallback (std::function<void()>);
    void paint (juce::Graphics&) override;
    void resized() override;
    void activatePage();
    // The shell supplies its visible body-pane host even when this retained
    // XTC owner belongs to another page. No second application window is needed.
    std::function<ui::InlineFeatureHost*()> resolveInlineFeatureHost;
    void invalidateFeatureEditors();
    void enablementChanged() override;
    bool usesSharedSource() const;
    void setSharedSource (bool shared);
    std::function<void()> onSourceFamilyChanged;
    void setProjectBypassGainDisplay (double gainDb);
    std::function<void(double)> onProjectBypassGainChanged;

    void setAnalysisStateChangedCallback (AnalysisStateChangedCallback);
    void setHeadTrackingPageRequestedCallback (std::function<void()> callback);
    HeadTrackingMonitorProcessingState getHeadTrackingMonitorState() const;
    XtcSessionStatus getSessionStatus() const; // Message thread only; no device/solver work.
    void openTrackingAlignment();
    void setDeveloperModeEnabled (bool shouldEnable);
    juce::String handleTerminalCommand (const juce::String&);
    std::shared_ptr<BrirData> getMeasurement() const noexcept;
    std::shared_ptr<const HeadTrackedBrirBundle> getProjectTrackingMeasurement() const noexcept {return headTrackedBundle;}
    std::shared_ptr<BrirData> getEffectiveMeasurementForAnalysis() const noexcept;
    std::shared_ptr<adaptive::Design> getActiveDesign() const noexcept;
    std::shared_ptr<DesignedFilterSet> getActiveStaticFilters() const noexcept;
    // A saved document must not pair new settings with an older filter. A rollback
    // copy in memory may, because it restores what is installed now.
    // Sets busy if the refusal ends without another attempt of the user, so a request may wait for it.
    bool captureSystemPresetXtc (persistence::SystemPresetXtcState&, juce::String& error, bool forRollback = false, bool* busy = nullptr) const;
    bool validateSystemPresetXtc (const persistence::SystemPresetXtcState&, juce::String& error) const;
    bool restoreSystemPresetXtc (const persistence::SystemPresetXtcState&,
                                const std::vector<std::shared_ptr<AudioEngine::PreparedStaticFilterInstall>>&,
                                juce::String& error, bool runtimeAlreadyInstalled = false);
    void notifyRoomCorrectionPlantChanged();
    juce::String systemPresetStateStamp() const;
    // Saved document state only; runtime preparation flags are not user edits.
    juce::String projectDocumentStateStamp() const;
    void restoreProjectMeasurement(std::shared_ptr<BrirData>,std::shared_ptr<HeadTrackedBrirBundle> bundle={});
private:
    friend struct SharedTrackingIntegrationChecks;
    friend struct HeadModelItdUiChecks;
    friend struct SystemPresetXtcTestAccess;
    friend struct XtcSessionStatusTestAccess;
    friend struct SpeakerCardsUiChecks;
    std::function<void()> preferredContentSizeChangedCallback;
    static constexpr std::size_t headTrackedBankSize = 5;

    struct FeatureEditorSession;
    void refreshFeatureEditorContext(FeatureEditorSession&) const;
    bool featureEditorContextCurrent(const std::shared_ptr<FeatureEditorSession>&) const;
    void rejectFeatureEditor(const std::shared_ptr<FeatureEditorSession>&);
    void presentFeatureEditor(std::unique_ptr<juce::Component>,const juce::String&,
                              const std::shared_ptr<FeatureEditorSession>&);
    std::shared_ptr<FeatureEditorSession> featureEditorSession;
    std::uint64_t featureEditorGeneration=0;
    class DesignJob;
    class HeadTrackedDesignJob;
    class HeadTrackedPrepareJob;
    class RetiredCacheLoadResultJob;
    using DesignInputKind = xtc_mode::DesignInputKind;

    struct HeadTrackedPrepareToken
    {
        int bankGeneration = 0;
        std::uint64_t inputRevision = 0;
        int cellIndex = -1;
    };

    enum class PendingStaticInstallPhase
    {
        waitingForTransitionSlot,
        waitingForCleanBypass,
        transitioning
    };

    enum class HeadTrackedCleanBypassReason
    {
        none,
        latencyChange,
        engineRequested
    };

    enum class PendingStaticCleanBypassReason
    {
        none,
        latencyChange,
        engineRequested
    };

    struct PendingStaticDesignInstall
    {
        xtc_mode::DesignRequestToken request;
        DesignInputKind inputKind = DesignInputKind::none;
        std::shared_ptr<BrirData> effectiveMeasurement;
        std::shared_ptr<adaptive::Design> design;
        std::shared_ptr<DesignedFilterSet> renderedFilters;
        std::shared_ptr<AudioEngine::PreparedStaticFilterInstall> prepared;
        juce::String inputSummary;
        PendingStaticInstallPhase phase =
            PendingStaticInstallPhase::waitingForTransitionSlot;
        std::uint64_t transitionId = 0;
        bool protectedInstall = false; // First filter, or one for another source or mode.
        PendingStaticCleanBypassReason cleanBypassReason =
            PendingStaticCleanBypassReason::none;
        bool startBypassed = false;
    };

    void chooseMeasurementFile();
    void chooseHeadTrackedBundleFile();
    void exportCurrentSharedHrir();
    void exportInstalledFilters();
    using ExportAction = std::function<void (const juce::File&)>;
    void launchExport (const juce::String& title, const juce::File& initialFile, ExportAction);
    void finishExport (const juce::File& chosen, const ExportAction&);
    void openSharedHrirSettingsDialog();
    void openSharedTrackingSettingsDialog();
    void openHeadModelItdSettingsDialog();
    void applySharedTrackingSettings (shared_dummy_head::TrackingSettings);
    std::optional<double> currentTrackingCoordinate (
        const head_tracking::HeadTrackingRuntimeSnapshot&, juce::String& error) const;
    void applySharedDummyHeadSettings (shared_dummy_head::Settings);
    void requestDesign();
    void handleDesignResult (xtc_mode::DesignRequestToken,
                             std::shared_ptr<BrirData> effectiveMeasurement,
                             std::shared_ptr<adaptive::Design> design,
                             std::shared_ptr<DesignedFilterSet> renderedFilters,
                             std::shared_ptr<AudioEngine::PreparedStaticFilterInstall>,
                             juce::String inputSummary,
                             juce::String error);
    void handleHeadTrackedDesignResult (
        xtc_mode::DesignRequestToken,
        std::array<std::shared_ptr<BrirData>, headTrackedBankSize>,
        std::array<std::shared_ptr<adaptive::Design>, headTrackedBankSize>,
        std::array<std::shared_ptr<DesignedFilterSet>, headTrackedBankSize>,
        std::array<std::shared_ptr<AudioEngine::PreparedStaticFilterInstall>,
                   headTrackedBankSize>,
        juce::String interpolationSummary,
        juce::String error);
    void handleHeadTrackedPrepareResult (
        HeadTrackedPrepareToken,
        std::shared_ptr<AudioEngine::PreparedStaticFilterInstall>);
    void attemptPendingStaticDesignInstall();
    void updatePendingStaticDesignInstall();
    bool supersedePendingStaticDesignInstall();
    void discardPendingStaticDesignInstallForProtectedReplacement();
    void commitPendingStaticDesignInstall();
    void clearActiveDesign();
    void cancelDesign();
    void discardInstalledDesign();
    bool isDesignRunning() const;
    juce::String designFailureText (const juce::String& reason) const;
    AudioEngine::ActiveStaticFilterInstallResult installProtectedFilters (
        const std::shared_ptr<AudioEngine::PreparedStaticFilterInstall>&, bool startBypassed);
    AudioEngine::ActiveStaticFilterInstallResult installReplacementFilters (
        const std::shared_ptr<AudioEngine::PreparedStaticFilterInstall>&, bool startBypassed, std::uint64_t& transitionId);
    void commitHeadTrackedCell (int cellIndex, int bankGeneration);
    XtcPlayback getPlayback() const;
    XtcPlayback getPlayback (const AudioEngine::AcceptedSpatialState&) const;
    juce::String mutedReason (XtcPlayback) const;
    juce::String trackingHintText() const;
    bool usesMeasuredSource() const noexcept;
    bool usesManualRace() const;
    void setMeasurement (std::shared_ptr<BrirData>,
                         juce::String statusMessage = {},
                         bool cacheMeasurement = true,
                         bool autoGenerateDesign = true,
                         bool measuredForCurrentRoom = true);
    void importUpdatedCachedMeasurementIfAvailable();
    void handleCachedMeasurementLoad (MeasurementCacheLoadCoordinator::Token,
                                      std::shared_ptr<BrirData>,
                                      juce::String sanitySummary,
                                      juce::String error);
    void restoreCachedHeadTrackedBundleIfAvailable();
    void importUpdatedCachedHeadTrackedBundleIfAvailable();
    void handleCachedHeadTrackedBundleLoad (
        MeasurementCacheLoadCoordinator::Token,
        std::shared_ptr<HeadTrackedBrirBundle>,
        juce::String error);
    void setHeadTrackedBundle (std::shared_ptr<HeadTrackedBrirBundle>,
                               juce::String statusMessage,
                               bool autoGenerateDesign,
                               bool measuredForCurrentRoom = true);
    void clearHeadTrackedDesignBank();
    void configureHeadTrackedSelector();
    void updateHeadTrackedRuntime();
    void updateScenePhysicalTracking(const std::shared_ptr<spatial::SpatialGraph>&,
        const head_tracking::HeadTrackingRuntimeSnapshot&);
    bool bindScenePhysicalTracking(const std::shared_ptr<spatial::SpatialGraph>&);
    int findScenePhysicalSeed(const spatial::SpatialGraphDesign&) const;
    int selectScenePhysicalCell(const head_tracking::HeadTrackingRuntimeSnapshot&,juce::String&);
    void deferHeadTrackedInstallUntilCleanBypass (
        int cellIndex,
        HeadTrackedCleanBypassReason reason);
    void requestHeadTrackedAnchor (int cellIndex,
                                   bool allowUnavailableTrackerForSafeRestore);
    void updatePendingHeadTrackedTransition();
    void reconcilePendingHeadTrackedTransition (
        int requiredCell,
        bool allowUnavailableTrackerForSafeRestore);
    void queueHeadTrackedAnchorPreparation (int cellIndex);
    void updateHeadTrackedRuntimeStatus (juce::String);
    void updateMeasurementText();
    void updateHeadModelItdReport();
    void updateStatus (const juce::String&);
    void refreshDisplayedStatusText();
    void notifyAnalysisStateChanged();
    void refreshBypassButton();
    void refreshDelayRange();
    void rebuildModeOptions();
    void refreshPresetOptions();
    // A design job cannot be safely interrupted inside the solver. Mark its
    // result stale instead, then let the single worker finish before the
    // latest queued request starts.
    void invalidateInFlightDesignJob();
    void queueAutoDesignRefresh();
    bool isStaticDesignOutdated() const noexcept;
    void applySpatialProcessingModeContractChange();
    bool shouldShowSharedHrirExportButton() const noexcept;
    bool isPersonalizedStaticModeSelected() const noexcept;
    bool isSharedDummyStaticModeSelected() const noexcept;
    bool isHeadTrackingModeSelected() const noexcept;
    bool isSharedTrackingModeSelected() const noexcept;
    bool isPublicStaticModeSelected() const noexcept;
    DesignInputKind getCurrentDesignInputKind() const noexcept;
    xtc_mode::DesignRequestToken getCurrentDesignRequestToken() const noexcept;
    void restoreStateFromStore();
    void restoreCachedMeasurementIfAvailable();
    void cacheCurrentMeasurementIfAvailable();
    void saveStateToStore();
    void flushStateToStore (bool forceSave);
    adaptive::Settings buildCurrentSettings() const;
    XtcPreset buildCurrentPreset (juce::String name) const;
    void applyPreset (const XtcPreset&, bool regenerate = true);
    void savePresetAsNew();
    void savePresetOverwrite();
    void deleteSelectedPreset();
    void changeListenerCallback (juce::ChangeBroadcaster* source) override;
    void timerCallback() override;
    int getMeasurementCardHeight (int width) const;
    int getSourceActionsHeight (int availableWidth) const;
    int getSettingsCardHeight (int width) const;
    std::array<int, 7> getCardHeights (int width) const;
    void updateMeasurementReport();
    static std::unique_ptr<juce::TextEditor> makeDiagnosticReport (const juce::String&);
    void showDiagnosticReport (const juce::String& title, const juce::TextEditor& source);
    void refreshParentLayout();
    void refreshModeUi();

    AppStateStore& appStateStore;
    AudioEngine& audioEngine;
    head_tracking::HeadTrackingService& headTrackingService;
    std::function<void()> headTrackingPageRequested;
    juce::TextButton headTrackingMonitorButton { juce::String::fromUTF8("머리 추적 상태·정렬·복원") };
    std::shared_ptr<BrirData> measurement;
    std::shared_ptr<BrirData> activePersonalizedMeasurement;
    std::shared_ptr<BrirData> sharedDummyMeasurement;
    std::shared_ptr<BrirData> activeHeadTrackedMeasurement;
    std::shared_ptr<adaptive::Design> activeDesign;
    std::shared_ptr<DesignedFilterSet> activeStaticFilters;
    std::shared_ptr<HeadTrackedBrirBundle> headTrackedBundle;
    struct SavedTrackingMetadata
    {
        head_tracking::LateralCoordinateSpace coordinateSpace {};
        double rawLateralSpan = 0.0;
        int leftDirectionSign = 0;
        juce::String trackingSource;
        juce::String fingerprint;
    };
    std::optional<SavedTrackingMetadata> savedTrackingMetadata;
    bool restoredSystemPresetArtifacts = false;
    enum class RoomStatus { current, needsMeasurement, needsDesign };
    RoomStatus staticRoom = RoomStatus::current, trackedRoom = RoomStatus::current;
    bool measuredSourceOutdated() const noexcept;
    std::array<std::shared_ptr<BrirData>, headTrackedBankSize> headTrackedMeasurements;
    std::array<std::shared_ptr<adaptive::Design>, headTrackedBankSize> headTrackedDesigns;
    std::array<std::shared_ptr<DesignedFilterSet>, headTrackedBankSize> headTrackedFilters;
    std::array<std::shared_ptr<AudioEngine::PreparedStaticFilterInstall>,
               headTrackedBankSize>
        headTrackedPreparedInstalls;
    std::shared_ptr<const spatial::RmsFirBank> headTrackedRmsReference;
    // Actual cell C, distinct from the deliberately shared centre RMS reference.
    std::array<std::shared_ptr<const spatial::RmsFirBank>,headTrackedBankSize> headTrackedSceneCoefficients;
    struct ScenePhysicalTrackingState
    {
        std::weak_ptr<spatial::SpatialGraph> graph;
        int bankGeneration=-1,seedCell=-1,requestedCell=-1;
        std::uint64_t inputRevision=0,referenceGeneration=0;
        bool needsPrime=true;
        head_tracking::YawCellSelector selector{};
        spatial::ListenerRotation rotation;
    } scenePhysicalTracking;
    std::array<int, headTrackedBankSize> headTrackedPrepareGenerationInFlight {};
    std::unique_ptr<PendingStaticDesignInstall> pendingStaticDesignInstall;
    head_tracking::YawCellSelector headTrackedSelector;
    AnalysisStateChangedCallback analysisStateChangedCallback;
    juce::ThreadPool designPool { 1 };
    juce::ThreadPool cacheLoadPool { 1 };
    MeasurementCacheLoadCoordinator cacheLoadCoordinator;
    std::atomic<int> latestDesignGeneration { 0 };
    std::shared_ptr<std::atomic<bool>> designCancellation = std::make_shared<std::atomic<bool>>(false);
    std::uint64_t designInputRevision = 0;
    int activeHeadTrackedBankGeneration = 0;
    int audibleHeadTrackedBankGeneration = 0;
    int audibleHeadTrackedCell = -1;
    int desiredHeadTrackedCell = (int) headTrackedBankSize / 2;
    int pendingHeadTrackedCell = -1;
    int pendingHeadTrackedOriginCell = -1;
    int pendingHeadTrackedBankGeneration = 0;
    std::uint64_t pendingHeadTrackedInputRevision = 0;
    std::uint64_t pendingHeadTrackedTransitionId = 0;
    int pendingCleanBypassHeadTrackedCell = -1;
    HeadTrackedCleanBypassReason pendingHeadTrackedCleanBypassReason =
        HeadTrackedCleanBypassReason::none;
    std::unique_ptr<juce::FileChooser> measurementChooser;
    std::unique_ptr<juce::FileChooser> exportChooser;
    std::vector<XtcPreset> xtcPresets;
    juce::String selectedPresetName;
    juce::String baseStatusText;
    bool autoDesignRefreshPending = false;
    // A scene and its warming replacement may both outlive the static FIR
    // from which each was compiled. Keep their analysis inputs separate.
    struct AnalysisInput
    {
        std::shared_ptr<BrirData> measurement;
        std::shared_ptr<adaptive::Design> design;
        std::shared_ptr<DesignedFilterSet> filters;
        int trackingCell = -1;
    };
    using Scene = std::shared_ptr<spatial::SpatialGraph>;
    struct SceneAnalysis
    {
        std::weak_ptr<spatial::SpatialGraph> graph;
        // One partition may already be rendering while newer requests coalesce.
        AnalysisInput active, committed, queued;
        std::uint64_t committedGeneration = 0, queuedGeneration = 0;
        bool retained = false;

        AnalysisInput current (std::uint64_t generation) const noexcept
        {
            if (queued.filters && generation == queuedGeneration) return queued;
            if (committed.filters && generation == committedGeneration) return committed;
            return active;
        }
    };
    AnalysisInput installedAnalysis() const noexcept;
    AnalysisInput analysisInput() const noexcept;
    const SceneAnalysis* findSceneAnalysis (const Scene&) const noexcept;
    SceneAnalysis& rememberSceneAnalysis (const Scene&, const Scene& other);
    void recordSceneRequest (const Scene&, const spatial::TrackedBrirField::TrackingStats&, int cell);
    void enqueueSceneListenerPose (const spatial::ListenerPose&, const Scene& audible);
    std::array<SceneAnalysis, 2> sceneAnalysis;
    const AnalysisInput* notifyingAnalysis = nullptr;
    std::weak_ptr<DesignedFilterSet> lastAnalysisFilters;
    XtcPlayback lastAnalysisPlayback = XtcPlayback::notUsed;
    bool headTrackedBankCurrentBeforeDesign = false;
    // Settings changed after the installed static filter, and no design replaced it yet.
    bool staticDesignStale = false;
    uint32_t designStartedMs = 0;
    bool startupAutoGeneratePending = false;
    bool startupBypassRestorePending = false;
    bool startupBypassState = true;
    bool designJobInFlight = false;
    bool suppressAutoDesignRefresh = false;
    bool headTrackedBankStale = true;
    std::uint64_t lastHeadTrackingReferenceGeneration = 0;
    std::uint64_t lastHeadTrackedPoseSequence = 0;
    bool headTrackedSelectorNeedsPrime = true;
    bool stateSavePending = false;
    bool developerModeEnabled = false;
    uint32_t lastDesignSettingsChangeMs = 0;
    uint32_t lastStateSettingsChangeMs = 0;
    DesignInputKind activeDesignInputKind = DesignInputKind::none;
    juce::String activeDesignInputSummary;
    shared_dummy_head::Settings sharedDummyHeadSettings;
    shared_dummy_head::TrackingSettings sharedTrackingSettings;
    // Retain removed Dynamic/Residual values only as opaque migration payload.
    // They no longer affect UI, design, analysis, or realtime audio.
    double persistedSpeakerResponseCeilingDb = -6.0;
    double persistedAdaptiveWindowMs = 20.0;
    double persistedAdaptiveHopMs = 10.0;
    std::vector<double> persistedResidualCrossTargetBandsDb;
    juce::Component::SafePointer<juce::DialogWindow> sharedHrirSettingsWindow;
    juce::Component::SafePointer<juce::DialogWindow> sharedTrackingSettingsWindow;
    juce::String headTrackedRuntimeStatus;
    uint32_t lastSlowTimerRefreshMs = 0;

    juce::TextButton loadMeasurementButton { juce::String::fromUTF8("BRIR WAV 가져오기…") };
    juce::TextButton exportSharedHrirButton { juce::String::fromUTF8("현재 공유 HRIR 내보내기") };
    juce::TextButton exportFiltersButton { juce::String::fromUTF8("4채널 XTC FIR 내보내기…") };
    juce::TextButton sharedTrackingHrirButton { juce::String::fromUTF8("공유 HRIR 설정") };
    juce::TextButton generateButton { juce::String::fromUTF8("XTC 생성") };
    juce::TextButton cancelGenerateButton { juce::String::fromUTF8("생성 취소") };
    juce::TextButton clearFiltersButton { juce::String::fromUTF8("XTC 지우기") };
    juce::TextButton bypassXtcFilterButton { juce::String::fromUTF8("XTC 우회") };
    juce::ToggleButton muteLeftToggle { juce::String::fromUTF8("L 음소거") };
    juce::ToggleButton muteRightToggle { juce::String::fromUTF8("R 음소거") };
    juce::TextButton newPresetButton { juce::String::fromUTF8("새 설정") };
    juce::TextButton savePresetButton { juce::String::fromUTF8("저장") };
    juce::TextButton deletePresetButton { juce::String::fromUTF8("삭제") };
    juce::ComboBox presetBox;

    juce::TextEditor measurementSummaryEditor;
    juce::TextEditor statusEditor;
    juce::Label sourceSummaryLabel, generationSummaryLabel, itdSummaryLabel;
    juce::Label playbackStateLabel, trackingHintLabel;
    juce::TextButton sourceDetailsButton { juce::String::fromUTF8("소스 상세…") };
    juce::TextButton generationDetailsButton { juce::String::fromUTF8("생성 결과…") };
    juce::TextButton itdDetailsButton { juce::String::fromUTF8("ITD 결과…") };
    juce::Component::SafePointer<juce::DialogWindow> diagnosticWindow;
    juce::Label preampLabel;
    std::unique_ptr<RuntimePeakMeterComponent> runtimePeakMeter;
    juce::Slider preampSlider { juce::Slider::LinearHorizontal, juce::Slider::TextBoxRight };
    juce::Label trGainLabel;
    juce::Slider trGainSlider { juce::Slider::LinearHorizontal, juce::Slider::TextBoxRight };
    double legacyBypassGainOffsetDb = 0.0;
    juce::Label bypassGainLabel;
    juce::Slider bypassGainSlider { juce::Slider::LinearHorizontal, juce::Slider::TextBoxRight };
    GeneratorSettingsComponent generatorControls;
    juce::Label filterLengthLabel;
    juce::ComboBox filterLengthBox;
    juce::Label designDelayLabel;
    juce::Label automaticDelayValue;
    juce::Slider designDelaySlider { juce::Slider::LinearHorizontal, juce::Slider::TextBoxRight };
    juce::Label designConditioningModeLabel;
    juce::ComboBox designConditioningModeBox;
    juce::Label designFdwCyclesLabel;
    juce::Slider designFdwCyclesSlider { juce::Slider::LinearHorizontal, juce::Slider::TextBoxRight };
    juce::Label designTimeWindowLabel;
    juce::Slider designTimeWindowSlider { juce::Slider::LinearHorizontal, juce::Slider::TextBoxRight };
    juce::Label publicStaticMaximumColorationLabel;
    juce::Slider publicStaticMaximumColorationSlider { juce::Slider::LinearHorizontal, juce::Slider::TextBoxRight };
    juce::Label publicStaticMinimumRegularizationLabel;
    juce::Slider publicStaticMinimumRegularizationSlider { juce::Slider::LinearHorizontal, juce::Slider::TextBoxRight };
    juce::ToggleButton headModelItdToggle { juce::String::fromUTF8("머리 모델 ITD 보정") };
    juce::TextButton headModelItdSetupButton { juce::String::fromUTF8("ITD 모델 설정") };
    juce::TextEditor headModelItdReportEditor;
    juce::String lastHeadModelItdAttempt;
    juce::Label modeLabel;
    juce::ComboBox modeBox; // Persistence / processing mode IDs remain unchanged.
    juce::Label sourceFamilyLabel;
    juce::ComboBox sourceFamilyBox;
    juce::ComboBox sourceLayoutBox;

    int spatializerHeaderHeight = 0;
    juce::Rectangle<int> levelsCard;
    juce::Rectangle<int> actionsCard;
    juce::Rectangle<int> measurementCard;
    juce::Rectangle<int> settingsCard;
    juce::Rectangle<int> correctionCard;
    juce::Rectangle<int> latencyCard;
};
} // namespace xtc
