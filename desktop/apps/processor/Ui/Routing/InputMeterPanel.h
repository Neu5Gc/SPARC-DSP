// SPDX-License-Identifier: AGPL-3.0-only
#pragma once

#include "InputMeterStrip.h"

namespace xtc::ui
{
// Also rendered in the device-free receiver tests. The live owner supplies
// levels and names, so viewport changes never sample devices or restart audio.
class InputMeterPanel : public juce::Component, public juce::SettableTooltipClient,
                        private juce::ScrollBar::Listener
{
public:
    static constexpr int preferredHeight = 254;
    InputMeterPanel()
    {
        setComponentID ("playback.liveInput");
        setTitle (juce::String::fromUTF8 ("수신 채널과 입력 레벨"));
        addAndMakeVisible (scroll);
        scroll.addListener (this);
        scroll.setWantsKeyboardFocus (true);
        scroll.setTitle (juce::String::fromUTF8 ("입력 신호 목록 스크롤"));
    }

    // In the renderer the persistent dock already announces idle input.
    bool dockShowsPending = false;
    void showInput (PlaybackInputPresentation next)
    {
        if (data == next) return;
        const bool changed = data.signals.size() != next.signals.size() || data.source != next.source;
        data = std::move (next);
        const auto help = data.description();
        setDescription (help);
        updateTooltip();
        if (changed)
        {
            scroll.setCurrentRangeStart (0, juce::dontSendNotification);
            resized();
        }
        repaint();
    }

    void resized() override
    {
        const int content = rows() * rowHeight, visible = std::max (1, getHeight() - headerHeight - 6);
        scroll.setBounds (getWidth() - 15, headerHeight, 12, visible);
        scroll.setVisible (content > visible);
        scroll.setRangeLimits (0.0, std::max (content, visible), juce::dontSendNotification);
        scroll.setCurrentRange (scroll.getCurrentRangeStart(), visible, juce::dontSendNotification);
    }

    void mouseMove (const juce::MouseEvent& event) override
    {
        hover = event.getPosition();
        updateTooltip();
    }

    void mouseExit (const juce::MouseEvent&) override
    {
        hover = { -1, -1 };
        updateTooltip();
    }

    void mouseWheelMove (const juce::MouseEvent& e, const juce::MouseWheelDetails& wheel) override
    {
        const auto next = scroll.getCurrentRange().movedToStartAt (scroll.getCurrentRangeStart() - wheel.deltaY * 180.0);
        if (scroll.isVisible() && scroll.setCurrentRange (next))
            return;
        juce::Component::mouseWheelMove (e, wheel);
    }

    void paint (juce::Graphics& g) override
    {
        using juce::String;
        if (dockShowsPending && data.signals.empty() && !data.blocked && !data.expired) return;
        paintCard (g, getLocalBounds());
        auto area = getLocalBounds().reduced (16, 10);
        auto heading = area.removeFromTop (26);
        auto state = heading.removeFromRight (std::min (heading.getWidth() / 2, 180));
        g.setFont (juce::FontOptions (bodyFontSize, juce::Font::bold));
        g.setColour (textColour());
        g.drawText (data.title, heading, juce::Justification::centredLeft);
        g.setColour (data.blocked || data.expired ? warningColour() : mutedTextColour());
        g.setFont (secondaryFontSize);
        if (data.blocked || ! data.signals.empty())
            g.drawText (data.blocked ? String::fromUTF8 ("출력 차단") : data.summary(),
                        state, juce::Justification::centredRight);

        if (data.signals.empty())
        {
            area.removeFromTop (12);
            g.setColour (bodyColour());
            g.fillRoundedRectangle (area.toFloat(), 4.f);
            g.setColour (textColour());
            g.setFont (juce::FontOptions (20.f, juce::Font::bold));
            auto message = area.reduced (16, 0).withSizeKeepingCentre (std::max (1, area.getWidth() - 32), 86);
            g.drawText (data.summary(), message.removeFromTop (32), juce::Justification::centred);
            g.setColour (mutedTextColour());
            g.setFont (secondaryFontSize);
            g.drawFittedText (data.note, message, juce::Justification::centred, 3, .96f);
            return;
        }

        g.setColour (mutedTextColour());
        g.setFont (secondaryFontSize);
        g.drawFittedText (data.note, area.removeFromTop (40), juce::Justification::centredLeft, 2, .96f);
        g.setFont (captionFontSize);
        auto legend = area.removeFromTop (24);
        if (data.dynamicMask)
        {
            g.setColour (textColour());
            g.drawText (String::fromUTF8 ("동적 슬롯  ") + data.slotNames(), legend, juce::Justification::centredLeft);
        }
        else
            g.drawText (String::fromUTF8 ("입력 음량 조절 전  ·  표시 범위 −60 ~ 0 dBFS"),
                        legend, juce::Justification::centredLeft);

        juce::Graphics::ScopedSaveState clipped (g);
        g.reduceClipRegion (0, headerHeight, getWidth() - 16, std::max (0, getHeight() - headerHeight - 6));
        for (int i = 0; i < (int) data.signals.size(); ++i)
            drawSignal (g, cellBounds (i), data.signals[(size_t) i]);
    }

private:
    using Level = PlaybackInputPresentation::Level;
    static constexpr int headerHeight = 104, rowHeight = 72;
    int columns() const
    {
        const int total = (int) data.signals.size();
        const int minimum = total && data.signals.front().label.contains (" -> ") ? 132 : 88;
        const int fit = std::clamp ((getWidth() - 36) / minimum, 1, 8);
        const int lines = std::max (1, (total + fit - 1) / fit);
        return std::max (1, (total + lines - 1) / lines);
    }
    int rows() const { return ((int) data.signals.size() + columns() - 1) / columns(); }
    juce::Rectangle<int> cellBounds (int i) const
    {
        const int count = columns(), width = std::max (1, (getWidth() - 36) / count);
        return { 16 + (i % count) * width, headerHeight + (i / count) * rowHeight - (int) scroll.getCurrentRangeStart(),
                 std::max (1, width - 6), rowHeight - 6 };
    }

    static void drawSignal (juce::Graphics& g, juce::Rectangle<int> cell,
                            const PlaybackInputPresentation::Signal& signal)
    {
        using juce::String;
        const bool lit = signal.level == Level::active;
        const auto ink = lit ? inputLevelColour (signal.db) : mutedTextColour();
        g.setColour (lit ? cardColour().interpolatedWith (ink, .075f) : bodyColour());
        g.fillRoundedRectangle (cell.toFloat(), 4.f);
        cell.reduce (6, 3);
        g.setColour (textColour());
        g.setFont (juce::FontOptions (secondaryFontSize, juce::Font::bold));
        g.drawFittedText (signal.label.replace (" -> ", "\n"), cell.removeFromTop (31), juce::Justification::centred, 2, .9f);
        g.setColour (ink);
        g.setFont (captionFontSize);
        const auto readout = signal.level == Level::waiting ? String::fromUTF8 ("대기")
                           : signal.level == Level::expired ? String::fromUTF8 ("갱신 중단")
                           : signal.db <= -160.f ? String::fromUTF8 ("무음")
                           : String (signal.db, 1) + " dBFS";
        g.drawText (readout, cell.removeFromTop (20), juce::Justification::centred);
        const auto bar = cell.withHeight (5);
        g.setColour (selectionColour());
        g.fillRect (bar);
        if (lit)
        {
            g.setColour (ink);
            g.fillRect (bar.withWidth (std::max (2, juce::roundToInt (bar.getWidth() * PlaybackInputPresentation::fraction (signal.db)))));
        }
    }

    void updateTooltip()
    {
        if (hover.y >= headerHeight)
            for (int i = 0; i < (int) data.signals.size(); ++i)
                if (cellBounds (i).contains (hover))
                {
                    const auto& channel = data.signals[(size_t) i];
                    setTooltip (juce::String::fromUTF8 ("입력 슬롯 ") + juce::String (channel.slot + 1)
                        + "  /  " + channel.label + juce::String::fromUTF8 ("\n입력 음량과 공간 처리 전 신호입니다."));
                    return;
                }
        setTooltip (getDescription());
    }

    void scrollBarMoved (juce::ScrollBar*, double) override { updateTooltip(); repaint(); }
    juce::Point<int> hover { -1, -1 };
    PlaybackInputPresentation data;
    juce::ScrollBar scroll { true };
};
}
