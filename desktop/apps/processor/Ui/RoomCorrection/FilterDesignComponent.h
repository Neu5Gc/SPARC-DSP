#pragma once

#include "JuceIncludes.h"
#include "Measurements/RoomCorrectionApplyRequest.h"
#include "Measurements/RoomCorrectionWorkspace.h"
#include "Measurements/RoomCorrectionSystemDesign.h"
#include "Ui/Common/MeasurementResultPlotComponent.h"
#include "HardwareOutputProcessingComponent.h"
#include "RoomCorrectionContext.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

namespace xtc
{
class AppStateStore;
class AudioEngine;
class RoutingComponent;

/** Filter Design is a session-only editor over RoomCorrectionWorkspace.  It
    deliberately hands accepted filters to Routing through the existing
    file-backed RoomCorrectionApplyRequest path rather than installing audio
    state itself. */
class FilterDesignComponent final : public juce::Component,
                                    private juce::ChangeListener,
                                    private juce::AsyncUpdater,
                                    private juce::Timer
{
public:
    struct Callbacks
    {
        /** Returns the topology that is active now, not the topology that was
            current when the measurement was captured. */
        std::function<std::optional<measurements::RoomCorrectionTargetSnapshot>()> currentOutputTopology;
    };

    FilterDesignComponent (AppStateStore&,
                           std::shared_ptr<measurements::RoomCorrectionWorkspace>,
                           Callbacks,
                           RoutingComponent&,
                           AudioEngine&);
    ~FilterDesignComponent() override;

    int getPreferredContentHeight (int width) const noexcept;
    void paint (juce::Graphics&) override;
    void resized() override;
    void visibilityChanged() override;
    void activatePage();
    void setPreferredContentSizeChangedCallback (std::function<void()>);

private:
    friend struct FilterDesignComponentTestAccess;
    class PreviewJob;
    class RecommendationJob;
    class SystemDesignJob;
    void handleSystemDesignResult (std::uint64_t, std::uint64_t,
        measurements::RoomCorrectionWorkspace::Snapshot,
        RoutingState, measurements::RoomCorrectionSystemAlignment, juce::String);
    void launchSystemDesign (bool recommend);
    void timerCallback() override;
    void scheduleTechnicalPreview();
    void suggestTechnicalSetup();
    void installRecommendation (std::uint64_t, std::uint64_t, measurements::TechnicalCorrectionRecommendation);
    void commitSharedTechnicalSettings (measurements::CorrectionSettings, bool selectedRoleChanged);
    class StableConditioningCache;

    void changeListenerCallback (juce::ChangeBroadcaster*) override;
    void handleAsyncUpdate() override;
    void observeWorkspaceRevision (std::uint64_t);
    void refreshFromWorkspace();
    void refreshMetadataFromWorkspace();
    void syncControlsFromSelectedEntry();
    void syncTargetControls();
    void commitTargetCurve();
    void refreshCorrectionCurtainBounds();
    void refreshManualPointSelector();
    void selectManualPoint();
    void selectManualPointMatching (double frequencyHz, double offsetDb);
    void addManualPoint();
    void addManualPointFromPlot (double frequencyHz, double valueDb);
    void updateManualPoint();
    void deleteManualPoint();
    void commitSelectedSettings();
    void upgradeSelectedEntryToStable();
    void startPreview();
    void handlePreviewResult (std::uint64_t generation,
                              std::uint64_t workspaceRevision,
                              juce::String stableId,
                              std::uint64_t sourceRevision,
                              measurements::RoomCorrectionDesignPreview preview);
    void applyPreviews();
    void exportSelectedFir();
    void refreshPlot (const measurements::RoomCorrectionWorkspace::Snapshot& snapshot);
    void previewPlotEdit (const juce::String& stableId, double frequencyHz, std::optional<double> valueDb);
    void handlePlotEdit (const juce::String& stableId,
                         double frequencyHz,
                         std::optional<double> valueDb);
    void setStatus (juce::String);
    void selectResponseForOutput (int outputIndex);
    void syncSelectedOutputHighlight (
        const measurements::RoomCorrectionWorkspace::Snapshot&);
    void syncSelectedOutputHighlight (
        const measurements::MeasurementResultSet&,
        const std::vector<measurements::RoomCorrectionDesignEntry>&,
        bool targetCurveInitialised);
    void setActionAvailability (bool previewEnabled,
                                juce::String previewReason,
                                bool applyEnabled,
                                juce::String applyReason);

    AppStateStore& appStateStore;
    std::shared_ptr<measurements::RoomCorrectionWorkspace> workspace;
    Callbacks callbacks;
    RoutingComponent& routing;
    AudioEngine& audioEngine;
    std::optional<RoutingState> previewRouting;
    measurements::RoomCorrectionFeedSettings previewFeeds;
    room_ui::ApplyFeedback feedback;
    juce::String applyOutcome;
    std::uint64_t applyEpoch = 0;
    measurements::RoomCorrectionSystemAlignment systemAlignment;
    std::uint64_t systemAlignmentRevision = 0;
    HardwareOutputProcessingComponent hardwareOutputStrip;
    juce::ThreadPool previewPool { 1 };
    std::shared_ptr<std::atomic<std::uint64_t>> previewGeneration = std::make_shared<std::atomic<std::uint64_t>> (0);
    std::shared_ptr<StableConditioningCache> stableConditioningCache;
    juce::String selectedStableId;
    int selectedManualOutputIndex=-1;
    std::vector<juce::String> responseIds;
    std::uint64_t observedWorkspaceRevision = 0;
    std::uint64_t observedPlotRevision = 0;
    std::uint64_t activePreviewGeneration = 0;
    bool hasObservedWorkspaceRevision = false;
    bool hasObservedPlotRevision = false;
    bool workspaceUiRefreshPending = false;
    bool workspacePlotRefreshPending = false;
    bool synchronisingControls = false;
    int pendingPreviewCount = 0;
    juce::String batchPreviewError;
    std::uint64_t activeRecommendationGeneration = 0;
    std::function<void()> preferredContentSizeChangedCallback;

    juce::Label responseLabel { {}, juce::String::fromUTF8("응답") };
    juce::ComboBox responseSelector;
    juce::ToggleButton includeToggle { juce::String::fromUTF8("설계에 포함") };
    juce::ToggleButton restrictedRoleApprovalToggle { juce::String::fromUTF8("제한된 출력 사용 승인") };
    juce::TextButton suggestButton { juce::String::fromUTF8("목표 제안") };
    juce::Label firLengthLabel { {}, juce::String::fromUTF8("FIR 길이") };
    juce::ComboBox firLengthSelector;
    juce::Label correctionRangeLabel { {}, juce::String::fromUTF8("보정 대역") };
    juce::Slider correctionLowSlider { juce::Slider::LinearHorizontal, juce::Slider::TextBoxRight };
    juce::Slider correctionHighSlider { juce::Slider::LinearHorizontal, juce::Slider::TextBoxRight };
    juce::Label limitsLabel { {}, juce::String::fromUTF8("최대 부스트") };
    juce::Slider maximumBoostSlider { juce::Slider::LinearHorizontal, juce::Slider::TextBoxRight };
    juce::Label crossoverLabel { {}, juce::String::fromUTF8("크로스오버") };
    juce::ComboBox crossoverSelector;
    juce::Slider crossoverFrequencySlider { juce::Slider::LinearHorizontal, juce::Slider::TextBoxRight };
    juce::ComboBox crossoverOrderSelector;
    juce::Label conditioningLabel { {}, juce::String::fromUTF8("설계 정책") };
    juce::Label conditioningStatusLabel;
    juce::TextButton upgradeLegacyButton { juce::String::fromUTF8("Stable 방식으로 전환") };
    juce::Label targetLevelLabel { {}, juce::String::fromUTF8("목표 레벨") };
    juce::Slider targetLevelSlider { juce::Slider::LinearHorizontal, juce::Slider::TextBoxRight };
    juce::Label targetTiltLabel { {}, juce::String::fromUTF8("전체 대역 기울기") };
    juce::Slider targetTiltSlider { juce::Slider::LinearHorizontal, juce::Slider::TextBoxRight };
    juce::ToggleButton bassShelfToggle { juce::String::fromUTF8("저역 셸프") };
    juce::Slider bassShelfCornerSlider { juce::Slider::LinearHorizontal, juce::Slider::TextBoxRight };
    juce::Slider bassShelfGainSlider { juce::Slider::LinearHorizontal, juce::Slider::TextBoxRight };
    juce::Label manualPointLabel { {}, juce::String::fromUTF8("수동 목표점") };
    juce::ComboBox manualPointSelector;
    juce::Slider manualPointFrequencySlider { juce::Slider::LinearHorizontal, juce::Slider::TextBoxRight };
    juce::Slider manualPointDbSlider { juce::Slider::LinearHorizontal, juce::Slider::TextBoxRight };
    juce::ToggleButton placeManualPointsToggle { juce::String::fromUTF8("그래프에 목표점 배치") };
    juce::TextButton addManualPointButton { juce::String::fromUTF8("추가") };
    juce::TextButton updateManualPointButton { juce::String::fromUTF8("수정") };
    juce::TextButton deleteManualPointButton { juce::String::fromUTF8("삭제") };
    juce::TextButton generatePreviewButton { juce::String::fromUTF8("미리 보기") };
    juce::TextButton applyButton { juce::String::fromUTF8("보정 세트 적용") };
    juce::Label delaySearchLabel { {}, juce::String::fromUTF8("지연 탐색 (± ms)") };
    juce::Slider delaySearchSlider { juce::Slider::LinearHorizontal, juce::Slider::TextBoxRight };
    juce::TextButton exportFirButton { juce::String::fromUTF8("FIR WAV 내보내기") };
    std::unique_ptr<juce::FileChooser> exportFirChooser;
    juce::Label statusLabel;
    measurement_ui::MeasurementResultPlotComponent plot;
};
} // namespace xtc
