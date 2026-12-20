// SPDX-License-Identifier: AGPL-3.0-only
#pragma once

#include "InputSignal.h"
#include "UiTheme.h"

namespace xtc::ui
{
inline juce::Colour inputLevelColour (float db)
{
    if (db >= 0.0f) return dangerColour();
    if (db >= -3.0f) return warningColour();
    return juce::Colour (0xff12675c);
}

// Reserve enough width for the gain value editors at 860px as well as the
// headphone/TR combinations. No layout decision depends on changing levels.
struct InputDockLayout
{
    int stripWidth, columns, rows;

    static InputDockLayout forWidth (int width, int gains)
    {
        const int available = std::max (1, width - 24 - (width < 1180 ? 158 : 180) - 12);
        const int ideal = gains == 1 ? available / 2 : available - gains * 224;
        const int meter = std::min (available / 2, std::clamp (ideal, 244, 520));
        const int columns = std::clamp ((available - meter) / 204, 1, gains);
        return { meter, columns, (gains + columns - 1) / columns };
    }
};

// No separate timer. Visibility, refresh and failure reporting belong to the dock.
class InputMeterStrip final : public juce::Component, public juce::SettableTooltipClient
{
public:
    InputMeterStrip()
    {
        setComponentID ("workbench.inputMeter");
        setTitle (juce::String::fromUTF8 ("입력 채널"));
        setAccessible (true);
    }

    void showInput (PlaybackInputPresentation next)
    {
        if (data == next) return;
        data = std::move (next);
        const auto text = data.description();
        setDescription (text);
        setTooltip (text + juce::String::fromUTF8 ("\n신호 수는 입력 음량 조절 전 −60 dBFS 이상인 미터 기준입니다."));
        repaint();
    }

    void paint (juce::Graphics& g) override
    {
        using juce::String;
        auto area = getLocalBounds();
        if (area.isEmpty()) return;
        g.setColour (bodyColour());
        g.fillRoundedRectangle (area.toFloat(), 4.f);
        area.reduce (8, 2);
        const int count = (int) data.signals.size();
        const bool stacked = count > 8 && area.getWidth() < count * 27;
        auto heading = stacked ? area.removeFromLeft (80) : area.removeFromTop (22);
        const auto state = data.blocked ? String::fromUTF8 ("출력 차단") : data.summary();
        const auto tag = stacked ? heading.removeFromBottom (18)
                                 : heading.removeFromRight (std::min (heading.getWidth() / 2, 122));
        auto label = data.source;
        g.setColour (textColour());
        if (data.dynamicMask)
        {
            const auto slots = String::fromUTF8 ("동적 슬롯 ") + String (std::popcount (data.dynamicMask));
            if (stacked)
            {
                g.setFont (captionFontSize);
                g.drawText (slots, heading.removeFromBottom (15), juce::Justification::centredLeft);
            }
            else label += String::fromUTF8 (" · ") + slots;
        }
        if (heading.getWidth() > 265 && ! label.endsWith (String::fromUTF8 ("입력")))
            label = String::fromUTF8 ("입력  ·  ") + label;
        g.setFont (juce::FontOptions (stacked ? captionFontSize : secondaryFontSize, juce::Font::bold));
        g.drawText (label, heading, juce::Justification::centredLeft);
        g.setColour (data.blocked || data.expired ? warningColour() : mutedTextColour());
        g.setFont (stacked ? captionFontSize : secondaryFontSize);
        g.drawFittedText (state, tag, stacked ? juce::Justification::centredLeft : juce::Justification::centredRight, 1, 0.9f);

        if (count == 0)
        {
            g.setFont (captionFontSize);
            g.drawText (data.note, area, juce::Justification::centredLeft);
            return;
        }

        const int columns = stacked ? (count + 1) / 2 : count;
        for (int i = 0; i < count; ++i)
        {
            const auto& channel = data.signals[(size_t) i];
            const int col = i % columns;
            const int left = area.getWidth() * col / columns, right = area.getWidth() * (col + 1) / columns;
            auto cell = area.withTrimmedLeft (left).withWidth (right - left).reduced (1, 0);
            cell.translate (0, i / columns * 24);
            const bool active = channel.level == PlaybackInputPresentation::Level::active;
            const auto ink = active ? inputLevelColour (channel.db) : mutedTextColour();
            g.setColour (ink);
            g.setFont (juce::FontOptions (captionFontSize, active ? juce::Font::bold : juce::Font::plain));
            g.drawFittedText (channel.label, cell.removeFromTop (17), juce::Justification::centred, 1, 0.72f);
            cell = cell.withHeight (4);
            g.setColour (selectionColour());
            g.fillRect (cell);
            if (active)
            {
                g.setColour (ink);
                g.fillRect (cell.withWidth (std::max (2, juce::roundToInt (cell.getWidth() * data.fraction (channel.db)))));
            }
        }
    }

private:
    PlaybackInputPresentation data;
};
}
