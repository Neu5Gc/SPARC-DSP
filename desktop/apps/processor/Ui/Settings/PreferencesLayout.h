#pragma once

#include "JuceIncludes.h"

namespace xtc::preferences_layout
{
struct OptionsColumns
{
    juce::Rectangle<int> output;
    juce::Rectangle<int> source;
};

inline bool usesSideBySideColumns (int width) noexcept { return width >= 900; }

inline OptionsColumns calculateOptionsColumns (juce::Rectangle<int> area) noexcept
{
    // The source card follows the output card vertically at narrow widths.
    // Its final y position is supplied by the owner after measuring outputs.
    if (! usesSideBySideColumns (area.getWidth()))
        return { area, area };
    constexpr int columnGap = 18;
    const auto sourceWidth = juce::jmin (
        area.getWidth(), juce::jlimit (390, 520, area.getWidth() / 3));
    auto source = area.removeFromRight (sourceWidth);
    area.removeFromRight (juce::jmin (columnGap, area.getWidth()));
    return { area, source };
}
} // namespace xtc::preferences_layout
