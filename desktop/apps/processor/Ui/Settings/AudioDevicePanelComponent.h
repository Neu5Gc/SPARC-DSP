#pragma once
#include "../StudioModal.h"

#include "Common/StudioCards.h"
#include "JuceIncludes.h"

#include "Audio/Engine/AudioEngine.h"
#include "OptionsTerminalComponent.h"
#include "Persistence/AppStateStore.h"
#include "MeasurementDevicePanel.h"
#include "Common/MeasurementMicrophoneSelector.h"

namespace xtc
{
namespace measurement_ui { void notifyMicrophoneChanged (MeasurementAudioEngine&); }
class OutputDeviceSelectorComponent;
class PhysicalInputChannelsComponent;

class AudioDevicePanelComponent final : public MeasurementDevicePanel,
                                        private juce::ChangeListener,
                                        private juce::Timer,
                                        private juce::AsyncUpdater
{
public:
    enum class LayoutMode
    {
        options,
        measurementSidebar
    };

    juce::String inputSummary() const;
    juce::String outputSummary() const;
    bool studioCompact=false;
    AudioDevicePanelComponent (AppStateStore&, AudioEngine&, LayoutMode = LayoutMode::options);
    ~AudioDevicePanelComponent() override;

    void paint (juce::Graphics&) override;
    void resized() override;
    int getPreferredHeight (int width) const override;
    void setMeasurementCaptureActive (bool active) override;
    void setPreferredHeightChangedCallback (std::function<void()> callback) override;
    void appendMeasurementLogLine (const juce::String& line) override;
    juce::String getDebugReport() const override;
    void setTerminalCommandHandler (std::function<juce::String (const juce::String&)> handler);
    // The owner resets both live devices and persisted selections. Empty means success.
    void setAudioDeviceResetHandler (std::function<juce::String()> handler);

private:
    friend struct DevicePanelRefreshTestAccess;
    friend struct AsioInputTestAccess;
    friend struct AudioDeviceResetTestAccess;
    void requestAudioDeviceReset();
    void finishAudioDeviceResetConfirmation (int choice);
    void requestPresentationRefresh();
    void handleAsyncUpdate() override;
    void updateActivity();
    void refreshEditingPolicy();
    class VisibilityWatcher final : public juce::ComponentMovementWatcher
    {
    public:
        explicit VisibilityWatcher (AudioDevicePanelComponent& panel)
            : juce::ComponentMovementWatcher (&panel), owner (panel) {}
        void componentMovedOrResized (bool, bool) override {}
        void componentPeerChanged() override { owner.updateActivity(); }
        void componentVisibilityChanged() override { owner.updateActivity(); }
    private:
        AudioDevicePanelComponent& owner;
    };
    void changeListenerCallback (juce::ChangeBroadcaster* source) override;
    void timerCallback() override;
    int getInputSettingsHeight (int width) const;
    void refreshInputSourceControls();
    void refreshCommonOutputTimingControls();
    void refreshAuxOutputControls();
    void refreshLoopbackDeviceList();
    void applyInputSourceSelection();
    void applyCommonOutputTimingSelection();
    void addAuxOutputDevice();
    void removeAuxOutputDevice (int index);
    void saveInputSourceState() const;
    void saveAuxOutputState() const;
    juce::String buildLoopbackStatusText() const;
    void refreshAuxOutputPresentation (int index);
    juce::String buildAuxOutputStatusText (int index, const AuxOutputDeviceDiagnostics&) const;
    void refreshOutputSelectors();
    void rebuildAuxOutputSelectors();
    bool isDeviceEditingBlocked() const noexcept;

    AppStateStore& appStateStore;
    AudioEngine& audioEngine;
    measurement_ui::MeasurementMicrophoneSelector measurementMic;
    juce::Component inputSettingsCard;
    juce::Label inputSettingsTitle;
    std::unique_ptr<PhysicalInputChannelsComponent> physicalInputChannels;
    juce::Label inputSourceLabel;
    juce::ComboBox inputSourceCombo;
    juce::Label loopbackDeviceLabel;
    std::unique_ptr<juce::FileChooser> playerChooser;
    juce::ComboBox loopbackDeviceCombo;
    juce::TextButton refreshLoopbackDevicesButton { juce::String::fromUTF8("새로 고침") };
    juce::TextEditor loopbackStatusLabel;
    juce::Label commonSampleRateLabel;
    juce::ComboBox commonSampleRateCombo;
    juce::Label commonBufferSizeLabel;
    juce::ComboBox commonBufferSizeCombo;
    juce::Label commonOutputTimingStatusLabel;
    juce::TextButton reconnectDevicesButton { juce::String::fromUTF8("장치 다시 연결") };
    juce::TextButton resetAudioDevicesButton { juce::String::fromUTF8("오디오 설정 초기화...") };
    juce::Label audioResetStatusLabel;
    std::function<juce::String()> audioDeviceResetHandler;
    juce::Component::SafePointer<ui::StudioModal> audioResetConfirmation;
    bool audioResetConfirmationPending = false;
    juce::Label deviceRecoveryStatusLabel;
    juce::TextButton addOutputDeviceButton { "+" };
    std::unique_ptr<OutputDeviceSelectorComponent> audioSelector;
    std::vector<std::unique_ptr<OutputDeviceSelectorComponent>> auxOutputSelectors;
    std::vector<std::unique_ptr<juce::Label>> auxOutputStatusLabels;
    OptionsTerminalComponent terminalPanel;
    std::vector<LoopbackCaptureDevice> loopbackDevices;
    int listedInputMode = -1;
    juce::String listedInputDeviceId;
    std::vector<double> commonSampleRates;
    std::vector<int> commonBufferSizes;
    juce::Rectangle<int> rightSettingsCard;
    juce::Rectangle<int> addOutputCard;
    juce::Rectangle<int> outputSettingsCard;
    bool refreshingCommonOutputTimingControls = false;
    LayoutMode layoutMode = LayoutMode::options;
    std::function<void()> preferredHeightChangedCallback;
    bool measurementCaptureActive = false;
    bool presentationReady = false, presentationPending = true;
    bool auxLayoutPending = true;
    double displayedTimingRate = -1.0;
    int displayedPhysicalInputCount = -1;
    VisibilityWatcher visibilityWatcher { *this };
};
}
