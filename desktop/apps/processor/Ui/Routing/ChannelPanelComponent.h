#pragma once

#include "JuceIncludes.h"

#include "Routing/RoutingModel.h"
#include <functional>

namespace xtc
{
class RoutingComponent;

class ChannelPanelComponent final : public juce::Component
{
public:
    ChannelPanelComponent (RoutingComponent& ownerToUse, int channelIndexToUse);

    void refreshFromState();
    void refreshProcessingStatus();
    void setSelectionHighlighted (bool);
    bool isSelectionHighlighted() const noexcept { return selectionHighlighted; }
    std::function<void(int)> onChannelSelected;
    void mouseUp (const juce::MouseEvent&) override;
    int getPreferredHeight() const;

    void paint (juce::Graphics&) override;
    void resized() override;

private:
    RoutingComponent& owner;
    static constexpr auto layer = ChannelLayer::hardwareOutput;
    int channelIndex = 0;
    juce::Colour linkBackground;
    bool hostOutline = false;
    bool selectionHighlighted = false;

    juce::TextButton linkButton;
    juce::TextButton peqButton;
    juce::Slider gainSlider;
    juce::Slider delaySlider;
    juce::Label gainLabel;
    juce::Label delayLabel;
    juce::Label convolutionStatusLabel;
    juce::TextButton loadConvolutionButton;
    juce::TextButton clearConvolutionButton;
    juce::Label outputTargetLabel;
    juce::Label outputPositionLabel;
    juce::Label outputProcessingLabel;
};
} // namespace xtc
