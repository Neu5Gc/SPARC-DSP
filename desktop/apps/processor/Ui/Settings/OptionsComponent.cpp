#include "OptionsComponent.h"
#include "Ui/Routing/PlaybackOutputControls.h"
#include "PreferencesLayout.h"
#include "UiTheme.h"

namespace xtc
{
namespace
{
constexpr int pageMargin = 24;
constexpr int maximumFormWidth = 1280;
const auto bodyColour = ui::bodyColour();

// Version and updates everywhere; the start mode panel is about Windows only.
int systemPanelsHeight (int width)
{
   #if JUCE_WINDOWS
    return ReleasePanel::height + 16 + BootModePanel::preferredHeight (width);
   #else
    juce::ignoreUnused (width);
    return ReleasePanel::height;
   #endif
}
}

OptionsComponent::OptionsComponent (AppStateStore& stateStore, AudioEngine& engine,
                                    std::shared_ptr<measurements::RoomCorrectionWorkspace> workspace,
                                    head_tracking::HeadTrackingService& headTrackingService)
    : audioDevicePanel (stateStore, engine),
      headTrackingPreferences (stateStore, headTrackingService),
      microphoneCalibrationPreferences (stateStore, std::move (workspace))
{
    addAndMakeVisible (audioDevicePanel);
    addAndMakeVisible (releasePanel);
#if JUCE_WINDOWS
    addAndMakeVisible (bootModePanel);
#endif
    addAndMakeVisible (headTrackingPreferences);
    addAndMakeVisible (microphoneCalibrationPreferences);
    const auto refreshContentSize = [this]
    {
        if (preferredContentSizeChangedCallback)
            preferredContentSizeChangedCallback();
        resized();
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
    // Beside the other cards these panels use the narrower right column.
    const auto systemHeight = systemPanelsHeight (contentWidth >= 1100
        ? preferences_layout::calculateOptionsColumns ({ 0, 0, contentWidth, 1 }).source.getWidth() : cardWidth);
    const auto lowerHeight = contentWidth >= 1100 ? juce::jmax (leftHeight, systemHeight) : leftHeight + 16 + systemHeight;
    return pageMargin * 2 + (showsHeadphoneConnections()?PlaybackOutputPreferences::preferredHeight(contentWidth)+16:0)
        + audioDevicePanel.getPreferredHeight(contentWidth) + 16 + lowerHeight;
}

void OptionsComponent::setPreferredContentSizeChangedCallback (
    std::function<void()> callback)
{
    preferredContentSizeChangedCallback = std::move (callback);
}

void OptionsComponent::paint (juce::Graphics& g)
{
    g.fillAll (bodyColour);
}

void OptionsComponent::resized()
{
    auto area = getLocalBounds().reduced (pageMargin);
    area.setWidth (juce::jmin (maximumFormWidth, area.getWidth()));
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
    auto leftColumn = preferences_layout::calculateOptionsColumns (area).output;
    headTrackingPreferences.setBounds (
        leftColumn.removeFromTop (
            headTrackingPreferences.getPreferredHeight (leftColumn.getWidth())));
    leftColumn.removeFromTop (16);
    microphoneCalibrationPreferences.setBounds (
        leftColumn.removeFromTop (
            microphoneCalibrationPreferences.getPreferredHeight (leftColumn.getWidth())));
    if (area.getWidth() < 1100) leftColumn.removeFromTop (16);
    auto systemColumn = area.getWidth() >= 1100 ? preferences_layout::calculateOptionsColumns (area).source : leftColumn;
    releasePanel.setBounds (systemColumn.removeFromTop (ReleasePanel::height));
#if JUCE_WINDOWS
    systemColumn.removeFromTop (16);
    bootModePanel.setBounds (systemColumn.removeFromTop (BootModePanel::preferredHeight (systemColumn.getWidth())));
#else
    bootModePanel.setVisible (false);
    bootModePanel.setBounds ({});
#endif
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
    const bool visible=showsHeadphoneConnections();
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

void OptionsComponent::focusInputSettings()
{
    if (auto* control = audioDevicePanel.findChildWithID ("preferences-input-source"))
        revealPreferenceControl (*control);
}

bool OptionsComponent::focusHeadphoneConnections()
{
    if(!showsHeadphoneConnections())return false;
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
