#include "ChannelPanelComponent.h"
#include "PlaybackOutputController.h"

#include "RoutingComponent.h"
#include "Routing/LinkGroupOperations.h"
#include "UiTheme.h"

#include <cmath>

namespace xtc
{
namespace
{
constexpr int outputPanelHeight = 302;

const auto panelBaseColour = juce::Colour (0xffd9d9d9);
const auto accentColour = ui::accentColour();
const auto textColour = ui::textColour();
const auto controlBackgroundColour = ui::controlBackgroundColour();

const std::array<juce::Colour, 6> linkPalette {
    juce::Colour (0xffe69f00),
    juce::Colour (0xff56b4e9),
    juce::Colour (0xff009e73),
    juce::Colour (0xfff0e442),
    juce::Colour (0xff0072b2),
    juce::Colour (0xffd55e00)
};

juce::Colour colourForGroup (int colourId)
{
    if (colourId < 0)
        return panelBaseColour;

    return panelBaseColour.interpolatedWith (linkPalette[(size_t) (colourId % (int) linkPalette.size())], 0.20f);
}
}

ChannelPanelComponent::ChannelPanelComponent (RoutingComponent& ownerToUse, int channelIndexToUse)
    : owner (ownerToUse),
      channelIndex (channelIndexToUse),
      linkBackground (panelBaseColour)
{
    addAndMakeVisible (linkButton);
    addAndMakeVisible (peqButton);
    addAndMakeVisible (gainSlider);
    addAndMakeVisible (delaySlider);

    if (layer == ChannelLayer::hardwareOutput)
        addAndMakeVisible (convolutionStatusLabel);
    else
        addAndMakeVisible (convolutionStatusLabel);
    convolutionStatusLabel.setComponentID ("channelFirStatus");
    if (layer == ChannelLayer::hardwareOutput)
    {
        addAndMakeVisible (loadConvolutionButton);
        addAndMakeVisible (clearConvolutionButton);
    }
    else
    {
        addAndMakeVisible (loadConvolutionButton);
        addAndMakeVisible (clearConvolutionButton);
    }

    loadConvolutionButton.setButtonText (juce::String::fromUTF8("불러오기"));
    clearConvolutionButton.setButtonText (juce::String::fromUTF8("지우기"));
    ui::styleSecondaryButton (loadConvolutionButton);
    ui::styleDangerButton (clearConvolutionButton);
    convolutionStatusLabel.setColour (juce::Label::textColourId, textColour.withAlpha (0.82f));
    convolutionStatusLabel.setColour (juce::Label::backgroundColourId, controlBackgroundColour);
    convolutionStatusLabel.setJustificationType (juce::Justification::centredLeft);
    convolutionStatusLabel.setMinimumHorizontalScale (0.8f);
    convolutionStatusLabel.setBorderSize ({ 2, 8, 2, 8 });
    convolutionStatusLabel.setFont (juce::FontOptions (16.0f));

    if (layer == ChannelLayer::hardwareOutput)
    {
        // Physical FIR ownership remains on this strip after removing the
        // general output-routing matrix. Custom cell FIRs are separate.
        addAndMakeVisible (outputProcessingLabel);
        outputProcessingLabel.setComponentID ("outputProcessingStatus." + juce::String (channelIndex));
        outputProcessingLabel.setFont (juce::FontOptions (13.0f));
        outputProcessingLabel.setJustificationType (juce::Justification::centred);
        outputProcessingLabel.setBorderSize ({});
        outputProcessingLabel.setColour (juce::Label::textColourId, accentColour);
        addAndMakeVisible(outputTargetLabel);
        outputTargetLabel.setComponentID("outputTargetLabel");
        outputTargetLabel.setFont(juce::FontOptions(18.0f,juce::Font::bold));
        outputTargetLabel.setColour(juce::Label::textColourId,textColour);
        outputTargetLabel.setBorderSize({});outputTargetLabel.setInterceptsMouseClicks(false,false);
        addAndMakeVisible (outputPositionLabel);
        outputPositionLabel.setComponentID ("outputPositionRoleLabel");
        outputPositionLabel.setColour (juce::Label::textColourId, textColour.withAlpha (0.82f));
        outputPositionLabel.setColour (juce::Label::backgroundColourId, controlBackgroundColour);
        outputPositionLabel.setJustificationType (juce::Justification::centred);
        outputPositionLabel.setFont (juce::FontOptions (13.0f));
        outputPositionLabel.setInterceptsMouseClicks (false, false);
    }

    gainSlider.setSliderStyle (juce::Slider::LinearVertical);
    gainSlider.setTextBoxStyle (juce::Slider::TextBoxBelow, false, 40, 18);
    gainSlider.setRange (-24.0, 24.0, 0.1);
    gainSlider.setTextValueSuffix (" dB");
    gainSlider.setColour (juce::Slider::thumbColourId, juce::Colour (0xffc26d32));
    gainSlider.setColour (juce::Slider::trackColourId, accentColour);
    ui::styleSliderTextBox (gainSlider);

    delaySlider.setSliderStyle (juce::Slider::LinearVertical);
    delaySlider.setTextBoxStyle (juce::Slider::TextBoxBelow, false, 40, 18);
    delaySlider.setRange (0.0, 999.0, 0.1);
    delaySlider.setTextValueSuffix (" ms");
    delaySlider.setColour (juce::Slider::thumbColourId, juce::Colour (0xffc26d32));
    delaySlider.setColour (juce::Slider::trackColourId, accentColour);
    ui::styleSliderTextBox (delaySlider);

    if (layer == ChannelLayer::hardwareOutput)
    {
        // Keep units in headers so full editable values fit in narrow strips.
        gainSlider.setTextValueSuffix ({});
        delaySlider.setTextValueSuffix ({});
        gainSlider.setName (juce::String::fromUTF8("출력 게인 (dB)"));
        delaySlider.setName (juce::String::fromUTF8("출력 지연 (ms)"));
        gainSlider.setTooltip (juce::String::fromUTF8("상대적인 채널 보정 밸런스입니다. 공통 재생 레벨은 자동으로 맞춰집니다. 입력 여유는 재생 화면의 입력 음량으로 조절하세요."));
        delaySlider.setTooltip (juce::String::fromUTF8("출력 지연 (밀리초)"));
        gainLabel.setText (juce::String::fromUTF8("밸런스 dB"), juce::dontSendNotification);
        delayLabel.setText (juce::String::fromUTF8("지연 ms"), juce::dontSendNotification);
        for (auto* label : { &gainLabel, &delayLabel })
        {
            addAndMakeVisible (*label);
            label->setFont (juce::FontOptions (14.0f));
            label->setJustificationType (juce::Justification::centred);
            label->setBorderSize ({});
            label->setColour (juce::Label::textColourId, textColour);
        }
    }

    linkButton.onClick = [this] { owner.handleLinkButtonPressed (layer, channelIndex, linkButton); };
    peqButton.setButtonText ("EQ");
    peqButton.setTooltip (layer == ChannelLayer::inputSource
        ? juce::String::fromUTF8("음악 신호를 변경합니다. 실내 보정 설계와 검증에서는 제외됩니다.")
        : juce::String::fromUTF8("이 장치 출력을 보정합니다. 실내 보정 설계와 검증에 포함됩니다."));
    peqButton.onClick = [this] { owner.openPeqEditor (layer, channelIndex); };
    ui::styleSecondaryButton (linkButton);
    ui::styleSecondaryButton (peqButton);

    gainSlider.onValueChange = [this] { owner.editOutputLive (channelIndex, false, gainSlider.getValue()); };
    delaySlider.onValueChange = [this] { owner.editOutputLive (channelIndex, true, delaySlider.getValue()); };

    loadConvolutionButton.onClick = [this]
    {
        owner.chooseConvolutionFile (layer, channelIndex);
    };
    clearConvolutionButton.onClick = [this]
    {
        owner.clearHardwareOutputConvolution (channelIndex);
        refreshFromState();
    };

    ui::applyThemeRecursively (*this);
    refreshFromState();
}

void ChannelPanelComponent::refreshProcessingStatus()
{
    if (layer != ChannelLayer::hardwareOutput) return;
    convolutionStatusLabel.setText (owner.buildConvolutionStatusText (layer, channelIndex), juce::dontSendNotification);
    convolutionStatusLabel.setTooltip (owner.buildConvolutionStatusTooltip (layer, channelIndex));
    if(owner.isHardwareOutputMatrixOwned(channelIndex))
    {
        convolutionStatusLabel.setText(juce::String::fromUTF8("개별 FIR 보관"),juce::dontSendNotification);
        convolutionStatusLabel.setTooltip(juce::String::fromUTF8("개별 FIR 설정은 보관됩니다. 물리 출력 MIMO가 이 출력을 소유하면 개별 FIR를 사용하지 않습니다. 현재 설치 상태는 위의 처리 상태와 재생 상태에서 확인하세요."));
    }
    const auto status = owner.getHardwareOutputProcessingStatus (channelIndex);
    outputProcessingLabel.setText (status.text, juce::dontSendNotification);
    outputProcessingLabel.setTooltip (status.tooltip);
}

void ChannelPanelComponent::refreshFromState()
{
    const auto state = owner.editedRoutingState();
    if (! juce::isPositiveAndBelow (channelIndex, (int) state.outputChannels.size()))
        return;
    const auto& config = state.outputChannels[(size_t) channelIndex].dsp;
    // The EQ editor and imported corrections reach lower than the usual strip range.
    const auto lowest = config.gainDb < -24.0 ? std::floor (config.gainDb) : -24.0;
    if (! gainSlider.isMouseButtonDown() && ! juce::approximatelyEqual (gainSlider.getMinimum(), lowest))
        gainSlider.setRange (lowest, 24.0, 0.1);
    gainSlider.setValue (config.gainDb, juce::dontSendNotification);
    delaySlider.setValue (config.delayMs, juce::dontSendNotification);

    const auto convolutionStatus = owner.buildConvolutionStatusText (layer, channelIndex);
    convolutionStatusLabel.setText (convolutionStatus, juce::dontSendNotification);
    convolutionStatusLabel.setTooltip (owner.buildConvolutionStatusTooltip (layer, channelIndex));

    const auto* convolutionConfig = &state.outputChannels[(size_t) channelIndex].convolution;
    clearConvolutionButton.setEnabled (convolutionConfig->mode == InputConvolutionMode::customFile
                                       || convolutionConfig->mode == InputConvolutionMode::matrixFile);
    loadConvolutionButton.setTooltip (layer == ChannelLayer::inputSource
                                          ? juce::String::fromUTF8("이 입력 채널에 모노 1x1 또는 스테레오 1x2 FIR를 불러옵니다.")
                                          : juce::String::fromUTF8("이 채널에 모노 1x1 FIR를 불러옵니다."));

    if (layer == ChannelLayer::hardwareOutput)
    {
        const auto identity=owner.getHardwareOutputIdentity(channelIndex);
        outputTargetLabel.setText(identity.target,juce::dontSendNotification);
        outputTargetLabel.setTooltip(identity.target+juce::String::fromUTF8 (" · ")+identity.hardware+juce::String::fromUTF8 (" · ")+identity.role);
        outputPositionLabel.setText(identity.hardware+juce::String::fromUTF8 (" · ")+identity.role,juce::dontSendNotification);
        outputPositionLabel.setTooltip(identity.target+" | "+identity.hardware+" | "+identity.role+juce::String::fromUTF8(". 배정은 재생 구성에서 변경합니다. 개별 필터는 이 장치 채널에 보관됩니다."));
        setName(identity.target+juce::String::fromUTF8 (" · ")+identity.hardware+juce::String::fromUTF8(" 개별 필터"));
        refreshProcessingStatus();
    }
    const auto groupIndex = xtc::findLinkGroupIndex (state.linkGroups, layer, channelIndex);
    const auto isHost = xtc::isLinkGroupHost (state.linkGroups, groupIndex, channelIndex);
    const auto isSlave = xtc::isLinkGroupSlave (state.linkGroups, groupIndex, channelIndex);
    linkButton.setButtonText (isHost ? juce::String::fromUTF8("연결 해제") : juce::String::fromUTF8("연결"));
    linkBackground = groupIndex >= 0 ? colourForGroup (state.linkGroups[(size_t) groupIndex].colourId) : panelBaseColour;
    hostOutline = isHost;

    const bool matrixOwned=owner.isHardwareOutputMatrixOwned(channelIndex);
    const auto editable = ! isSlave&&!matrixOwned;
    linkButton.setEnabled(!matrixOwned);
    if(matrixOwned)outputPositionLabel.setTooltip(juce::String::fromUTF8("행렬 보정이 이 출력을 제어합니다. 저장된 모노 EQ·지연·FIR를 편집하려면 재생 화면에서 행렬 보정을 끄세요."));
    gainSlider.setEnabled (editable);
    delaySlider.setEnabled (editable);
    peqButton.setEnabled (editable);

    convolutionStatusLabel.setEnabled (editable);
    loadConvolutionButton.setEnabled (editable);
    clearConvolutionButton.setEnabled (editable && clearConvolutionButton.isEnabled());



    repaint();
}

int ChannelPanelComponent::getPreferredHeight() const
{
    switch (layer)
    {
        case ChannelLayer::hardwareOutput: return outputPanelHeight;
    }

    return outputPanelHeight;
}

void ChannelPanelComponent::setSelectionHighlighted (bool selected)
{
    if (selectionHighlighted == selected) return;
    selectionHighlighted = selected;
    repaint();
}

void ChannelPanelComponent::mouseUp (const juce::MouseEvent& event)
{
    // Listen only to the card itself. Child buttons, sliders, their text boxes,
    // and the read-only labels retain their normal gestures without selecting it.
    if (isEnabled() && event.eventComponent == this && !event.mods.isPopupMenu()
        && event.getDistanceFromDragStart() < 5 && getLocalBounds().contains (event.getPosition())
        && onChannelSelected)
        onChannelSelected (channelIndex);
}

void ChannelPanelComponent::paint (juce::Graphics& g)
{
    const auto outerBounds = getLocalBounds().toFloat().reduced (selectionHighlighted ? 2.0f : 1.0f);
    ui::paintRoundedPanel (g,
                           outerBounds,
                           linkBackground,
                           selectionHighlighted ? accentColour : (hostOutline ? accentColour.withAlpha (0.46f) : textColour.withAlpha (0.28f)),
                           15.0f,
                           selectionHighlighted ? 3.5f : (hostOutline ? 1.6f : 1.2f));


}

void ChannelPanelComponent::resized()
{
    auto area = getLocalBounds().reduced (10);
    outputTargetLabel.setBounds(area.removeFromTop(24));

    if (layer == ChannelLayer::hardwareOutput)
    {
        outputPositionLabel.setBounds (area.removeFromTop (20));
        area.removeFromTop (4);
        outputProcessingLabel.setBounds(area.removeFromTop(24));
        area.removeFromTop (10);
    }

    auto firButtons=area.removeFromBottom(24);
    loadConvolutionButton.setBounds(firButtons.removeFromLeft((firButtons.getWidth()-6)/2));
    firButtons.removeFromLeft(6);clearConvolutionButton.setBounds(firButtons);
    area.removeFromBottom(4);convolutionStatusLabel.setBounds(area.removeFromBottom(28));
    area.removeFromBottom(6);
    auto footerArea = area.removeFromBottom (28);
    auto sliderArea = area;
    auto sliderWidth = (sliderArea.getWidth() - 10) / 2;
    auto gainArea = sliderArea.removeFromLeft (sliderWidth);
    sliderArea.removeFromLeft (10);
    auto delayArea = sliderArea.removeFromLeft (sliderWidth);
    if (layer == ChannelLayer::hardwareOutput)
    {
        gainLabel.setBounds (gainArea.removeFromTop (20));
        delayLabel.setBounds (delayArea.removeFromTop (20));
    }
    gainSlider.setBounds (gainArea);
    delaySlider.setBounds (delayArea);

    auto footerRow = footerArea.removeFromBottom (24);
    auto buttonWidth = (footerRow.getWidth() - 6) / 2;
    linkButton.setBounds (footerRow.removeFromLeft (buttonWidth));
    footerRow.removeFromLeft (6);
    peqButton.setBounds (footerRow.removeFromLeft (buttonWidth));
}
} // namespace xtc
