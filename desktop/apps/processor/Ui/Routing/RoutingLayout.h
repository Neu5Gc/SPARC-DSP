#pragma once

#include "JuceIncludes.h"

#include <vector>

namespace xtc
{
struct RoutingLayoutInput
{
    bool showPresetSection = true;
    bool showInputMapping = true;
    int liveInputHeight = 0;
    int playbackStatusHeight = 0;
    int width = 0;
    // Visible viewport height, independent of the scrolling page height.
    // Zero retains the preferred-height layout for standalone callers.
    int availableHeight = 0;
    int presetContentHeight = 0;
    int busMatrixEditorHeight = 0;
    int inputSourceVolumeHeight = 0;
    int playbackSettingsHeight = 0;
    std::vector<int> outputPanelHeights;
};

struct RoutingSectionLayout
{
    juce::Rectangle<int> bounds;
    juce::Rectangle<int> toolbarBounds;
    std::vector<juce::Rectangle<int>> panelBounds;
};

struct RoutingLayout
{
    int contentHeight = 0;
    juce::Rectangle<int> presetCardBounds;
    juce::Rectangle<int> presetContentBounds;
    juce::Rectangle<int> busMatrixBounds;
    juce::Rectangle<int> inputSourceVolumeBounds;
    juce::Rectangle<int> liveInputBounds;
    juce::Rectangle<int> playbackStatusBounds;
    juce::Rectangle<int> playbackSettingsBounds;
    juce::Rectangle<int> inputMappingToggleBounds;
    RoutingSectionLayout outputSection;
};

class RoutingLayoutCalculator final
{
public:
    // Shared by measurement of child preferred heights and final placement.
    // The legacy 720px minimum remains the logical page-width contract.
    static juce::Rectangle<int> contentFrame (int width);
    static constexpr int maximumHardwareCardWidth = 996;
    static RoutingLayout calculate (const RoutingLayoutInput&);
};
} // namespace xtc
