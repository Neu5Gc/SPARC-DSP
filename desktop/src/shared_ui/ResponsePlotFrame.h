#pragma once

#include "UiTheme.h"
#include "Brir/BrirPreviewPlotUtils.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

namespace xtc::ui
{
struct ValueTicks
{
    std::array<double, 16> values {};
    int count = 0;
    int decimalPlaces = 0;
};

inline ValueTicks ticksWithStep (juce::Range<double> range, double step)
{
    ValueTicks ticks;
    if (! std::isfinite (step) || step <= 0.0)
        return ticks;
    ticks.decimalPlaces = std::clamp ((int) std::ceil (-std::log10 (step)), 0, 6);
    const auto first = std::ceil (range.getStart() / step - 1.0e-9) * step;
    for (int index = 0; index < (int) ticks.values.size(); ++index)
    {
        const auto value = first + (double) index * step;
        if (! std::isfinite (value) || value > range.getEnd() + step * 1.0e-9)
            break;
        ticks.values[(size_t) ticks.count++] = std::abs (value) < step * 1.0e-9 ? 0.0 : value;
    }
    return ticks;
}

inline ValueTicks valueTicksFor (juce::Range<double> range, int pixelHeight)
{
    ValueTicks ticks;
    const auto span = range.getLength();
    if (! std::isfinite (range.getStart()) || ! std::isfinite (range.getEnd())
        || ! std::isfinite (span) || span <= 0.0)
        return ticks;

    const auto intervals = std::clamp (pixelHeight / 26, 2, 12);
    const auto roughStep = span / (double) intervals;
    const auto decade = std::pow (10.0, std::floor (std::log10 (roughStep)));
    if (! std::isfinite (decade) || decade <= 0.0)
        return ticks;
    double step = decade * 10.0;
    for (const auto multiplier : { 1.0, 2.0, 3.0, 6.0, 10.0 })
        if (decade * multiplier >= roughStep)
        {
            step = decade * multiplier;
            break;
        }

    return ticksWithStep (range, step);
}

inline std::vector<double> responseFrequencyTicks (juce::Range<double> range, bool keepDecadeTicks = false)
{
    std::vector<double> ticks;
    if (! std::isfinite (range.getStart()) || ! std::isfinite (range.getEnd())
        || range.getStart() <= 0 || range.getLength() <= 0)
        return ticks;

    const int firstDecade = (int) std::floor (std::log10 (range.getStart()));
    const int lastDecade = (int) std::ceil (std::log10 (range.getEnd()));
    for (int decade = firstDecade; decade <= lastDecade; ++decade)
        for (double multiplier : { 1., 2., 5. })
        {
            const double frequency = multiplier * std::pow (10., decade);
            // A range decoded from log10 can end one rounding step beside its tick.
            if (frequency >= range.getStart() * (1.0 - 1.0e-9) && frequency <= range.getEnd() * (1.0 + 1.0e-9))
                ticks.push_back (frequency);
        }
    if (keepDecadeTicks || ticks.size() >= 3)
        return ticks;

    // A low correction band or a deep zoom may contain no normal decade ticks.
    ticks.clear();
    const double first = std::log (range.getStart()), last = std::log (range.getEnd());
    for (int i = 0; i <= 4; ++i)
        ticks.push_back (i == 4 ? range.getEnd() : std::exp (first + (last - first) * i / 4));
    return ticks;
}

class ResponsePlotFrame
{
public:
    enum class XScale { frequency, linear };
    enum class TickPolicy { analysis, measurement125 };

    // Coordinate mapping is intentionally unclamped. The caller clips the
    // actual traces, preserving crossings at the edge of a zoomed view.
    float x (double value) const noexcept
    {
        const double position = scale == XScale::frequency ? std::log (value) : value;
        return area.getX() + float ((position - xOrigin) / xSpan) * area.getWidth();
    }

    float y (double value) const noexcept
    {
        return area.getBottom() - float ((value - vertical.getStart()) / vertical.getLength()) * area.getHeight();
    }

    juce::Rectangle<float> bounds() const noexcept { return area; }

    void set (juce::Rectangle<float> plotArea, juce::Range<double> horizontal,
              juce::Range<double> verticalRange, XScale axisScale,
              TickPolicy policy = TickPolicy::analysis)
    {
        area = plotArea;
        scale = axisScale;
        vertical = verticalRange;
        horizontalTicks.clear();
        verticalTicks.clear();
        referenceLabel.clear();
        if (area.isEmpty() || horizontal.getLength() <= 0 || vertical.getLength() <= 0
            || ! std::isfinite (horizontal.getStart()) || ! std::isfinite (horizontal.getEnd())
            || ! std::isfinite (vertical.getStart()) || ! std::isfinite (vertical.getEnd())
            || (scale == XScale::frequency && horizontal.getStart() <= 0))
        {
            area = {};
            return;
        }

        xOrigin = scale == XScale::frequency ? std::log (horizontal.getStart()) : horizontal.getStart();
        xSpan = (scale == XScale::frequency ? std::log (horizontal.getEnd()) : horizontal.getEnd()) - xOrigin;
        if (xSpan <= 0 || ! std::isfinite (xSpan)) { area = {}; return; }

        const juce::Font font { juce::FontOptions (captionFontSize) };
        float lastLabelEnd = area.getX() - 4;
        auto addX = [&] (double value, juce::String label)
        {
            const auto pixel = x (value);
            const int width = juce::roundToInt (std::ceil (font.getStringWidthFloat (label))) + 4;
            auto labelX = std::clamp (pixel - width / 2.f, area.getX(), std::max (area.getX(), area.getRight() - width));
            juce::Rectangle<int> labelBounds;
            if (labelX >= lastLabelEnd + 4 && width <= area.getWidth())
            {
                labelBounds = { juce::roundToInt (labelX), juce::roundToInt (area.getBottom()) + 2, width, 18 };
                lastLabelEnd = labelX + width;
            }
            horizontalTicks.push_back ({ pixel, std::move (label), labelBounds, scale == XScale::linear && value == 0 });
        };
        if (scale == XScale::frequency)
        {
            for (const auto f : responseFrequencyTicks (horizontal, policy == TickPolicy::measurement125))
                addX (f, f >= 1000 ? juce::String::formatted ("%.5gk", f / 1000) : juce::String::formatted ("%.5g", f));
        }
        else
        {
            const auto ticks = policy == TickPolicy::measurement125
                ? ticksWithStep (horizontal, xtc::chooseLinear125Step (horizontal.getLength() / 6.))
                : valueTicksFor (horizontal, juce::roundToInt (area.getWidth() * 0.42f));
            for (int i = 0; i < ticks.count; ++i)
                addX (ticks.values[(size_t) i], formatValue (ticks.values[(size_t) i], ticks));
        }
        const auto ticks = policy == TickPolicy::measurement125
            ? ticksWithStep (vertical, xtc::chooseLinear125Step (vertical.getLength() /
                  std::clamp (area.getHeight() / 64., 2., 12.)))
            : valueTicksFor (vertical, juce::roundToInt (area.getHeight()));
        // Show small offsets from a named reference when absolute tick labels
        // would be wider than the value gutter at high magnification.
        const double reference = ticks.count > 1 && std::abs (ticks.values[0]) > 1.e4 * vertical.getLength()
            ? ticks.values[0] : 0.;
        if (reference != 0.)
            referenceLabel = juce::String::fromUTF8 ("기준 ") + juce::String::formatted ("%.15g", reference);
        for (int i = 0; i < ticks.count; ++i)
        {
            const double value = ticks.values[(size_t) i];
            const auto pixel = y (value);
            verticalTicks.push_back ({ pixel, formatValue (value - reference, ticks),
                { juce::roundToInt (area.getX()) - 55, juce::roundToInt (pixel) - 9, 49, 18 }, value == 0 });
        }
    }

    void drawGrid (juce::Graphics& g) const
    {
        if (area.isEmpty()) return;
        g.setColour (cardColour());
        g.fillRect (area);
        for (const auto& tick : horizontalTicks)
        {
            g.setColour (juce::Colour (tick.zero ? 0xff858b94 : 0xffd8dce1));
            g.drawLine (tick.pixel, area.getY(), tick.pixel, area.getBottom(), tick.zero ? 1.3f : 1.f);
        }
        for (const auto& tick : verticalTicks)
        {
            g.setColour (juce::Colour (tick.zero ? 0xff858b94 : 0xffd8dce1));
            g.drawLine (area.getX(), tick.pixel, area.getRight(), tick.pixel, tick.zero ? 1.3f : 1.f);
        }
    }

    void drawLabels (juce::Graphics& g) const
    {
        if (area.isEmpty()) return;
        g.setColour (borderColour());
        g.drawRect (area, 1.f);
        g.setColour (textColour());
        g.setFont (juce::FontOptions (captionFontSize));
        for (const auto& tick : horizontalTicks)
            if (! tick.labelBounds.isEmpty())
                drawText (g, tick.label, tick.labelBounds, juce::Justification::centred, false);
        for (const auto& tick : verticalTicks)
            drawFittedText (g, tick.label, tick.labelBounds, juce::Justification::centredRight, 1);
        if (referenceLabel.isNotEmpty())
        {
            const auto label = area.toNearestInt().reduced (3).removeFromTop (18);
            drawText (g, referenceLabel, label, juce::Justification::centredRight, false);
        }
    }

    static juce::String formatValue (double value, const ValueTicks& ticks)
    {
        if ((value != 0 && std::abs (value) < 1.e-5) || std::abs (value) >= 1.e6
            || (ticks.count >= 2 && std::abs (ticks.values[1] - ticks.values[0]) < 1.e-6))
        {
            const double step = ticks.count >= 2 ? std::abs (ticks.values[1] - ticks.values[0]) : 0.;
            const int digits = step > 0 && value != 0
                ? std::clamp ((int) std::ceil (std::log10 (std::abs (value)) - std::log10 (step)) + 1, 2, 16) : 5;
            return juce::String::formatted ("%.*g", digits, value);
        }
        return juce::String (value, ticks.decimalPlaces);
    }

private:
    struct Tick { float pixel; juce::String label; juce::Rectangle<int> labelBounds; bool zero; };
    juce::Rectangle<float> area;
    juce::Range<double> vertical { 0., 1. };
    XScale scale = XScale::linear;
    double xOrigin = 0, xSpan = 1;
    std::vector<Tick> horizontalTicks, verticalTicks;
    juce::String referenceLabel;
};
}
