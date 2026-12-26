#pragma once

#include "JuceIncludes.h"

#include "Audio/Engine/AudioEngine.h"
#include "Brir/BrirPreviewPlotUtils.h"
#include "Brir/BrirData.h"
#include "Persistence/AppStateStore.h"
#include "Ui/Xtc/XtcSessionStatus.h"

#include "Xtc/Adaptive/AdaptiveXtcTypes.h"
#include "Xtc/Evaluation/XtcAnalysis.h"

#include <atomic>
#include <array>
#include <functional>
#include <map>
#include <memory>
#include <vector>

namespace xtc
{
class AnalysisComponent : public juce::Component,
                          private juce::AsyncUpdater,
                          private juce::Timer
{
public:
    AnalysisComponent (AppStateStore&, AudioEngine&);
    ~AnalysisComponent() override;

    int getPreferredContentHeight (int width) const;
    void paint (juce::Graphics&) override;
    void resized() override;
    void visibilityChanged() override;

    void setAnalysisData (std::shared_ptr<BrirData>,
                          std::shared_ptr<adaptive::Design>,
                          std::shared_ptr<DesignedFilterSet> staticFilters = nullptr);
    void setDeveloperModeEnabled (bool shouldEnable);
    void forceRefresh();
    void refreshIfPending();
    bool captureCurrentComparisonReference();
    void clearComparisonReference();
    bool hasComparisonReference() const noexcept { return comparisonReference != nullptr; }
    std::function<void()> onOpenSourceRequested;

private:
    friend struct AnalysisShutdownChecks;
    friend struct XtcSessionStatusTestAccess;
    struct JobShutdownState
    {
        std::atomic<bool> requested { false };
        // The latest wanted results. A job of an older generation stops early.
        std::atomic<uint64_t> analysisGeneration { 0 }, displayGeneration { 0 };
        // Empty in production; configured before dispatch by deterministic tests.
        // Observers own their synchronization and never access the UI owner.
        std::function<void (const char*)> checkpoint;
    };
    void shutdownAnalysisJobs (int graceMilliseconds = 2000);
    using OutputSelection = AnalysisOutputSide;

    class PlotCardComponent;
    class WaveformCardComponent;
    class AnalysisJob;
    class DisplayJob;
    struct WaveformPlotSeries
    {
        juce::String name;
        juce::Colour colour;
        WaveformPreviewSeries preview;
        std::shared_ptr<const std::vector<float>> taps;
        bool defaultVisible = true;
        AnalysisOutputSide outputSide = AnalysisOutputSide::both;
    };
    struct WaveformPlotData
    {
        juce::String title;
        juce::String subtitle;
        juce::String emptyMessage;
        bool rmsMode = false;
        int sampleCount = 0;
        double sampleRate = 0.0;
        std::vector<WaveformPlotSeries> series;
    };
    using TimePlots = std::array<WaveformPlotData, 2>;
    static std::shared_ptr<const TimePlots> buildFilterTimePlots (const DesignedFilterSet*);
    static AnalysisResult buildFilterOnlyAnalysis (const DesignedFilterSet&);
    void requestRebuild();
    void handleAsyncUpdate() override;
    bool needsSeparateAnalysisDesign() const;
    void rebuildPlots();
    void startAnalysisBuild();
    void handleAnalysisBuildResult (uint64_t generation,
                                    std::shared_ptr<adaptive::Design> generatedAnalysisDesign,
                                    AnalysisResult rawResult,
                                    bool usedSeparateAnalysisDesign,
                                    double measurementGain,
                                    std::shared_ptr<const TimePlots> timePlots);
    void startDisplayBuildFromRawCache();
    void handleDisplayBuildResult (uint64_t generation, AnalysisResult displayResult,
                                   std::shared_ptr<const TimePlots> timePlots);
    void installDisplayResultToUi();
    void installEmptyResult();
    void setJobInFlight (bool);
    void refreshBusyState();
    double comparisonLevelOffsetDb() const;
    BrirConditioningMode effectiveConditioningMode() const noexcept;
    XtcPlayback xtcPlayback() const;
    juce::String xtcUseText() const;
    void updateXtcUseTimer();
    void timerCallback() override;
    void rebuildDisplayPlotsFromRawCache();
    void clearPlotCards();
    void clearDisplayCaches();
    void populatePlotCardsFromAnalysisResult();
    void syncPlotCards (std::vector<AnalysisPlotData>);
    bool canReuseAnalysisDesign() const;
    void refreshSummaryText();
    void requestComparisonDisplay();
    void refreshDetailedDiagnosticsText();
    void refreshAnalysisConditioningControls();
    void refreshDetailsToggleText();
    void refreshDeveloperPreviewCards();
    void refreshParentLayout();
    bool shouldShowCanonicalControls() const;
    int getSummaryCardHeight (int width) const;
    bool hasAnalysisSource() const noexcept;
    void refreshEmptyState();
    std::array<int, 8> getControlGroupWidths() const;
    void applyOutputSelectionToPlots();
    void restoreStateFromStore();
    void saveStateToStore() const;

    AppStateStore& appStateStore;
    AudioEngine& audioEngine;
    juce::ThreadPool analysisPool { 1 };
    std::shared_ptr<JobShutdownState> jobShutdown = std::make_shared<JobShutdownState>();
    std::atomic<uint64_t>& latestAnalysisGeneration = jobShutdown->analysisGeneration;
    std::atomic<uint64_t>& latestDisplayGeneration = jobShutdown->displayGeneration;
    std::shared_ptr<BrirData> measurement;
    std::shared_ptr<adaptive::Design> design;
    std::shared_ptr<adaptive::Design> analysisDesign;
    std::shared_ptr<DesignedFilterSet> staticFilters;
    AnalysisCanonicalMode canonicalMode = AnalysisCanonicalMode::inPhase;
    AnalysisSmoothingMode smoothingMode = AnalysisSmoothingMode::octave12;
    std::shared_ptr<const AnalysisResult> rawAnalysisResult;
    std::shared_ptr<const AnalysisResult> comparisonReference;
    std::shared_ptr<const TimePlots> rawTimePlots, displayTimePlots, comparisonTimePlots;
    std::shared_ptr<const BrirData> comparisonMeasurement;
    juce::String comparisonProvenance;
    // Factor that scaled the BRIR to the common design peak, zero when unknown.
    double rawMeasurementGain = 0.0, comparisonMeasurementGain = 0.0;
    AnalysisResult analysisResult;

    juce::TextButton openSourceButton;
    juce::Label busyLabel;
    juce::String displayedXtcUse;
    juce::TextEditor summaryEditor;
    juce::TextEditor detailedDiagnosticsEditor;
    juce::TextButton diagnosticsToggleButton { juce::String::fromUTF8("상세 진단 펼치기") };
    juce::Label canonicalLabel;
    juce::ComboBox canonicalSelector;
    juce::Label outputLabel;
    juce::ComboBox outputSelector;
    juce::Label smoothingLabel;
    juce::ComboBox smoothingSelector;
    juce::Label analysisBrirLabel;
    juce::ComboBox analysisBrirSelector;
    juce::Label analysisFdwCyclesLabel;
    juce::Slider analysisFdwCyclesSlider { juce::Slider::LinearHorizontal, juce::Slider::TextBoxRight };
    juce::Label analysisTimeWindowLabel;
    juce::Slider analysisTimeWindowSlider { juce::Slider::LinearHorizontal, juce::Slider::TextBoxRight };
    juce::TextButton checkVisibleButton { juce::String::fromUTF8("선택") };
    juce::TextButton uncheckVisibleButton { juce::String::fromUTF8("선택 해제") };
    juce::TextButton refreshButton { juce::String::fromUTF8("새로 고침") };
    juce::TextButton keepReferenceButton { juce::String::fromUTF8("비교본 보관") };
    juce::TextButton clearReferenceButton { juce::String::fromUTF8("비교본 해제") };
    std::vector<std::unique_ptr<PlotCardComponent>> plotCards;
    std::unique_ptr<WaveformCardComponent> effectiveImpulseCard;
    std::unique_ptr<WaveformCardComponent> effectiveRmsCard;
    juce::Rectangle<int> summaryCard;
    bool diagnosticsExpanded = false;
    OutputSelection outputSelection = OutputSelection::both;
    BrirConditioningMode analysisMeasurementConditioningMode = BrirConditioningMode::original;
    double analysisMeasurementFdwCycles = 6.0;
    double analysisMeasurementTimeWindowMs = 10.0;
    bool developerModeEnabled = false;
    bool rebuildPendingWhileHidden = false;
    bool analysisJobInFlight = false;
    bool analysisRebuildPending = false;
    uint64_t rawAnalysisGeneration = 0;
    uint64_t completedDisplayGeneration = 0;
    uint64_t installedDisplayGeneration = 0;
    uint64_t processStateVersion = 1;
    uint64_t lastBuiltProcessStateVersion = 0;
    const BrirData* analysisDesignMeasurementSource = nullptr;
    const adaptive::Design* analysisDesignBaseSource = nullptr;
    BrirConditioningMode analysisDesignConditioningMode = BrirConditioningMode::original;
    double analysisDesignFdwCycles = 0.0;
    double analysisDesignTimeWindowMs = 0.0;
};
} // namespace xtc
