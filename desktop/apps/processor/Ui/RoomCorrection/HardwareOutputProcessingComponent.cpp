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
constexpr int stripWidth = 128;
constexpr int stripGap = 8;
constexpr int horizontalInset = 18;
constexpr int bottomInset = 18;

int columnCount (int width) noexcept
{
    return juce::jlimit (1, 6, (width - horizontalInset * 2 + stripGap) / (stripWidth + stripGap));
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
    if (rows.empty()) return headerHeight + 36 + bottomInset;
    const auto columns = columnCount (width);
    const auto rowCount = ((int) rows.size() + columns - 1) / columns;
    return headerHeight + rowCount * rows.front()->getPreferredHeight()
           + (rowCount - 1) * stripGap + bottomInset;
}

int HardwareOutputProcessingComponent::getPreferredContentWidth (int availableWidth) const noexcept
{
    const auto columns = juce::jmin (columnCount (availableWidth), juce::jmax (1, (int) rows.size()));
    return juce::jmin (availableWidth, juce::jmax (300, horizontalInset * 2 + columns * (stripWidth + stripGap) - stripGap));
}

void HardwareOutputProcessingComponent::paint (juce::Graphics& g)
{
    ui::paintCard (g, getLocalBounds().withWidth (getPreferredContentWidth (getWidth())), 18.0f);
    g.setColour (ui::textColour());
    g.setFont (juce::FontOptions (22.0f, juce::Font::bold));
    xtc::ui::drawText (g, juce::String::fromUTF8("채널별 개별 필터"), 16, 12, getWidth() - 32, 24,
                juce::Justification::left, false);
    if (rows.empty())
    {
        g.setColour (ui::textColour().withAlpha (0.7f));
        g.setFont (juce::FontOptions (16.0f));
        xtc::ui::drawText (g, eligibleOutputIndices ? juce::String::fromUTF8("해당하는 장치 출력이 없습니다.") : juce::String::fromUTF8("사용 가능한 장치 출력이 없습니다."),
                    horizontalInset, headerHeight, getWidth() - horizontalInset * 2, 28,
                    juce::Justification::left, false);
    }
}

void HardwareOutputProcessingComponent::resized()
{
    const auto columns = columnCount (getWidth());
    for (size_t index = 0; index < rows.size(); ++index)
    {
        auto& row = *rows[index];
        const auto height = row.getPreferredHeight();
        row.setBounds (horizontalInset + ((int) index % columns) * (stripWidth + stripGap),
                       headerHeight + ((int) index / columns) * (height + stripGap), stripWidth, height);
    }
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
    // During a held switch the installed roles still belong to the previous
    // bank. Use the same rows as ChannelPanelComponent and its clear action.
    const auto edited = routing.editedRoutingState();
    for (int output = 0; output < (int) edited.outputChannels.size(); ++output)
        if (edited.outputChannels[(size_t) output].role != OutputRole::none
            && (!eligibleOutputIndices || std::binary_search (eligibleOutputIndices->begin(), eligibleOutputIndices->end(), output)))
            next.push_back (output);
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
