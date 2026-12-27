#pragma once
#include "JuceIncludes.h"
#include "Measurements/RoomCorrectionWorkspace.h"
#include "Measurements/RoomCorrectionStages.h"
#include "Ui/Common/MeasurementResultPlotComponent.h"
#include "HardwareOutputProcessingComponent.h"
#include "SupportGroups.h"
#include <atomic>

namespace xtc {
class AppStateStore; class AudioEngine; class RoutingComponent;
enum class RoomCorrectionStage { subIntegration, crossover, correction };

/** One shared session; page switches never create or run numerical work. */
class RoomCorrectionStageSession final : public juce::ChangeBroadcaster, private juce::ChangeListener
{
public:
    RoomCorrectionStageSession(AppStateStore&, std::shared_ptr<measurements::RoomCorrectionWorkspace>, RoutingComponent&, AudioEngine&);
    ~RoomCorrectionStageSession() override;
    measurements::RoomCorrectionStageSettings settings;
    std::shared_ptr<const measurements::RoomCorrectionStageResult> subs, crossover, correction;
    std::shared_ptr<measurements::RoomCorrectionWorkspace> workspace;
    RoutingComponent& routing;
    AudioEngine& engine;
    juce::String status;
    bool busy = false;
    RoomCorrectionStage activeStage = RoomCorrectionStage::crossover;
    std::uint64_t displayRevision = 1;
    bool crossoverRecipeReady = false, subRecipeReady = false;
    FractionalOctaveSmoothingMode displaySmoothing() const;
    void setDisplaySmoothing(FractionalOctaveSmoothingMode);
    void settingsChanged(RoomCorrectionStage);
    void generate(RoomCorrectionStage);
    void cancel();
    void apply();
    void choosePredictionExport();
    bool isPredictionCurrent() const;
    void useDelays(RoomCorrectionStage);
    bool isCurrent(RoomCorrectionStage) const;
    int subCount() const;
    std::shared_ptr<const measurements::RoomCorrectionStageResult> result(RoomCorrectionStage) const;
    std::function<void(RoomCorrectionStage)> onStageGenerated;
private:
    friend class RoomCorrectionStageJob;
    friend struct RcDirectPredictionUiTestAccess;
    void changeListenerCallback(juce::ChangeBroadcaster*) override;
    void finish(std::uint64_t, std::uint64_t, juce::String, juce::String, RoomCorrectionStage,
                measurements::RoomCorrectionStageResult, std::shared_ptr<const measurements::RoomCorrectionStageResult>);
    void refreshPrediction();
    void saveRecipe();
    void loadRecipe();
    void publish();
    std::unique_ptr<juce::FileChooser> predictionChooser;
    AppStateStore& store;
    juce::ThreadPool pool { 1 };
    std::shared_ptr<std::atomic<std::uint64_t>> generation = std::make_shared<std::atomic<std::uint64_t>>(0);
    std::uint64_t contextRevision = 0, replacementGeneration = 0, observedChangeRevision = 0;
    measurements::MicrophoneCalibrationState calibration;
    std::vector<double> displayedDelays;
    juce::String subSignature, crossoverSignature, correctionSignature, lastRoutingSignature;
    JUCE_DECLARE_WEAK_REFERENCEABLE(RoomCorrectionStageSession)
};

class StagedRoomCorrectionComponent final : public juce::Component, private juce::ChangeListener, private juce::AsyncUpdater
{
public:
    StagedRoomCorrectionComponent(std::shared_ptr<RoomCorrectionStageSession>, RoomCorrectionStage);
    ~StagedRoomCorrectionComponent() override;
    SupportGroups support;
    void setDeviceAction (std::function<void()> action) { hardware.setDeviceAction (std::move (action)); }
    void activatePage();
    void visibilityChanged() override;
    void parentHierarchyChanged() override { resized(); }
    void paint(juce::Graphics&) override;
    void resized() override;
    int getPreferredContentHeight(int width) const noexcept;
    void setPreferredContentSizeChangedCallback(std::function<void()> f) { sizeChanged=std::move(f); }
    std::function<void(RoomCorrectionStage)> onNavigate;
private:
    friend struct StagedRoomCorrectionTestAccess;
    friend struct RcSmoothingLiveTestAccess;
    friend struct RcDirectPredictionUiTestAccess;
    void changeListenerCallback(juce::ChangeBroadcaster*) override;
    void handleAsyncUpdate() override;
    void refresh();
    void refreshPlot();
    std::vector<measurement_ui::MeasurementPlotSeries> buildPlotSeries (double& sampleRate) const;
    void previewTargets();
    void handleTargetEdit (const juce::String&, double, std::optional<double>, bool commitEdit);
    void commit();
    std::shared_ptr<RoomCorrectionStageSession> session;
    RoomCorrectionStage stage;
    HardwareOutputProcessingComponent hardware;
    measurement_ui::MeasurementResultPlotComponent plot;
    juce::Label lowLabel { {}, juce::String::fromUTF8("보정 범위 (Hz)") }, boostLabel { {}, juce::String::fromUTF8("최대 증폭") },
        delayLabel { {}, juce::String::fromUTF8("지연 탐색 (+/- ms)") }, crossoverLabel { {}, juce::String::fromUTF8("크로스오버 주파수") },
        orderLabel { {}, juce::String::fromUTF8("Linkwitz-Riley 차수") }, targetLabel { {}, juce::String::fromUTF8("목표 레벨") }, statusLabel;
    juce::Slider low, high, boost, delay, frequency, target;
    juce::ComboBox order;
    juce::TextButton generate { juce::String::fromUTF8("필터 생성") }, apply { juce::String::fromUTF8("출력에 적용") },
        next { juce::String::fromUTF8("보정으로 계속") }, cancel { juce::String::fromUTF8("취소") }, useDelay { juce::String::fromUTF8("계산한 지연 복원") },
        exportPrediction { juce::String::fromUTF8("예측 WAV 내보내기") };
    double plotSampleRate = 48000;
    bool plotHasSubs = false;
    bool syncing=false;
    int selectedOutput=-1;
    std::uint64_t shownRevision=0;
    std::function<void()> sizeChanged;
};
}
