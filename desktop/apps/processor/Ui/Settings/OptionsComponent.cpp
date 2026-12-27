#include "OptionsComponent.h"
#include "Ui/Routing/PlaybackOutputControls.h"
#include "PreferencesLayout.h"
#include "UiTheme.h"

namespace xtc
{
namespace
{
constexpr int pageMargin = 4;
constexpr int maximumFormWidth = 1280;
}

OptionsComponent::OptionsComponent (AppStateStore& stateStore, AudioEngine& engine,
                                    std::shared_ptr<measurements::RoomCorrectionWorkspace> workspace,
                                    head_tracking::HeadTrackingService& headTrackingService)
    : audioDevicePanel (stateStore, engine),
      headTrackingPreferences (stateStore, headTrackingService),
      microphoneCalibrationPreferences (stateStore, std::move (workspace))
{
    addAndMakeVisible(darkTheme);addAndMakeVisible(lightTheme);
    darkTheme.onClick=[this]{if(onTheme)onTheme(true);};
    lightTheme.onClick=[this]{if(onTheme)onTheme(false);};
    setDark(false);
    addAndMakeVisible (audioDevicePanel);
    addAndMakeVisible (bootModePanel);
    addAndMakeVisible (headTrackingPreferences);
    addAndMakeVisible (microphoneCalibrationPreferences);
    const auto refreshContentSize = [this]
    {
        if (preferredContentSizeChangedCallback)
            preferredContentSizeChangedCallback();
        resized();
    };
    addAndMakeVisible(advanced);advanced.setComponentID("studio.devices.expert");
    addChildComponent(ioDetails);
    ioDetails.setClickingTogglesState(true);
    ioDetails.onClick=refreshContentSize;
    audioDevicePanel.studioCompact=true;
    advanced.onClick=[this,refreshContentSize]{
        audioDevicePanel.studioCompact=!advanced.getToggleState();
        ioDetails.setToggleState(false,juce::dontSendNotification);
        refreshContentSize();audioDevicePanel.resized();
    };
    audioDevicePanel.setPreferredHeightChangedCallback (refreshContentSize);
    headTrackingPreferences.setPreferredHeightChangedCallback (refreshContentSize);
}

OptionsComponent::~OptionsComponent() { cancelPendingUpdate(); }
void OptionsComponent::attachPlaybackOutputs(PlaybackOutputController& controller)
{
    playbackOutputPreferences=std::make_unique<PlaybackOutputPreferences>(controller);
    addChildComponent(*playbackOutputPreferences);
    playbackOutputPreferences->onSelectionContextChanged=[this]{if(isShowing())triggerAsyncUpdate();};
    refreshPlaybackOutputVisibility();
}
bool OptionsComponent::showsHeadphoneConnections() const
{return playbackOutputPreferences&&playbackOutputPreferences->isHeadphoneSelected()&&!ui::usesCanonicalNavigation(*this);}
int OptionsComponent::getPreferredContentHeight (int width) const
{
    const auto contentWidth = juce::jlimit (1, maximumFormWidth, width - pageMargin * 2);
    const auto cardWidth = preferences_layout::calculateOptionsColumns (
                               { 0, 0, contentWidth, 1 })
                               .output.getWidth();
    const auto leftHeight=headTrackingPreferences.getPreferredHeight(cardWidth)+16+microphoneCalibrationPreferences.getPreferredHeight(cardWidth);
    const auto lowerHeight=preferences_layout::usesSideBySideColumns(contentWidth)?juce::jmax(leftHeight,(BootModePanel::preferredHeight(cardWidth)+92)):leftHeight+16+(BootModePanel::preferredHeight(cardWidth)+92);
    if(advanced.getToggleState()&&!ioDetails.getToggleState())return pageMargin*2+60+lowerHeight;
    return pageMargin * 2 + (showsHeadphoneConnections()?PlaybackOutputPreferences::preferredHeight(contentWidth)+16:0)
        + audioDevicePanel.getPreferredHeight(contentWidth) + 142;
}

void OptionsComponent::setPreferredContentSizeChangedCallback (
    std::function<void()> callback)
{
    preferredContentSizeChangedCallback = std::move (callback);
}

void OptionsComponent::paint (juce::Graphics& g)
{
    g.fillAll (ui::bodyColour());
    if(!deviceSummary.isEmpty())
    {
        studio::card(g,deviceSummary);
        auto rows=deviceSummary.reduced(18,10);
        for(bool input:{false,true})
        {
            auto row=rows.removeFromTop(28);
            studio::text(g,studio::tr(input?"입력":"출력"),row.removeFromLeft(60),15,true);
            studio::text(g,input?audioDevicePanel.inputSummary():audioDevicePanel.outputSummary(),row,15.5f);
        }
    }
    if(!displayCard.isEmpty())studio::card(g,displayCard,studio::tr("화면 표시"));
}

void OptionsComponent::resized()
{
    auto area = getLocalBounds().reduced (pageMargin);
    area.setWidth (juce::jmin (maximumFormWidth, area.getWidth()));
    const bool open=advanced.getToggleState();
    const bool calibration=open&&!ioDetails.getToggleState();
    ioDetails.setVisible(open);
    audioDevicePanel.setVisible(!calibration);
    darkTheme.setVisible(!calibration);lightTheme.setVisible(!calibration);
    bootModePanel.setVisible(calibration);headTrackingPreferences.setVisible(calibration);
    microphoneCalibrationPreferences.setVisible(calibration);
    if(open)
    {
        auto header=area.removeFromTop(44);
        ioDetails.setButtonText(studio::tr(calibration?"음향 장치 · 입출력 상세 설정":"마이크 보정 · 트래킹 · 가상 리시버"));
        ioDetails.setBounds(header.removeFromRight(std::min(330,header.getWidth()/2)));
        advanced.setBounds(header.withTrimmedRight(16));
        area.removeFromTop(16);
    }
    deviceSummary={};
    if(calibration)
    {
        displayCard={};
        if(playbackOutputPreferences)playbackOutputPreferences->setVisible(false);
        const auto columns=preferences_layout::calculateOptionsColumns(area);
        auto left=columns.output;
        microphoneCalibrationPreferences.setBounds(left.removeFromTop(microphoneCalibrationPreferences.getPreferredHeight(left.getWidth())));
        left.removeFromTop(16);
        headTrackingPreferences.setBounds(left.removeFromTop(headTrackingPreferences.getPreferredHeight(left.getWidth())));
        auto right=preferences_layout::usesSideBySideColumns(area.getWidth())?columns.source:left.withTrimmedTop(16);
        deviceSummary=right.removeFromTop(76);
        right.removeFromTop(16);
        bootModePanel.setBounds(right.removeFromTop(BootModePanel::preferredHeight(right.getWidth())));
        return;
    }
    const auto audioHeight = audioDevicePanel.getPreferredHeight (area.getWidth());
    audioDevicePanel.setBounds (area.removeFromTop (audioHeight));
    area.removeFromTop (16);
    if(playbackOutputPreferences)
    {
        playbackOutputPreferences->setVisible(showsHeadphoneConnections());
        if(showsHeadphoneConnections())
        {playbackOutputPreferences->setBounds(area.removeFromTop(PlaybackOutputPreferences::preferredHeight(area.getWidth())));area.removeFromTop(16);}
        else playbackOutputPreferences->setBounds({});
    }
    displayCard=area.removeFromTop(66);
    auto row=displayCard.reduced(18,14);
    lightTheme.setBounds(row.removeFromRight(94));row.removeFromRight(4);darkTheme.setBounds(row.removeFromRight(94));
    area.removeFromTop(16);
    if(!open)advanced.setBounds(area.removeFromTop(44));
}

void OptionsComponent::activatePage()
{
    refreshPlaybackOutputVisibility();
    if(showsHeadphoneConnections())playbackOutputPreferences->activatePage();
    headTrackingPreferences.activatePage();
}
void OptionsComponent::refreshPlaybackOutputVisibility()
{
    if(!playbackOutputPreferences)return;
    const bool visible=showsHeadphoneConnections()&&(!advanced.getToggleState()||ioDetails.getToggleState());
    if(playbackOutputPreferences->isVisible()==visible)return;
    playbackOutputPreferences->setVisible(visible);
    if(preferredContentSizeChangedCallback)preferredContentSizeChangedCallback();
    resized();
}
void OptionsComponent::handleAsyncUpdate()
{if(isShowing())refreshPlaybackOutputVisibility();}

namespace
{
void revealPreferenceControl (juce::Component& control)
{
    // Coordinate conversion follows the actual retained owner, including an
    // external workbench viewport. Presentation only: no selection is changed.
    for (auto* parent = control.getParentComponent(); parent != nullptr; parent = parent->getParentComponent())
        if (auto* viewport = dynamic_cast<juce::Viewport*> (parent))
            if (auto* viewed = viewport->getViewedComponent())
            {
                const auto bounds = viewed->getLocalArea (&control, control.getLocalBounds());
                viewport->setViewPosition (viewport->getViewPositionX(), juce::jmax (0, bounds.getY() - 16));
            }
    control.grabKeyboardFocus();
}
}

void OptionsComponent::showTrackerPreferences()
{
    advanced.setToggleState(true,juce::sendNotificationSync);
    ioDetails.setToggleState(false,juce::sendNotificationSync);
    headTrackingPreferences.activatePage();
    revealPreferenceControl(headTrackingPreferences);
}
void OptionsComponent::focusInputSettings()
{
    if(advanced.getToggleState())ioDetails.setToggleState(true,juce::sendNotificationSync);
    if (auto* control = audioDevicePanel.findChildWithID ("preferences-input-source"))
        revealPreferenceControl (*control);
}

bool OptionsComponent::focusHeadphoneConnections()
{
    if(!showsHeadphoneConnections())return false;
    if(advanced.getToggleState())ioDetails.setToggleState(true,juce::sendNotificationSync);
    refreshPlaybackOutputVisibility();
    if(auto* control=playbackOutputPreferences->findChildWithID("preferences.headphoneLeft"))
    {revealPreferenceControl(*control);return true;}
    return false;
}

void OptionsComponent::setTerminalCommandHandler (std::function<juce::String (const juce::String&)> handler)
{
    audioDevicePanel.setTerminalCommandHandler (std::move (handler));
}

void OptionsComponent::setAudioDeviceResetHandler (std::function<juce::String()> handler)
{
    audioDevicePanel.setAudioDeviceResetHandler (std::move (handler));
}
} // namespace xtc
