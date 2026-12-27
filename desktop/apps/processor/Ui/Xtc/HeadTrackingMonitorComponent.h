#pragma once

#include "JuceIncludes.h"
#include "Ui/Settings/HeadTrackingPreferencesComponent.h"
#include "HeadTracking/HeadTrackingService.h"
#include "HeadTrackingMonitorState.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>

namespace xtc
{
class HeadTrackingMonitorComponent final : public juce::Component,
                                           private juce::Timer,
                                           private juce::AsyncUpdater
{
public:
    HeadTrackingMonitorComponent (
        head_tracking::HeadTrackingService&,
        std::function<HeadTrackingMonitorProcessingState()> provider,
        std::function<void()> openGeometry);
    ~HeadTrackingMonitorComponent() override;

    [[nodiscard]] int getPreferredHeight (int width) const noexcept;
    [[nodiscard]] int getPreferredContentHeight (int width) const noexcept { return getPreferredHeight (width); }
    void activatePage();
    void setPreferredContentSizeChangedCallback(std::function<void()> callback){sizeChanged=std::move(callback);}
    std::function<bool(bool,bool,std::function<void(juce::String,bool)>)> requestTracker;
    std::function<void()> showPreferences;
    void attachPreferences(HeadTrackingPreferencesComponent&);
    void openPreferences();
    void refreshFromService();
    void visibilityChanged() override;
    void parentHierarchyChanged() override;
    void paint (juce::Graphics&) override;
    void resized() override;

private:
    friend struct HeadTrackingMonitorTestAccess;
    class LandmarkView;
    class OrientationView;
    class PositionView;
    class CellView;
    class RestartJob;

    static head_tracking::Pose6D displayAngles (head_tracking::Pose6D, bool mirror) noexcept;
    void handleAsyncUpdate() override;
    void timerCallback() override;
    void updateVisibility();
    void restartInput();
    void finishRestart (int generation, head_tracking::HeadTrackingConfigApplyResult);
    void setActionMessage (juce::String, bool error = false);
    void applySnapshot (const head_tracking::HeadTrackingRuntimeSnapshot&,
                        const HeadTrackingMonitorProcessingState&, double nowSeconds);
    void updateReceivedRate (const head_tracking::HeadTrackingRuntimeSnapshot&, double nowSeconds);

    head_tracking::HeadTrackingService& service;
    std::function<HeadTrackingMonitorProcessingState()> processingProvider;
    std::function<void()> openGeometryCallback;
    juce::ThreadPool controlPool { 1 };
    int restartGeneration = 0;
    bool restartBusy = false;
    double rateWindowStartSeconds = 0.0;
    std::uint64_t rateWindowStartSamples = 0;
    juce::String rateSourceIdentity;
    std::optional<double> receivedRateHz;

    std::unique_ptr<LandmarkView> landmarks;
    std::unique_ptr<OrientationView> orientation;
    std::unique_ptr<PositionView> position;
    std::unique_ptr<CellView> cells;
    juce::Rectangle<int> inputCard, alignmentCard, processingCard;

    juce::Label title { {}, "Head Tracking" };
    juce::Label description;
    juce::ComboBox sourceChoice;
    juce::TextButton connectButton, diagnostics;
    std::function<void()> sizeChanged;
    bool applying=false,sourceEdited=false;
    juce::Component::SafePointer<HeadTrackingPreferencesComponent> preferences;
    juce::TextButton settingsButton {juce::String::fromUTF8("웹캠 · 추적 설정")};
    void refreshLayout(){resized();if(sizeChanged)sizeChanged();repaint();}
    juce::Label inputTitle { {}, "INPUT" };
    juce::Label inputState;
    juce::Label sourceLabel;
    juce::Label lifecycleLabel;
    juce::Label rateLabel;
    juce::Label qualityLabel;
    juce::Label inputMessage;
    juce::TextButton restartButton { "Restart input" };
    juce::Label alignmentTitle { {}, "LISTENING CENTRE" };
    juce::Label alignmentInstructions;
    juce::Label referenceLabel;
    juce::TextButton recenterButton { "Recenter" };
    juce::TextButton restoreButton { "Restore previous centre" };
    juce::TextButton clearButton { "Clear centre" };
    juce::TextButton geometryButton { "Listener setup & calibration" };
    juce::Label actionMessage;
    juce::Label processingTitle { {}, "SPATIAL PROCESSING" };
    juce::Label modeLabel;
    juce::Label filterLabel;
    juce::Label processingDetail;
    juce::Label headroomDetail;
    juce::Label coordinateLabel;
};
} // namespace xtc
