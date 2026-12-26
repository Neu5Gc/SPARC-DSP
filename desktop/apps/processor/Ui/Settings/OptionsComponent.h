#pragma once

#include "JuceIncludes.h"
#include "AudioDevicePanelComponent.h"
#include "BootModePanel.h"
#include "HeadTrackingPreferencesComponent.h"
#include "MicrophoneCalibrationPreferencesComponent.h"
#include "Measurements/RoomCorrectionWorkspace.h"

namespace xtc
{
class PlaybackOutputController;class PlaybackOutputPreferences;
class OptionsComponent : public juce::Component, private juce::AsyncUpdater
{
public:
    std::function<void(bool)> onTheme;
    void setDark(bool dark)
    {
        darkTheme.setToggleState(dark,juce::dontSendNotification);
        lightTheme.setToggleState(!dark,juce::dontSendNotification);
    }
    void setMeasurementLink(std::function<void()> action){audioDevicePanel.measurementLink.onClick=std::move(action);}
    OptionsComponent (AppStateStore&, AudioEngine&,
                      std::shared_ptr<measurements::RoomCorrectionWorkspace>,
                      head_tracking::HeadTrackingService&);
    ~OptionsComponent() override;
    // Canonical shell assigns headphones in PlaybackContext; legacy keeps this owner.
    void attachPlaybackOutputs(PlaybackOutputController&);

    int getPreferredContentHeight (int width) const;
    void setPreferredContentSizeChangedCallback (std::function<void()> callback);
    void paint (juce::Graphics&) override;
    void resized() override;
    void activatePage();
    void focusInputSettings();
    bool focusHeadphoneConnections();
    void setTerminalCommandHandler (std::function<juce::String (const juce::String&)> handler);
    void setAudioDeviceResetHandler (std::function<juce::String()> handler);

private:
    void handleAsyncUpdate() override;
    void refreshPlaybackOutputVisibility();
    bool showsHeadphoneConnections() const;
    AudioDevicePanelComponent audioDevicePanel;
    studio::Button darkTheme{"다크"},lightTheme{"라이트"};
    juce::Rectangle<int> displayCard;
    studio::Fold advanced{"고급 장치 설정"};
    BootModePanel bootModePanel;
    HeadTrackingPreferencesComponent headTrackingPreferences;
    MicrophoneCalibrationPreferencesComponent microphoneCalibrationPreferences;
    std::function<void()> preferredContentSizeChangedCallback;
    std::unique_ptr<PlaybackOutputPreferences> playbackOutputPreferences;
};
} // namespace xtc
