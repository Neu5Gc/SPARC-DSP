#include "BusMatrixComponent.h"

#include "DecibelText.h"
#include "UiTheme.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace xtc
{
namespace
{
constexpr int maxVisibleLanes = 32;
constexpr int matrixLabelWidth = 148;
constexpr int matrixHeaderHeight = 36;
constexpr int matrixCellWidth = 64;
constexpr int matrixCellHeight = 32;
constexpr int cardInset = 10;
constexpr int stageTabHeight = 28;
constexpr int statusHeight = 20;
constexpr int headingHeight = 20;
constexpr int verticalGap = 2;
constexpr int paneGap = 12;
constexpr int scrollbarThickness = 12;
constexpr int cardChromeHeight = 2 * cardInset + stageTabHeight + statusHeight
    + headingHeight + 2 * verticalGap;

const juce::String defaultStageNames[] {
    juce::String::fromUTF8("입력 -> 장면"), juce::String::fromUTF8("불러온 실내 매핑"), juce::String::fromUTF8("가상 출력 -> 장치")
};

int visibleCount (size_t count) noexcept
{
    return std::min (maxVisibleLanes, (int) count);
}
}

const BusMatrixCellSnapshot* BusMatrixViewSnapshot::cellAt (int source, int destination) const noexcept
{
    if (! juce::isPositiveAndBelow (source, (int) sourceLabels.size())
        || ! juce::isPositiveAndBelow (destination, (int) destinationLabels.size()))
        return nullptr;
    const auto index = (size_t) destination * sourceLabels.size() + (size_t) source;
    return index < cells.size() ? &cells[index] : nullptr;
}

BusMatrixCellSnapshot* BusMatrixViewSnapshot::cellAt (int source, int destination) noexcept
{
    return const_cast<BusMatrixCellSnapshot*> (std::as_const (*this).cellAt (source, destination));
}

std::vector<BusMatrixEditKind> busMatrixCellActions (const BusMatrixCellSnapshot& cell)
{
    if (! cell.connected || ! cell.editable) return {};
    std::vector<BusMatrixEditKind> actions { BusMatrixEditKind::setGain };
    if (cell.firEditable)
    {
        actions.push_back (BusMatrixEditKind::chooseFir);
        if (cell.firDescription.isNotEmpty()) actions.push_back (BusMatrixEditKind::clearFir);
    }
    return actions;
}

bool parseBusMatrixGainDb (const juce::String& text, double& gain)
{
    const auto number = text.trim().trimCharactersAtEnd ("dDbB ");
    if (number.isEmpty() || ! number.containsOnly ("0123456789.+-") || ! number.containsAnyOf ("0123456789")) return false;
    const auto db = number.getDoubleValue();
    if (! std::isfinite (db) || db < -60.0 || db > 12.0) return false;
    gain = juce::Decibels::decibelsToGain (db, -100.0);
    return true;
}

class BusMatrixComponent::MatrixView final : public juce::Component,
                                             public juce::SettableTooltipClient
{
public:
    MatrixView (BusMatrixComponent& parent, BusMatrixSide matrixSide)
        : owner (parent), side (matrixSide) {}

    void resized() override
    {
        // Geometry belongs to the matrix, not the viewport. Wide/long matrices
        // scroll instead of reducing hit targets or the space reserved for FIR.
        const auto& view = owner.viewFor (side);
        gridBounds = { matrixLabelWidth, owner.inputHeaderHeight (side),
            visibleCount (view.sourceLabels.size()) * matrixCellWidth,
            visibleCount (view.destinationLabels.size()) * matrixCellHeight };
        repaint();
    }

    juce::Rectangle<int> cellBounds (int source, int destination) const noexcept
    {
        const auto& view = owner.viewFor (side);
        const auto sources = visibleCount (view.sourceLabels.size());
        const auto destinations = visibleCount (view.destinationLabels.size());
        if (! juce::isPositiveAndBelow (source, sources)
            || ! juce::isPositiveAndBelow (destination, destinations)) return {};
        return { matrixLabelWidth + source * matrixCellWidth,
                 owner.inputHeaderHeight (side) + destination * matrixCellHeight,
                 matrixCellWidth, matrixCellHeight };
    }

    static int preferredWidth (const BusMatrixViewSnapshot& view) noexcept
    {
        return matrixLabelWidth + std::max (1, visibleCount (view.sourceLabels.size())) * matrixCellWidth;
    }

    static int preferredHeight (const BusMatrixViewSnapshot& view, int headerHeight) noexcept
    {
        return headerHeight + std::max (1, visibleCount (view.destinationLabels.size())) * matrixCellHeight;
    }

    void paint (juce::Graphics& g) override
    {
        const auto& view = owner.viewFor (side);
        const auto sources = visibleCount (view.sourceLabels.size());
        const auto destinations = visibleCount (view.destinationLabels.size());
        g.fillAll (ui::controlBackgroundColour());
        g.setColour (ui::textColour());
        g.setFont (juce::FontOptions (14.0f));
        if (sources == 0 || destinations == 0)
        {
            xtc::ui::drawText (g, juce::String::fromUTF8("이 행렬에 채널이 없습니다"), getLocalBounds().reduced (12),
                        juce::Justification::centredLeft);
            return;
        }

        const bool showMeters = owner.inputHeaderHeight (side) > matrixHeaderHeight;
        if (showMeters)
            xtc::ui::drawText (g, juce::String::fromUTF8("입력 피크 (dBFS)"), 4, 36, matrixLabelWidth - 8, 24, juce::Justification::centredLeft);
        for (int source = 0; source < sources; ++source)
        {
            g.setColour (ui::textColour());
            const auto cell = cellBounds (source, 0);
            xtc::ui::drawFittedText (g, view.sourceLabels[(size_t) source],
                              cell.getX() + 3, 2, cell.getWidth() - 6, matrixHeaderHeight - 4,
                              juce::Justification::centred, 2, 1.0f);
            if (showMeters && source < maximumProcessorInputChannels)
            {
                const auto& meter = owner.inputMeters[(size_t) source];
                const auto bar = juce::Rectangle<float> ((float) cell.getX() + 5, 36, (float) cell.getWidth() - 10, 6);
                g.setColour (ui::textColour().withAlpha (0.12f));
                g.fillRoundedRectangle (bar, 2);
                const auto colour = meter.clip ? juce::Colour (0xffc63b32)
                    : meter.db > -6 ? juce::Colour (0xffb87532) : ui::accentColour();
                g.setColour (colour);
                if (meter.active)
                    g.fillRoundedRectangle (bar.withWidth (bar.getWidth() * juce::jlimit (0.0f, 1.0f, (meter.db + 60) / 60)), 2);
                g.setColour (meter.clip ? colour : ui::textColour());
                xtc::ui::drawText (g, meter.text, cell.getX() + 3, 44, cell.getWidth() - 6, 16, juce::Justification::centred);
            }
        }
        // Meter invalidations touch only the header, not the matrix cells.
        if (! g.getClipBounds().intersects (gridBounds)) return;
        for (int destination = 0; destination < destinations; ++destination)
        {
            const auto firstCell = cellBounds (0, destination);
            const auto y = firstCell.getY();
            const auto rowHeight = firstCell.getHeight();
            g.setColour ((destination & 1) == 0 ? juce::Colours::white.withAlpha (0.16f)
                                                  : juce::Colours::black.withAlpha (0.05f));
            g.fillRect (0, y, getWidth(), rowHeight);
            g.setColour (ui::textColour());
            g.setFont (juce::FontOptions (14.0f));
            xtc::ui::drawText (g, view.destinationLabels[(size_t) destination],
                        4, y, matrixLabelWidth - 8, rowHeight,
                        juce::Justification::centredLeft, true);

            for (int source = 0; source < sources; ++source)
            {
                const auto hitBounds = cellBounds (source, destination);
                const auto inset = std::min (3, std::max (0, std::min (hitBounds.getWidth(),
                                                                      hitBounds.getHeight()) / 6));
                const auto bounds = hitBounds.reduced (inset);
                const auto radius = std::min (4.0f, (float) std::min (bounds.getWidth(), bounds.getHeight()) / 4.0f);
                const auto* cell = view.cellAt (source, destination);
                if (cell != nullptr && cell->connected)
                {
                    g.setColour (cell->firDescription.isNotEmpty() || cell->firOwner.isNotEmpty()
                        ? juce::Colour (0xffb87532).interpolatedWith (juce::Colours::white, 0.72f) : ui::selectionColour());
                    g.fillRoundedRectangle (bounds.toFloat(), radius);
                    g.setColour (juce::Colours::white);
                    xtc::ui::drawText (g, cell->firDescription.isNotEmpty() || cell->firOwner.isNotEmpty() ? "FIR" : "+",
                                bounds, juce::Justification::centred);
                }
                else
                {
                    g.setColour (ui::textColour().withAlpha (0.10f));
                    g.fillRoundedRectangle (bounds.toFloat(), radius);
                }
                if (owner.selectedSide == side && owner.selectedSource == source
                    && owner.selectedDestination == destination)
                {
                    g.setColour (ui::accentColour());
                    g.drawRoundedRectangle (bounds.toFloat().reduced (0.5f), radius, 1.0f);
                }
            }
        }
    }

    void mouseDown (const juce::MouseEvent& event) override
    {
        const auto indices = cellIndices (event.getPosition());
        if (indices.x < 0 || indices.y < 0) return;
        owner.selectCell (side, indices.x, indices.y, ! event.mods.isPopupMenu());
        if (event.mods.isPopupMenu()) owner.showCellMenu();
    }

    void mouseMove (const juce::MouseEvent& event) override
    {
        const auto indices = cellIndices (event.getPosition());
        const auto& view = owner.viewFor (side);
        const auto* cell = view.cellAt (indices.x, indices.y);
        if (cell == nullptr)
        {
            if (event.y < gridBounds.getY() && event.x >= gridBounds.getX()
                && gridBounds.getWidth() > 0 && event.x < gridBounds.getRight())
            {
                const auto source = indexAt (event.x - gridBounds.getX(), gridBounds.getWidth(),
                                             visibleCount (view.sourceLabels.size()));
                setTooltip (source >= 0 ? view.sourceLabels[(size_t) source]
                    + (owner.inputHeaderHeight (side) > matrixHeaderHeight
                       ? " | " + owner.getInputMeterText (source) + juce::String::fromUTF8(" dBFS (입력 게인 / EQ / 배분 전)") : juce::String()) : juce::String());
            }
            else if (event.x < gridBounds.getX() && event.y >= gridBounds.getY()
                     && gridBounds.getHeight() > 0 && event.y < gridBounds.getBottom())
            {
                const auto destination = indexAt (event.y - gridBounds.getY(), gridBounds.getHeight(),
                                                  visibleCount (view.destinationLabels.size()));
                setTooltip (destination >= 0 ? view.destinationLabels[(size_t) destination] : juce::String());
            }
            else setTooltip ({});
            return;
        }
        auto tooltip = view.sourceLabels[(size_t) indices.x] + " -> "
            + view.destinationLabels[(size_t) indices.y]
            + (cell->connected ? " | " + ui::decibelText (juce::Decibels::gainToDecibels (std::abs (cell->gain), -100.0f)) + " dB" : juce::String::fromUTF8(" | 연결 안 됨"));
        if (cell->firOwner.isNotEmpty()) tooltip += juce::String::fromUTF8(" | 담당: ") + cell->firOwner;
        if (cell->firDescription.isNotEmpty()) tooltip += " | FIR: " + cell->firDescription;
        tooltip += ! cell->editable || owner.stages[(size_t) owner.selectedStage].bypassed
            ? juce::String::fromUTF8(" | 읽기 전용 배분.")
            : (cell->connected ? juce::String::fromUTF8(" | 클릭하면 연결을 해제합니다. 오른쪽 클릭으로 음량")
                                + (cell->firEditable ? juce::String::fromUTF8("과 FIR") : juce::String()) + juce::String::fromUTF8("를 설정합니다.") : juce::String::fromUTF8(" | 클릭하면 연결합니다."));
        setTooltip (tooltip);
    }

private:
    static int indexAt (int position, int extent, int count) noexcept
    {
        if (extent <= 0 || count <= 0 || ! juce::isPositiveAndBelow (position, extent)) return -1;
        // Match floor-divided cell boundaries, including their first pixel.
        return ((position + 1) * count - 1) / extent;
    }

    juce::Point<int> cellIndices (juce::Point<int> position) const noexcept
    {
        if (! gridBounds.contains (position)) return { -1, -1 };
        const auto& view = owner.viewFor (side);
        return { indexAt (position.x - gridBounds.getX(), gridBounds.getWidth(),
                          visibleCount (view.sourceLabels.size())),
                 indexAt (position.y - gridBounds.getY(), gridBounds.getHeight(),
                          visibleCount (view.destinationLabels.size())) };
    }

    BusMatrixComponent& owner;
    BusMatrixSide side;
    juce::Rectangle<int> gridBounds;
};

BusMatrixComponent::BusMatrixComponent()
    : directView (std::make_unique<MatrixView> (*this, BusMatrixSide::direct)),
      beforeView (std::make_unique<MatrixView> (*this, BusMatrixSide::beforeVst)),
      afterView (std::make_unique<MatrixView> (*this, BusMatrixSide::afterVst))
{
    for (int i = 0; i < 3; ++i)
    {
        stages[(size_t) i].title = defaultStageNames[i];
        addAndMakeVisible (stageButtons[(size_t) i]);
        stageButtons[(size_t) i].setButtonText (defaultStageNames[i]);
        stageButtons[(size_t) i].setComponentID ("busMatrix.stage." + juce::String (i));
        stageButtons[(size_t) i].onClick = [this, i] { setStage (i); };
        ui::styleSecondaryButton (stageButtons[(size_t) i]);
    }

    for (auto* label : { &statusLabel, &directHeading, &beforeHeading, &afterHeading })
    {
        addAndMakeVisible (*label);
        label->setColour (juce::Label::textColourId, ui::textColour());
    }
    statusLabel.setComponentID ("busMatrix.status");

    for (auto* viewport : { &directViewport, &beforeViewport, &afterViewport })
    {
        addAndMakeVisible (*viewport);
        viewport->setScrollBarsShown (true, true);
        viewport->setScrollBarThickness (scrollbarThickness);
        viewport->setScrollOnDragMode (juce::Viewport::ScrollOnDragMode::never);
    }
    directViewport.setViewedComponent (directView.get(), false);
    beforeViewport.setViewedComponent (beforeView.get(), false);
    afterViewport.setViewedComponent (afterView.get(), false);
    directViewport.setComponentID ("busMatrix.directViewport");
    beforeViewport.setComponentID ("busMatrix.beforeVstViewport");
    afterViewport.setComponentID ("busMatrix.afterVstViewport");
    directView->setComponentID ("busMatrix.direct");
    beforeView->setComponentID ("busMatrix.beforeVst");
    afterView->setComponentID ("busMatrix.afterVst");

    addAndMakeVisible (bypassButton);
    bypassButton.setButtonText (juce::String::fromUTF8("우회"));
    bypassButton.setComponentID ("busMatrix.bypass");
    bypassButton.onClick = [this]
    {
        auto& stage = stages[(size_t) selectedStage];
        if (refreshing || selectedStage > 1 || ! stage.bypassAvailable) return;
        stage.bypassed = bypassButton.getToggleState();
        if (onBypassChanged) onBypassChanged (selectedStage, stage.bypassed);
    };

    ui::applyThemeRecursively (*this);
    refreshViews();
}

BusMatrixComponent::~BusMatrixComponent() { stopTimer(); }

int BusMatrixComponent::inputHeaderHeight (BusMatrixSide side) const noexcept
{
    return selectedStage == 0 && side != BusMatrixSide::afterVst ? 64 : matrixHeaderHeight;
}

juce::String BusMatrixComponent::getInputMeterText (int channel) const
{
    return juce::isPositiveAndBelow (channel, maximumProcessorInputChannels)
        ? inputMeters[(size_t) channel].text : juce::String ("--");
}

void BusMatrixComponent::updateInputMeters (const InputPeaks& peaks, std::uint32_t nowMs)
{
    bool changed = false;
    for (size_t i = 0; i < inputMeters.size(); ++i)
    {
        const auto& peak = peaks[i];
        InputMeter next;
        // The audio thread may publish after the caller sampled the clock.
        const auto age = (std::int32_t) (nowMs - peak.updatedMs);
        next.active = peak.hasData && age >= -100 && age < 500;
        if (next.active)
        {
            next.db = std::round (peak.peakDb * 10) / 10;
            if (next.db == 0.0f) next.db = 0.0f; // Do not format rounded negative zero as -0.0.
            next.clip = (peak.clippedSamples != 0 || peak.nonFiniteSamples != 0)
                && (std::int32_t) (nowMs - peak.lastClipMs) < 1000;
            next.text = next.clip ? "CLIP" : next.db <= -160 ? "-inf" : juce::String (next.db, 1);
        }
        auto& current = inputMeters[i];
        if (current.db != next.db || current.active != next.active || current.clip != next.clip)
        { current = std::move (next); changed = true; }
    }
    if (changed && selectedStage == 0)
    {
        auto* view = stages[0].vstActive ? beforeView.get() : directView.get();
        view->repaint (0, 36, view->getWidth(), 28);
    }
}

void BusMatrixComponent::updateMeterActivity()
{
    if (isShowing() && selectedStage == 0)
    {
        if (! isTimerRunning()) { timerCallback(); startTimerHz (30); }
    }
    else stopTimer();
}

void BusMatrixComponent::timerCallback()
{
    if (! isShowing() || selectedStage != 0) { stopTimer(); return; }
    if (readInputMeters) updateInputMeters (readInputMeters(), juce::Time::getMillisecondCounter());
}

void BusMatrixComponent::setStages (std::array<BusMatrixStageSnapshot, 3> updated)
{
    const auto previousHeight = getPreferredHeight (getWidth());
    const auto& oldView = viewFor (selectedSide);
    const auto& nextStage = updated[(size_t) selectedStage];
    const auto& nextView = selectedSide == BusMatrixSide::beforeVst ? nextStage.beforeVst
                         : selectedSide == BusMatrixSide::afterVst ? nextStage.afterVst : nextStage.direct;
    // A gain publication preserves selection. A lane-layout change must not
    // silently attach that selection to a different channel at the same index.
    if (oldView.sourceLabels != nextView.sourceLabels
        || oldView.destinationLabels != nextView.destinationLabels)
    {
        selectedSource = selectedDestination = -1;
        clearRememberedGains();
    }
    for (auto& stage : updated)
        for (auto* view : { &stage.direct, &stage.beforeVst, &stage.afterVst })
        {
            jassert (view->sourceLabels.size() <= maxVisibleLanes
                     && view->destinationLabels.size() <= maxVisibleLanes);
            const auto expected = view->sourceLabels.size() * view->destinationLabels.size();
            if (view->cells.size() < expected)
                view->cells.resize (expected);
        }
    stages = std::move (updated);
    if (!stages[(size_t) selectedStage].visible)
    {
        for (int index = 0; index < (int) stages.size(); ++index)
            if (stages[(size_t) index].visible) { selectedStage = index; break; }
        selectedSource = selectedDestination = -1;
        selectedSide = BusMatrixSide::direct;
    }
    updateMeterActivity();
    refreshViews();
    if (previousHeight != getPreferredHeight (getWidth()) && onPreferredHeightChanged)
        onPreferredHeightChanged();
}

void BusMatrixComponent::setStage (int stage)
{
    if (! juce::isPositiveAndBelow (stage, 3) || !stages[(size_t)stage].visible) return;
    if (stage == selectedStage) return;
    const auto previousHeight = getPreferredHeight (getWidth());
    selectedStage = stage;
    updateMeterActivity();
    selectedSide = stages[(size_t) stage].vstActive ? BusMatrixSide::beforeVst
                                                    : BusMatrixSide::direct;
    selectedSource = selectedDestination = -1;
    for (auto* viewport : { &directViewport, &beforeViewport, &afterViewport })
        viewport->setViewPosition (0, 0);
    refreshViews();
    if (previousHeight != getPreferredHeight (getWidth()) && onPreferredHeightChanged)
        onPreferredHeightChanged();
}

int BusMatrixComponent::getPreferredHeight (int width) const noexcept
{
    const auto& stage = stages[(size_t) selectedStage];
    const auto innerWidth = std::max (1, width - 2 * cardInset);
    const auto paneWidth = stage.vstActive ? std::max (1, (innerWidth - paneGap) / 2) : innerWidth;
    const auto heightFor = [this, paneWidth] (const auto& view, BusMatrixSide side)
    {
        return MatrixView::preferredHeight (view, inputHeaderHeight (side))
            + (MatrixView::preferredWidth (view) > paneWidth ? scrollbarThickness : 0);
    };
    return cardChromeHeight + (stage.vstActive
        ? std::max (heightFor (stage.beforeVst, BusMatrixSide::beforeVst), heightFor (stage.afterVst, BusMatrixSide::afterVst))
        : heightFor (stage.direct, BusMatrixSide::direct));
}

juce::Rectangle<int> BusMatrixComponent::getCellBounds (BusMatrixSide side, int source,
                                                       int destination) const noexcept
{
    const auto* view = side == BusMatrixSide::beforeVst ? beforeView.get()
                     : side == BusMatrixSide::afterVst ? afterView.get() : directView.get();
    if (! view->isVisible()) return {};
    return getLocalArea (view, view->cellBounds (source, destination));
}

const BusMatrixViewSnapshot& BusMatrixComponent::viewFor (BusMatrixSide side) const noexcept
{
    const auto& stage = stages[(size_t) selectedStage];
    switch (side)
    {
        case BusMatrixSide::beforeVst: return stage.beforeVst;
        case BusMatrixSide::afterVst: return stage.afterVst;
        case BusMatrixSide::direct: return stage.direct;
    }
    return stage.direct;
}

BusMatrixViewSnapshot& BusMatrixComponent::viewFor (BusMatrixSide side) noexcept
{
    return const_cast<BusMatrixViewSnapshot&> (std::as_const (*this).viewFor (side));
}

void BusMatrixComponent::selectCell (BusMatrixSide side, int source, int destination, bool toggle)
{
    selectedSide = side;
    selectedSource = source;
    selectedDestination = destination;
    if (toggle) toggleSelectedConnection();
    directView->repaint();
    beforeView->repaint();
    afterView->repaint();
}

void BusMatrixComponent::showCellMenu()
{
    const auto& view = viewFor (selectedSide);
    const auto* cell = view.cellAt (selectedSource, selectedDestination);
    if (cell == nullptr || stages[(size_t) selectedStage].bypassed) return;
    const auto actions = busMatrixCellActions (*cell);
    if (actions.empty()) return;
    BusMatrixEdit edit;
    edit.stage = selectedStage; edit.side = selectedSide;
    edit.source = selectedSource; edit.destination = selectedDestination;
    edit.connected = true; edit.gain = cell->gain; edit.firOwner = cell->firOwner;
    juce::PopupMenu menu;
    menu.addSectionHeader (view.sourceLabels[(size_t) selectedSource] + " -> " + view.destinationLabels[(size_t) selectedDestination]);
    for (const auto action : actions)
        menu.addItem ((int) action + 1, action == BusMatrixEditKind::setGain
            ? juce::String::fromUTF8 ("음량... (") + ui::decibelText (juce::Decibels::gainToDecibels (std::abs (cell->gain), -100.0f)) + " dB)"
            : action == BusMatrixEditKind::chooseFir ? juce::String::fromUTF8 ("FIR 불러오기...") : juce::String::fromUTF8 ("FIR 지우기"));
    menu.showMenuAsync (juce::PopupMenu::Options().withMousePosition(),
        [safe = juce::Component::SafePointer<BusMatrixComponent> (this), edit, sources = view.sourceLabels, destinations = view.destinationLabels] (int result) mutable
        {
            if (safe == nullptr || result == 0 || safe->selectedStage != edit.stage) return;
            const auto& current = safe->viewFor (edit.side);
            if (current.sourceLabels != sources || current.destinationLabels != destinations) return;
            edit.kind = (BusMatrixEditKind) (result - 1);
            if (edit.kind == BusMatrixEditKind::setGain) safe->askForGain (edit);
            else if (safe->onEdit) safe->onEdit (edit);
        });
}

void BusMatrixComponent::askForGain (BusMatrixEdit edit)
{
    const auto& view = viewFor (edit.side);
    auto* window = new juce::AlertWindow (juce::String::fromUTF8 ("경로 음량"),
        view.sourceLabels[(size_t) edit.source] + " -> " + view.destinationLabels[(size_t) edit.destination]
            + juce::String::fromUTF8 ("\n-60~+12 dB를 입력하세요."), juce::MessageBoxIconType::NoIcon, this);
    window->addTextEditor ("gain", ui::decibelText (juce::Decibels::gainToDecibels (std::abs (edit.gain), -100.0f)), "dB");
    window->addButton (juce::String::fromUTF8 ("적용"), 1, juce::KeyPress (juce::KeyPress::returnKey));
    window->addButton (juce::String::fromUTF8 ("취소"), 0, juce::KeyPress (juce::KeyPress::escapeKey));
    window->enterModalState (true, juce::ModalCallbackFunction::create (
        [safe = juce::Component::SafePointer<BusMatrixComponent> (this), window, edit, sources = view.sourceLabels, destinations = view.destinationLabels] (int result) mutable
        {
            double gain = 0;
            if (result == 0 || safe == nullptr || ! safe->onEdit || safe->selectedStage != edit.stage
                || safe->viewFor (edit.side).sourceLabels != sources || safe->viewFor (edit.side).destinationLabels != destinations) return;
            if (! parseBusMatrixGainDb (window->getTextEditorContents ("gain"), gain))
            { safe->askForGain (edit); return; }
            edit.gain = (float) (edit.gain < 0 ? -gain : gain);
            safe->onEdit (edit);
        }), true);
}

void BusMatrixComponent::clearRememberedGains()
{
    for (int i = getProperties().size(); --i >= 0;)
        if (const auto name = getProperties().getName (i); name.toString().startsWith ("busMatrix.gain.")) getProperties().remove (name);
}

void BusMatrixComponent::toggleSelectedConnection()
{
    if (std::exchange (rememberedGeneration, gainGeneration) != gainGeneration) clearRememberedGains();
    auto* cell = viewFor (selectedSide).cellAt (selectedSource, selectedDestination);
    if (cell == nullptr || ! cell->editable || stages[(size_t) selectedStage].bypassed) return;
    BusMatrixEdit edit;
    edit.stage = selectedStage;
    edit.side = selectedSide;
    edit.kind = BusMatrixEditKind::setConnection;
    edit.source = selectedSource;
    edit.destination = selectedDestination;
    edit.connected = ! cell->connected;
    // A click that disconnects a path by mistake must not lose its volume.
    const juce::Identifier remembered ("busMatrix.gain." + juce::String (selectedStage) + "." + juce::String ((int) selectedSide)
                                       + "." + juce::String (selectedSource) + "." + juce::String (selectedDestination));
    if (cell->connected) getProperties().set (remembered, cell->gain);
    edit.gain = cell->connected ? cell->gain : (float) getProperties().getWithDefault (remembered, 1.0f);
    edit.firOwner = cell->firOwner;
    cell->connected = edit.connected;
    if (edit.connected) cell->gain = edit.gain;
    if (onEdit) onEdit (edit);
}

void BusMatrixComponent::refreshViews()
{
    const auto& stage = stages[(size_t) selectedStage];
    const auto dual = stage.vstActive;
    for (int i = 0; i < 3; ++i)
    {
        auto& button = stageButtons[(size_t) i];
        button.setVisible(stages[(size_t)i].visible);
        button.setButtonText (stages[(size_t) i].title.isNotEmpty()
            ? stages[(size_t) i].title : defaultStageNames[i]);
        button.setToggleState (i == selectedStage, juce::dontSendNotification);
    }
    statusLabel.setText (stage.status, juce::dontSendNotification);
    bypassButton.setVisible (selectedStage < 2 && stage.bypassAvailable);
    bypassButton.setToggleState (stage.bypassed, juce::dontSendNotification);
    bypassButton.setTooltip (stage.title + (stage.bypassed ? juce::String::fromUTF8(" 우회 중") : juce::String::fromUTF8(" 처리 사용 중")));
    directHeading.setText (stage.direct.title.isNotEmpty() ? stage.direct.title : juce::String::fromUTF8("배분 / FIR 행렬"),
                           juce::dontSendNotification);
    beforeHeading.setText (stage.beforeVst.title.isNotEmpty() ? stage.beforeVst.title : juce::String::fromUTF8("입력 -> VST3"),
                           juce::dontSendNotification);
    afterHeading.setText (stage.afterVst.title.isNotEmpty() ? stage.afterVst.title : juce::String::fromUTF8("VST3 -> 출력"),
                          juce::dontSendNotification);
    directView->setVisible (! dual);
    directViewport.setVisible (! dual);
    directHeading.setVisible (! dual);
    beforeView->setVisible (dual);
    beforeViewport.setVisible (dual);
    beforeHeading.setVisible (dual);
    afterView->setVisible (dual);
    afterViewport.setVisible (dual);
    afterHeading.setVisible (dual);
    directView->resized();
    beforeView->resized();
    afterView->resized();
    if (dual && selectedSide == BusMatrixSide::direct)
        selectedSource = selectedDestination = -1;
    if (! dual && selectedSide != BusMatrixSide::direct)
        selectedSource = selectedDestination = -1;
    selectedSide = dual && selectedSide == BusMatrixSide::direct ? BusMatrixSide::beforeVst
                 : (! dual ? BusMatrixSide::direct : selectedSide);
    selectDefaultCell();
    resized();
}

void BusMatrixComponent::selectDefaultCell()
{
    if (viewFor (selectedSide).cellAt (selectedSource, selectedDestination) != nullptr) return;
    // Highlight an existing editable connection without changing saved routing.
    const auto dual = stages[(size_t) selectedStage].vstActive;
    for (int preference = 0; preference < 3; ++preference)
        for (const auto side : { BusMatrixSide::direct, BusMatrixSide::beforeVst, BusMatrixSide::afterVst })
        {
            if ((side == BusMatrixSide::direct) == dual) continue;
            const auto& view = viewFor (side);
            for (int destination = 0; destination < visibleCount (view.destinationLabels.size()); ++destination)
                for (int source = 0; source < visibleCount (view.sourceLabels.size()); ++source)
                    if (const auto* cell = view.cellAt (source, destination))
                        if ((preference == 0 && cell->editable && cell->connected)
                            || (preference == 1 && cell->editable)
                            || (preference == 2 && cell->connected))
                        {
                            selectedSide = side;
                            selectedSource = source;
                            selectedDestination = destination;
                            return;
                        }
        }
}

void BusMatrixComponent::paint (juce::Graphics& g)
{
    ui::paintCard (g, getLocalBounds());
}

void BusMatrixComponent::resized()
{
    auto area = getLocalBounds().reduced (cardInset);
    auto tabs = area.removeFromTop (stageTabHeight);
    const int visibleStages=(int)std::count_if(stages.begin(),stages.end(),[](const auto& s){return s.visible;});
    const auto tabWidth = std::max (1, (tabs.getWidth() - 8*(visibleStages-1)) / std::max(1,visibleStages));
    for (int i = 0; i < 3; ++i)
    {
        if(!stages[(size_t)i].visible)continue;
        stageButtons[(size_t) i].setBounds (tabs.removeFromLeft (tabWidth));
        if (i < 2) tabs.removeFromLeft (8);
    }
    area.removeFromTop (verticalGap);
    auto statusRow = area.removeFromTop (statusHeight);
    if (bypassButton.isVisible())
    {
        bypassButton.setBounds (statusRow.removeFromRight (92));
        statusRow.removeFromRight (8);
    }
    statusLabel.setBounds (statusRow);
    const auto layoutMatrix = [this] (MatrixView& view, juce::Viewport& viewport,
                                      juce::Rectangle<int> bounds, BusMatrixSide side)
    {
        const auto& snapshot = viewFor (side);
        const auto width = MatrixView::preferredWidth (snapshot);
        const auto height = MatrixView::preferredHeight (snapshot, inputHeaderHeight (side));
        const auto desiredHeight = height + (width > bounds.getWidth() ? scrollbarThickness : 0);
        // A shorter VST input matrix does not stretch its rows to match the
        // output matrix. Short windows gain vertical scrolling as a fallback.
        viewport.setBounds (bounds.withHeight (std::min (bounds.getHeight(), desiredHeight)));
        view.setSize (width, height);
        view.resized(); // Counts can change without changing the content size.
    };

    const auto dual = stages[(size_t) selectedStage].vstActive;
    if (! dual)
    {
        directHeading.setBounds (area.removeFromTop (headingHeight));
        layoutMatrix (*directView, directViewport, area, BusMatrixSide::direct);
        return;
    }

    // Keep the pair alongside each other; adding columns costs horizontal
    // scrolling rather than another matrix's worth of vertical page space.
    auto first = area.removeFromLeft ((area.getWidth() - paneGap) / 2);
    area.removeFromLeft (paneGap);
    beforeHeading.setBounds (first.removeFromTop (headingHeight));
    afterHeading.setBounds (area.removeFromTop (headingHeight));
    layoutMatrix (*beforeView, beforeViewport, first, BusMatrixSide::beforeVst);
    layoutMatrix (*afterView, afterViewport, area, BusMatrixSide::afterVst);
}
} // namespace xtc
