#include "HardwareOutputProcessingComponent.h"

#include "Audio/Engine/AudioEngine.h"
#include "Ui/Routing/ChannelPanelComponent.h"
#include "Ui/Routing/RoutingComponent.h"
#include "UiTheme.h"
#include "ResponsiveCardLayout.h"
#include <algorithm>

namespace xtc
{
namespace
{
constexpr int headerHeight = 52;
constexpr int minStripWidth = 196;
constexpr int stripGap = 14;
constexpr int horizontalInset = 8;
constexpr int bottomInset = 18;

int columnCount (int width) noexcept
{
    return juce::jlimit (1, 6, (width - horizontalInset * 2 + stripGap) / (minStripWidth + stripGap));
}

std::vector<int> normalisedIndices (const std::vector<int>& indices)
{
    auto result = indices;
    result.erase (std::remove_if (result.begin(), result.end(), [] (int index) { return index < 0; }), result.end());
    std::sort (result.begin(), result.end());
    result.erase (std::unique (result.begin(), result.end()), result.end());
    return result;
}
}

HardwareOutputProcessingComponent::HardwareOutputProcessingComponent (RoutingComponent& routingToUse,
                                                                      AudioEngine& engineToUse)
    : routing (routingToUse), audioEngine (engineToUse)
{
    deviceSettings.setComponentID ("stageDeviceSettings");
    addChildComponent (deviceSettings);
    addChildComponent(selector);addChildComponent(previous);addChildComponent(following);
    previous.setTitle(juce::String::fromUTF8("이전 스피커"));
    following.setTitle(juce::String::fromUTF8("다음 스피커"));
    previous.onClick=[this]{selectRow(selectedRow-1);};
    following.onClick=[this]{selectRow(selectedRow+1);};
    selector.onChange=[this]{selectRow(selector.getSelectedItemIndex());};
    audioEngine.addChangeListener (this);
    routing.addChangeListener (this);
    static_cast<void> (rebuildRowsIfNeeded());
}

HardwareOutputProcessingComponent::~HardwareOutputProcessingComponent()
{
    cancelPendingUpdate();
    routing.removeChangeListener (this);
    audioEngine.removeChangeListener (this);
}

int HardwareOutputProcessingComponent::getPreferredContentHeight (int width) const noexcept
{
    if (rows.empty()) return 82;
    if(width<=240)return headerHeight+rows.front()->getPreferredHeight()+bottomInset;
    const auto columns = columnCount (width);
    const auto rowCount = ((int) rows.size() + columns - 1) / columns;
    return headerHeight + rowCount * rows.front()->getPreferredHeight()
           + (rowCount - 1) * stripGap + bottomInset;
}

int HardwareOutputProcessingComponent::getPreferredContentWidth (int availableWidth) const noexcept
{
    return availableWidth;
}

void HardwareOutputProcessingComponent::paint (juce::Graphics& g)
{
    ui::paintCard (g, getLocalBounds());
    g.setColour (ui::textColour());
    g.setFont (juce::FontOptions (18.0f, juce::Font::bold));
    if(rows.empty()||getWidth()>240)
        xtc::ui::drawText (g, juce::String::fromUTF8("스피커 선택"), 16, 12, getWidth() - 32, 24,
                juce::Justification::left, false);
    if (rows.empty())
    {
        g.setColour (ui::textColour().withAlpha (0.7f));
        g.setFont (juce::FontOptions (ui::bodyFontSize));
        xtc::ui::drawText (g, eligibleOutputIndices ? juce::String::fromUTF8("해당하는 장치 출력이 없습니다.") : juce::String::fromUTF8("미배정 스피커"),
                    horizontalInset, 40, getWidth() - (deviceSettings.isVisible()?116:20), 28,
                    juce::Justification::left, false);
    }
}

void HardwareOutputProcessingComponent::resized()
{
    const bool compact=getWidth()<=240 && !rows.empty();
    previous.setVisible(compact);following.setVisible(compact);selector.setVisible(compact);
    if(compact)
    {
        selectedRow=juce::jlimit(0,int(rows.size())-1,selectedRow);
        auto header=getLocalBounds().reduced(8,6).removeFromTop(40);
        previous.setBounds(header.removeFromLeft(40));following.setBounds(header.removeFromRight(40));
        previous.setEnabled(selectedRow>0);following.setEnabled(selectedRow+1<int(rows.size()));
        selector.setBounds(header.reduced(4,0));
        selector.setSelectedItemIndex(selectedRow,juce::dontSendNotification);
    }
    deviceSettings.setVisible (rows.empty() && !eligibleOutputIndices && bool (deviceSettings.onClick));
    deviceSettings.setBounds (getWidth()-108, 38, 100, 40);
    const auto columns = std::min (columnCount (getWidth()), std::max (1, (int) rows.size()));
    const int stripWidth = std::max (1, (getWidth() - 2 * horizontalInset + stripGap) / columns - stripGap);
    for (size_t index = 0; index < rows.size(); ++index)
    {
        auto& row = *rows[index];
        row.setVisible(!compact || int(index)==selectedRow);
        if(!row.isVisible())continue;
        const auto height = row.getPreferredHeight();
        row.setBounds (horizontalInset + ((int) index % columns) * (stripWidth + stripGap),
                       headerHeight + (compact?0:((int) index / columns) * (height + stripGap)), stripWidth, height);
    }
}

void HardwareOutputProcessingComponent::selectRow(int index)
{
    if(!isEnabled() || !juce::isPositiveAndBelow(index,int(rows.size())))return;
    selectedRow=index;
    resized();
    if(onOutputSelected)onOutputSelected(displayedOutputIndices[size_t(index)]);
}

void HardwareOutputProcessingComponent::setHighlightedOutputIndex (int outputIndex)
{
    setHighlightedOutputIndices (outputIndex < 0 ? std::vector<int>{} : std::vector<int>{outputIndex});
}

void HardwareOutputProcessingComponent::setHighlightedOutputIndices (const std::vector<int>& indices)
{
    const auto next = normalisedIndices (indices);
    if (highlightedOutputIndices == next) return;
    highlightedOutputIndices = next;
    if(next.size()==1)
    {
        const auto match=std::find(displayedOutputIndices.begin(),displayedOutputIndices.end(),next.front());
        if(match!=displayedOutputIndices.end())selectedRow=int(match-displayedOutputIndices.begin());
        resized();
    }
    refreshHighlights();
}

void HardwareOutputProcessingComponent::setEligibleOutputIndices (const std::vector<int>& indices)
{
    const auto next = normalisedIndices (indices);
    if (eligibleOutputIndices && *eligibleOutputIndices == next) return;
    eligibleOutputIndices = next;
    triggerAsyncUpdate();
}

void HardwareOutputProcessingComponent::clearOutputFilter()
{
    if (!eligibleOutputIndices) return;
    eligibleOutputIndices.reset();
    triggerAsyncUpdate();
}

void HardwareOutputProcessingComponent::refreshHighlights()
{
    for (size_t index = 0; index < rows.size(); ++index)
        rows[index]->setSelectionHighlighted (std::binary_search (
            highlightedOutputIndices.begin(), highlightedOutputIndices.end(), displayedOutputIndices[index]));
}

void HardwareOutputProcessingComponent::refreshFromRouting() { triggerAsyncUpdate(); }
void HardwareOutputProcessingComponent::visibilityChanged() { if (isShowing()) triggerAsyncUpdate(); }

void HardwareOutputProcessingComponent::handleAsyncUpdate()
{
    if (!isShowing()) return;
    const auto changed = rebuildRowsIfNeeded();
    for (auto& row : rows) row->refreshFromState();
    refreshHighlights();
    if (changed)
    {
        resized();
        repaint();
        if (onPreferredHeightChanged) onPreferredHeightChanged();
    }
}

void HardwareOutputProcessingComponent::changeListenerCallback (juce::ChangeBroadcaster* source)
{
    if (source == &audioEngine || source == &routing) refreshFromRouting();
}

bool HardwareOutputProcessingComponent::rebuildRowsIfNeeded()
{
    std::vector<int> next;
    for (int output = 0; output < routing.getHardwareOutputCount(); ++output)
        if (routing.getHardwareOutputRole(output)!=OutputRole::none
            && (!eligibleOutputIndices || std::binary_search (eligibleOutputIndices->begin(), eligibleOutputIndices->end(), output)))
            next.push_back (output);
    selector.clear(juce::dontSendNotification);
    for(int output:next)
    {
        const auto name=routing.activeSpeakerPosition(output);
        selector.addItem(name.isEmpty()?juce::String::fromUTF8("출력 ")+juce::String(output+1):name,output+1);
    }
    selector.setSelectedItemIndex(selectedRow,juce::dontSendNotification);
    if (displayedOutputIndices == next) return false;
    rows.clear();
    displayedOutputIndices = std::move (next);
    rows.reserve (displayedOutputIndices.size());
    for (const auto output : displayedOutputIndices)
    {
        auto row = std::make_unique<ChannelPanelComponent> (routing, output);
        row->onChannelSelected = [this] (int index)
        {
            if (isEnabled() && onOutputSelected) onOutputSelected (index);
        };
        addAndMakeVisible (*row);
        rows.push_back (std::move (row));
    }
    refreshHighlights();
    return true;
}
RoomOutputSettingsComponent::RoomOutputSettingsComponent (RoutingComponent&, AudioEngine&)
{
    matrix.setComponentID ("room.customMatrix");
    addAndMakeVisible (matrix);
    matrix.onEdit = [this] (const BusMatrixEdit& edit) { if (onEdit) onEdit (edit); };
    const auto changed = [this] { resized(); if (sizeChanged) sizeChanged(); };
    matrix.onPreferredHeightChanged = changed;
}
void RoomOutputSettingsComponent::setStages (std::array<BusMatrixStageSnapshot, 3> stages)
{
    stages[0].visible = stages[1].visible = false;
    stages[2].visible = true;
    matrix.setVisible(!stages[2].direct.destinationLabels.empty());
    matrix.setStages (std::move (stages));
}
void RoomOutputSettingsComponent::setPreferredContentSizeChangedCallback (std::function<void()> callback)
{ sizeChanged = std::move (callback); }
int RoomOutputSettingsComponent::getPreferredContentHeight (int width) const
{
    const auto frame = ui::cardFrame (juce::jmax (720, width));
    return frame.getY() + 78 + (matrix.isVisible()?matrix.getPreferredHeight (frame.getWidth()) + 12:0)
        + ui::cardPageMargin;
}
void RoomOutputSettingsComponent::resized()
{
    auto area = ui::cardFrame (juce::jmax (720, getWidth())).withHeight (getHeight());
    area.removeFromTop (78);
    matrix.setBounds (matrix.isVisible()?area.removeFromTop (matrix.getPreferredHeight (area.getWidth())):juce::Rectangle<int>{});

}
void RoomOutputSettingsComponent::paint (juce::Graphics& g)
{
    g.fillAll (ui::bodyColour());
    auto area = ui::cardFrame (juce::jmax (720, getWidth())).withHeight (78);
    g.setColour (ui::textColour()); g.setFont (juce::FontOptions (26.0f, juce::Font::bold));
    xtc::ui::drawText (g, juce::String::fromUTF8("사용자 지정 출력 믹스"), area.removeFromTop (32), juce::Justification::left, false);
    g.setFont (juce::FontOptions (16.0f));
    xtc::ui::drawText (g, juce::String::fromUTF8(matrix.isVisible() ? "각 재생 채널을 사용자 지정 출력에 보낼 음량과 경로별 FIR를 설정합니다." : "재생 구성에서 사용자 지정 출력을 배정하면 믹스를 편집할 수 있습니다."),
        area.removeFromTop (30), juce::Justification::left, false);
}
} // namespace xtc
