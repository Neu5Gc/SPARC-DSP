#include "MeasurementPageLayout.h"

namespace xtc::measurement_ui
{
bool MeasurementPageLayout::usesSideBySideLayout (int totalWidth, int gap) noexcept
{
    return totalWidth >= minimumWorkspaceWidth + minimumSidebarWidth + juce::jmax (0, gap);
}

int MeasurementPageLayout::sidebarWidthFor (int totalWidth,
                                             int gap,
                                             int preferredSidebarWidth) noexcept
{
    gap = juce::jmax (0, gap);
    if (! usesSideBySideLayout (totalWidth, gap))
        return juce::jmax (0, totalWidth);

    const auto maximumWidth = totalWidth - minimumWorkspaceWidth - gap;
    return juce::jlimit (minimumSidebarWidth, 420,
                         juce::jmin (preferredSidebarWidth, maximumWidth));
}

bool MeasurementPageLayout::canFitEqualColumns (int totalWidth,
                                                 int columnCount,
                                                 int minimumColumnWidth,
                                                 int gap) noexcept
{
    if (columnCount <= 0 || minimumColumnWidth <= 0)
        return false;
    return totalWidth >= columnCount * minimumColumnWidth
                      + (columnCount - 1) * juce::jmax (0, gap);
}

MeasurementPageLayout MeasurementPageLayout::calculate (juce::Rectangle<int> bounds,
                                                         int workspacePreferredHeight,
                                                         int sidebarPreferredHeight,
                                                         int gap,
                                                         int preferredSidebarWidth) noexcept
{
    MeasurementPageLayout result;
    gap = juce::jmax (0, gap);
    preferredSidebarWidth = juce::jlimit (minimumSidebarWidth, 420, preferredSidebarWidth);

    if (usesSideBySideLayout (bounds.getWidth(), gap))
    {
        const auto sidebarWidth = sidebarWidthFor (bounds.getWidth(), gap, preferredSidebarWidth);
        result.workspace = bounds.removeFromLeft (juce::jmax (0, bounds.getWidth() - sidebarWidth - gap));
        bounds.removeFromLeft (gap);
        result.sidebar = bounds;
        return result;
    }

    result.isStacked = true;
    result.workspace = bounds.removeFromTop (juce::jmax (0, workspacePreferredHeight));
    bounds.removeFromTop (gap);
    result.sidebar = bounds.removeFromTop (juce::jmax (0, sidebarPreferredHeight));
    return result;
}

MeasurementActionPairLayout MeasurementActionPairLayout::calculate(juce::Rectangle<int> bounds) noexcept
{
    MeasurementActionPairLayout result;
    if(bounds.getWidth()<minimumInlineWidth)
    {result.primary=bounds.removeFromTop(actionHeight);bounds.removeFromTop(gap);result.secondary=bounds.removeFromTop(actionHeight);}
    else
    {result.primary=bounds.removeFromLeft(juce::jmax(0,(bounds.getWidth()-gap)/2));bounds.removeFromLeft(gap);result.secondary=bounds.withHeight(actionHeight);}
    return result;
}

MeasurementResultsControlsLayout MeasurementResultsControlsLayout::calculate (int width) noexcept
{
    MeasurementResultsControlsLayout result;
    width = juce::jmax (0, width);
    auto area = juce::Rectangle<int> (0, 0, width, preferredHeightFor (width));
    const auto labelWidth = juce::jmin (128, width / 3);
    const auto labelledRow = [&area, labelWidth] (int height, juce::Rectangle<int>& label)
    {
        auto row = area.removeFromTop (height);
        label = row.removeFromLeft (labelWidth);
        row.removeFromLeft (juce::jmin (12, row.getWidth()));
        return row;
    };
    result.showPaths = labelledRow (32, result.showLabel);
    area.removeFromTop (10);
    result.exportPaths = labelledRow (32, result.exportLabel);
    area.removeFromTop (10);
    if (width >= inlineActionMinimumWidth)
    {
        auto row = labelledRow (36, result.formatLabel);
        result.exportAction = row.removeFromRight (128);
        row.removeFromRight (16);
        result.format = row;
    }
    else
    {
        result.format = labelledRow (32, result.formatLabel);
        area.removeFromTop (10);
        result.exportAction = area.removeFromTop (36);
    }
    area.removeFromTop (8);
    result.status = area.removeFromTop (40);
    return result;
}

int BinauralMeasurementCardLayout::topCardWidthFor (int workspaceWidth,
                                                     int gap,
                                                     int minimumCardWidth) noexcept
{
    juce::ignoreUnused (gap, minimumCardWidth);
    return juce::jmax (0, workspaceWidth);
}

bool BinauralMeasurementCardLayout::usesCompactLayout (int cardWidth) noexcept
{
    return cardWidth < compactCardWidth;
}

int BinauralMeasurementCardLayout::captureCardHeightFor (
    int workspaceWidth,
    int gap,
    int minimumCardWidth) noexcept
{
    return usesCompactLayout (
               topCardWidthFor (workspaceWidth, gap, minimumCardWidth))
        ? compactCaptureCardHeight
        : regularCaptureCardHeight;
}

int BinauralMeasurementCardLayout::resultsCardHeightFor (
    int workspaceWidth,
    int gap,
    int minimumCardWidth) noexcept
{
    const auto innerWidth = juce::jmax (
        0, topCardWidthFor (workspaceWidth, gap, minimumCardWidth) - 2 * resultsCardInset);
    return minimumResultsCardHeightForVisibleCorrectionStatus()
         - MeasurementResultsControlsLayout::regularHeight
         + MeasurementResultsControlsLayout::preferredHeightFor (innerWidth);
}

int MeasurementWorkspaceLayout::preferredHeight (int totalWidth,
                                                   int captureCardHeight,
                                                   int stackedResultsCardHeight,
                                                   int liveMonitorHeight,
                                                   int previewCardHeight,
                                                   int gap,
                                                   int minimumCardWidth) noexcept
{
    juce::ignoreUnused (totalWidth, minimumCardWidth);
    gap = juce::jmax (0, gap);
    return juce::jmax (0, captureCardHeight) + gap
         + juce::jmax (0, liveMonitorHeight) + gap
         + juce::jmax (0, previewCardHeight) + gap
         + juce::jmax (0, stackedResultsCardHeight);
}

MeasurementWorkspaceLayout MeasurementWorkspaceLayout::calculate (
    juce::Rectangle<int> bounds,
    int captureCardHeight,
    int stackedResultsCardHeight,
    int liveMonitorHeight,
    int gap,
    int minimumCardWidth) noexcept
{
    juce::ignoreUnused (minimumCardWidth);
    MeasurementWorkspaceLayout result;
    gap = juce::jmax (0, gap);
    const auto removeTop = [&bounds] (int requested)
    {
        return bounds.removeFromTop (juce::jlimit (0, bounds.getHeight(), requested));
    };
    const auto removeGap = [&bounds, gap]
    {
        bounds.removeFromTop (juce::jmin (gap, bounds.getHeight()));
    };

    result.captureCard = removeTop (juce::jmax (0, captureCardHeight));
    removeGap();
    result.liveMonitor = removeTop (juce::jmax (0, liveMonitorHeight));
    removeGap();
    // Reserve the final handoff at the bottom. Give all remaining height to
    // the central inspection plot instead of shrinking it beside export tools.
    const auto resultsHeight = juce::jlimit (0, bounds.getHeight(), stackedResultsCardHeight);
    result.resultsCard = bounds.removeFromBottom (resultsHeight);
    bounds.removeFromBottom (juce::jmin (gap, bounds.getHeight()));
    result.previewCard = bounds;
    return result;
}
} // namespace xtc::measurement_ui
