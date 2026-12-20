#pragma once

#include "JuceIncludes.h"
#include "Ui/Xtc/RuntimePeakMeterComponent.h"
#include "Ui/Spatial/ListeningControls.h"
#include "Ui/Spatial/PlaybackPresentation.h"
#include "Ui/Spatial/PlaybackReadiness.h"

namespace xtc
{
class RoutingComponent;
class PlaybackOutputController;
class PlaybackOutputControls;

class PlaybackStatusComponent final : public juce::Component
{
public:
    explicit PlaybackStatusComponent (AudioEngine&);
    std::function<PlaybackPresentation()> read;
    std::function<PlaybackRecoveryAction(PlaybackRecoveryAction)> readOutputRecovery;
    std::function<PlaybackMeasurementOwner()> readMeasurementOwner;
    std::function<void(PlaybackRecoveryAction)> onRecovery;
    std::function<void()> onPreferredHeightChanged;
    void refresh();
    void paint (juce::Graphics&) override;
    void resized() override;
    int getPreferredHeight(int width) const noexcept { return (width < 850 ? 136 : 116) + (detailsExpanded ? 176 : 0); }
    static constexpr int preferredHeight = 136;
private:
    AudioEngine& engine;
    PlaybackCallbackProgress callbackProgress;
    juce::Label heading, mode, path, readiness;
    juce::TextEditor details;
    juce::TextButton recovery, detailsToggle;
    bool detailsExpanded = false;
    PlaybackRecoveryAction recoveryAction=PlaybackRecoveryAction::none;
};

// Navigation into the existing editors; no duplicate DSP state lives here.
class PlaybackSettingsComponent final : public juce::Component
{
public:
    explicit PlaybackSettingsComponent (RoutingComponent&);
    void refreshFromState();
    void paint (juce::Graphics&) override;
    void resized() override;
    static constexpr int preferredHeight = 348+ListeningControls::height;
    int getPreferredHeight() const noexcept;
    ~PlaybackSettingsComponent() override;
    void attachOutputs(PlaybackOutputController&);
    void detachOutputs();
    void showOutputReview();
    void setCanonicalNavigation(bool value);
    std::function<void()> onPreferredHeightChanged;
    ListeningControls listening;
private:
    RoutingComponent& owner;
    juce::Label title, description, trLabel, note;
    std::array<juce::TextButton, 6> buttons;
    std::array<juce::Label, 3> shortcutGroups;
    juce::ComboBox trOutput;
    juce::TextButton trEdit { juce::String::fromUTF8("TR 설정") };
    juce::TextButton trFeeds { juce::String::fromUTF8("입력 비율") };
    juce::Slider trGain {juce::Slider::LinearHorizontal,juce::Slider::TextBoxRight};
    juce::Label trGainLabel;
    std::vector<int> trOutputs;
    std::unique_ptr<PlaybackOutputControls> outputs;
    bool canonicalNavigation=false;
};

class InputSourceVolumeComponent final : public juce::Component
{
public:
    explicit InputSourceVolumeComponent (RoutingComponent&);
    void setInputPeakText (const juce::String& text) { inputPeak.setText (text, juce::dontSendNotification); }
    void refreshFromState();
    void paint (juce::Graphics&) override;
    void resized() override;
    static constexpr int preferredHeight = 488;
    int getPreferredHeight(int) const noexcept { return detailsExpanded ? preferredHeight : 112; }
    void setCompact(bool compact) { compactMode=compact; resized(); }
    void setCanonicalNavigation(bool value){canonicalNavigation=value;toneButton.setVisible(!value);resized();}
    std::function<void()> onPreferredHeightChanged;
private:
    void updatePeakAdvice(RuntimePeakSnapshot,std::uint32_t);
    RoutingComponent& owner;
    juce::Label title, description, inputPeak, outputHeading, advice, adviceNote;
    juce::Label stagesHeading;
    std::array<juce::Label,10> stagePeaks;
    juce::Slider volume { juce::Slider::LinearHorizontal, juce::Slider::TextBoxRight };
    RuntimePeakMeterComponent outputMeter;
    juce::TextButton applyAdvice { juce::String::fromUTF8("권장값 적용") };
    juce::TextButton detailsButton { juce::String::fromUTF8("레벨 상세...") };
    juce::TextButton toneButton { juce::String::fromUTF8("음원 EQ: 꺼짐...") };
    bool compactMode=true,detailsExpanded=false,canonicalNavigation=false;
    std::uint32_t adviceResetMs=0;
    double adviceInputDb=0,suggestedDb=0;
    InputToneConfig adviceTone;
    bool measuring=false;
};

class RoutingPresetCardComponent final : public juce::Component
{
public:
    explicit RoutingPresetCardComponent (RoutingComponent& ownerToUse);

    void refreshFromState();
    void refreshValidationLog (const juce::String& text, bool hasWarnings);
    juce::String getSelectedPresetName() const;
    void setSelectedPresetName (const juce::String&);
    int getPreferredHeight (int width) const;

    void resized() override;

private:
    RoutingComponent& owner;
    juce::ComboBox presetBox;
    juce::TextButton newPresetButton { juce::String::fromUTF8("새로 만들기") };
    juce::TextButton savePresetButton { juce::String::fromUTF8("저장") };
    juce::TextButton renamePresetButton { juce::String::fromUTF8("이름 변경") };
    juce::TextButton deletePresetButton { juce::String::fromUTF8("삭제") };
    juce::TextEditor validationConsole;
};

} // namespace xtc
