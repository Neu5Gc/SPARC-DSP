#pragma once

#include "JuceIncludes.h"
#include "PlatformText.h"
#include "ResponsePlotFrame.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <vector>

namespace xtc::analysis_ui
{
// Display-only coordinates. Frequency is stored in decades so a wheel anchor
// stays at the same screen position; time and amplitude remain linear.
class PlotNavigation final : public juce::Component
{
public:
    explicit PlotNavigation (bool logarithmicX = true, double minimumYSpan = 3.0)
        : logarithmic (logarithmicX), minYSpan (minimumYSpan)
    {
        const std::array<juce::String, 6> names { juce::String::fromUTF8 ("초기화"), juce::String::fromUTF8 ("Y 자동"), "X -", "X +", "Y -", "Y +" };
        for (size_t i = 0; i < buttons.size(); ++i)
        {
            auto& button = buttons[i];
            addAndMakeVisible (button);
            button.setButtonText (names[i]);
            button.setComponentID ("analysis.navigation." + juce::String ((int) i));
            ui::styleSecondaryButton (button);
            button.setTooltip (ui::platformText ("Ctrl + 휠: 가로 확대. Shift + 휠: 세로 확대. 축 위에서는 휠만 돌려도 됩니다. 끌기: 이동. 두 번 누르기: 처음 축으로 초기화.",
                                                 "Command + 휠: 가로 확대. Shift + 휠: 세로 확대. 축 위에서는 휠만 돌려도 됩니다. 끌기: 이동. 두 번 누르기: 처음 축으로 초기화."));
            button.onClick = [this, i]
            {
                if (i == 0) resetToDefaults();
                else if (i == 1) { manualY = false; changed(); }
                else zoom (i < 4, (i == 2 || i == 4) ? 1.5 : 1.0 / 1.5, 0.5);
            };
        }
    }

    void setDefaults (juce::Range<double> x, juce::Range<double> y)
    {
        if (x.getLength() > 0.0 && std::isfinite (x.getStart()) && std::isfinite (x.getEnd())
            && (! logarithmic || x.getStart() > 0.0))
            defaultX = { encode (x.getStart()), encode (x.getEnd()) };
        if (y.getLength() > 0.0 && std::isfinite (y.getStart()) && std::isfinite (y.getEnd())) defaultY = y;
        if (manualX) viewX = bounded (viewX, defaultX);
    }
    juce::Range<double> xRange() const { const auto r = xCoordinates(); return { decode (r.getStart()), decode (r.getEnd()) }; }
    juce::Range<double> yRange() const { return manualY ? viewY : defaultY; }
    double xFraction (double x) const { const auto r = xCoordinates(); return (encode (x) - r.getStart()) / r.getLength(); }
    std::vector<double> frequencyTicks() const { return ui::responseFrequencyTicks (xRange()); }
    void reset() { manualX = manualY = false; changed(); }
    // What the user asks for: lets the owner drop its own fitted defaults first.
    void resetToDefaults() { if (onReset) onReset(); reset(); }
    // Every plot has the same buttons, so a screen reader needs the plot name in front.
    void setPlotName (const juce::String& name)
    { for (auto& button : buttons) button.setTitle (name + juce::String::fromUTF8 (" · ") + button.getButtonText()); }
    void zoom (bool xAxis, double factor, double anchor)
    {
        if (! std::isfinite (factor) || factor <= 0.0 || ! std::isfinite (anchor)) return;
        const auto r = xAxis ? xCoordinates() : yRange();
        anchor = std::clamp (anchor, 0.0, 1.0);
        const auto span = std::clamp (r.getLength() * factor,
            xAxis ? std::min (defaultX.getLength(), logarithmic ? 0.02 : defaultX.getLength() / 4096.0) : minYSpan,
            xAxis ? defaultX.getLength() : std::max (minYSpan, defaultY.getLength() * 100.0));
        const auto at = r.getStart() + anchor * r.getLength();
        const juce::Range<double> next { at - anchor * span, at + (1.0 - anchor) * span };
        if (xAxis) { viewX = bounded (next, defaultX); manualX = true; }
        else { viewY = next; manualY = true; }
        changed();
    }
    bool wheel (const juce::MouseEvent& event, const juce::MouseWheelDetails& wheel,
                juce::Rectangle<int> plot)
    {
        // macOS turns Shift + a mouse wheel step into a horizontal one.
        const auto delta = wheel.deltaY == 0.0f && event.mods.isShiftDown() ? wheel.deltaX : wheel.deltaY;
        if (plot.getWidth() <= 0 || plot.getHeight() <= 0 || delta == 0.0f) return false;
        const auto p = event.getPosition();
        const auto leftAxis = juce::Rectangle<int> (plot.getX() - 56, plot.getY(), 56, plot.getHeight());
        const auto bottomAxis = juce::Rectangle<int> (plot.getX(), plot.getBottom(), plot.getWidth(), 28);
        if (! plot.contains (p) && ! leftAxis.contains (p) && ! bottomAxis.contains (p)) return false;
        // A plain wheel over the curves belongs to the scrolling page.
        if (plot.contains (p) && ! event.mods.isShiftDown() && ! event.mods.isCommandDown()) return false;
        const bool xAxis = ! event.mods.isShiftDown() && ! leftAxis.contains (p);
        const auto anchor = xAxis ? (double) (p.x - plot.getX()) / plot.getWidth()
                                  : (double) (plot.getBottom() - p.y) / plot.getHeight();
        zoom (xAxis, std::exp (-std::clamp ((double) delta, -2.0, 2.0) * 0.8), anchor);
        return true;
    }
    void beginDrag (const juce::MouseEvent& event, juce::Rectangle<int> plot)
    { dragging = plot.contains (event.getPosition()); dragX = xCoordinates(); dragY = yRange(); }
    void drag (const juce::MouseEvent& event, juce::Rectangle<int> plot)
    {
        if (! dragging || plot.getWidth() <= 0 || plot.getHeight() <= 0) return;
        const auto dx = -event.getDistanceFromDragStartX() * dragX.getLength() / plot.getWidth();
        const auto dy = event.getDistanceFromDragStartY() * dragY.getLength() / plot.getHeight();
        viewX = bounded (dragX + dx, defaultX); viewY = dragY + dy;
        manualX = manualY = true; changed();
    }
    void resized() override
    {
        auto area = getLocalBounds();
        const auto width = std::max (1, std::min (68, area.getWidth() / 6));
        for (auto& button : buttons) button.setBounds (area.removeFromLeft (width).reduced (2, 1));
    }
    std::function<void()> onChange, onReset;

private:
    static juce::Range<double> bounded (juce::Range<double> r, juce::Range<double> limits)
    {
        if (r.getLength() >= limits.getLength()) return limits;
        const auto start = std::clamp (r.getStart(), limits.getStart(), limits.getEnd() - r.getLength());
        return { start, start + r.getLength() };
    }
    double encode (double x) const { return logarithmic ? std::log10 (std::max (x, 1.0e-12)) : x; }
    double decode (double x) const { return logarithmic ? std::pow (10.0, x) : x; }
    juce::Range<double> xCoordinates() const { return manualX ? viewX : defaultX; }
    void changed() { if (onChange) onChange(); }
    bool logarithmic, manualX = false, manualY = false, dragging = false;
    double minYSpan;
    juce::Range<double> defaultX { 1.3010299956639812, 4.301029995663981 }, defaultY { -60.0, 12.0 };
    juce::Range<double> viewX, viewY, dragX, dragY;
    std::array<juce::TextButton, 6> buttons;
};
}
