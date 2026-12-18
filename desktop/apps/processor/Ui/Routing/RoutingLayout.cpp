#include "RoutingLayout.h"
#include "ResponsiveCardLayout.h"

namespace xtc
{
juce::Rectangle<int> RoutingLayoutCalculator::contentFrame (int width)
{
    return ui::cardFrame (juce::jmax (720, width));
}

RoutingLayout RoutingLayoutCalculator::calculate (const RoutingLayoutInput& input)
{
    RoutingLayout layout;
    const auto frame = contentFrame (input.width);
    int y = frame.getY() + 64;
    const auto card = [&] (int height)
    {
        const auto width = juce::jmin (maximumHardwareCardWidth, frame.getWidth());
        juce::Rectangle<int> result (frame.getCentreX() - width / 2, y, width, height);
        y += height + 12;
        return result;
    };
    if (input.showPresetSection)
    {
        layout.presetCardBounds = card (70 + input.presetContentHeight);
        layout.presetContentBounds = layout.presetCardBounds.reduced (18);
        layout.presetContentBounds.removeFromTop (34);
    }
    // Readiness/recovery comes first; calibration and received-input details
    // follow the daily listening controls rather than competing with them.
    const bool wide = input.width >= 1400 && input.playbackStatusHeight > 0;
    if (input.playbackStatusHeight > 0)
    {
        const int width = juce::jmin (wide ? 1500 : maximumHardwareCardWidth, frame.getWidth());
        layout.playbackStatusBounds = {frame.getCentreX() - width / 2, y, width, input.playbackStatusHeight};
        y += input.playbackStatusHeight + 12;
    }
    if (wide)
    {
        const int width = juce::jmin (1500, frame.getWidth());
        const int columnWidth = (width - 12) / 2;
        const int left = frame.getCentreX() - width / 2;
        layout.playbackSettingsBounds = {left, y, columnWidth, input.playbackSettingsHeight};
        int rightY = y;
        if (input.inputSourceVolumeHeight > 0)
        {
            layout.inputSourceVolumeBounds = {left + columnWidth + 12, rightY, columnWidth, input.inputSourceVolumeHeight};
            rightY += input.inputSourceVolumeHeight + 12;
        }
        if (input.liveInputHeight > 0)
        {
            layout.liveInputBounds = {left + columnWidth + 12, rightY, columnWidth, input.liveInputHeight};
            rightY += input.liveInputHeight + 12;
        }
        y = juce::jmax (y + input.playbackSettingsHeight + 12, rightY);
    }
    else
    {
        if (input.playbackSettingsHeight > 0)
            layout.playbackSettingsBounds = card (input.playbackSettingsHeight);
        if (input.inputSourceVolumeHeight > 0)
            layout.inputSourceVolumeBounds = card (input.inputSourceVolumeHeight);
        if(input.liveInputHeight>0)layout.liveInputBounds=card(input.liveInputHeight);
    }
    if(input.showInputMapping)layout.inputMappingToggleBounds = card (34);
    if (input.busMatrixEditorHeight > 0)
    {
        // The page scrolls; do not compress an expanded editor to a one-pixel
        // viewport when it is below the fold.
        layout.busMatrixBounds = { frame.getX(), y, frame.getWidth(), input.busMatrixEditorHeight };
        y += input.busMatrixEditorHeight + 12;
    }
    // Physical outputs are owned by Room Correction, never by Playback.
    layout.contentHeight = y + ui::cardPageMargin;
    return layout;
}
} // namespace xtc
