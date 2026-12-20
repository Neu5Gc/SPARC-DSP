#pragma once

#include "JuceIncludes.h"

namespace xtc::measurement_ui
{
/** Pure geometry for measurement pages.  Call from a parent Component::resized(). */
struct MeasurementPageLayout
{
    static constexpr int minimumWorkspaceWidth = 900;
    static constexpr int minimumSidebarWidth = 300;

    juce::Rectangle<int> workspace;
    juce::Rectangle<int> sidebar;
    bool isStacked = false;

    static bool usesSideBySideLayout (int totalWidth, int gap = 16) noexcept;
    static int sidebarWidthFor (int totalWidth,
                                int gap = 16,
                                int preferredSidebarWidth = 320) noexcept;
    static bool canFitEqualColumns (int totalWidth,
                                    int columnCount,
                                    int minimumColumnWidth,
                                    int gap = 16) noexcept;

    static MeasurementPageLayout calculate (juce::Rectangle<int> bounds,
                                            int workspacePreferredHeight,
                                            int sidebarPreferredHeight,
                                            int gap = 16,
                                            int preferredSidebarWidth = 320) noexcept;
};

/** Shared primary-first action order. Narrow cards stack full-width buttons. */
struct MeasurementActionPairLayout
{
    static constexpr int actionHeight=36, gap=8, minimumInlineWidth=360;
    juce::Rectangle<int> primary,secondary;
    static constexpr int preferredHeight(int width) noexcept{return width<minimumInlineWidth?2*actionHeight+gap:actionHeight;}
    static MeasurementActionPairLayout calculate(juce::Rectangle<int> bounds) noexcept;
};

/** Shared selection, format and export-action geometry. */
struct MeasurementResultsControlsLayout
{
    static constexpr int inlineActionMinimumWidth = 560;
    static constexpr int regularHeight = 168;
    static constexpr int stackedHeight = 210;

    juce::Rectangle<int> showLabel, showPaths;
    juce::Rectangle<int> exportLabel, exportPaths;
    juce::Rectangle<int> formatLabel, format;
    juce::Rectangle<int> exportAction, status;

    static constexpr int preferredHeightFor (int width) noexcept
    {
        return width >= inlineActionMinimumWidth ? regularHeight : stackedHeight;
    }

    static MeasurementResultsControlsLayout calculate (int width) noexcept;
};

/** Pure responsive policy for the Binaural Capture and Results cards. */
struct BinauralMeasurementCardLayout
{
    static constexpr int compactCardWidth = 760;
    static constexpr int regularCaptureCardHeight = 474;
    static constexpr int compactCaptureCardHeight = 518;
    static constexpr int regularResultsCardHeight = 408;
    static constexpr int compactResultsCardHeight = 450;
    // The Binaural Results card keeps the same 18 px inset used by the Room
    // Correction counterpart. These values reserve room for the visible
    // correction state and the shared export controls, including its action.
    static constexpr int resultsCardInset = 18;
    static constexpr int resultsTitleHeight = 28;
    static constexpr int resultsTitleGap = 8;
    static constexpr int resultsToCorrectionGap = 16;
    static constexpr int correctionTitleHeight = 26;
    static constexpr int correctionTitleGap = 6;
    static constexpr int correctionActionsHeight = 34;
    static constexpr int correctionStatusGap = 10;
    static constexpr int correctionStatusHeight = 76;

    static constexpr int minimumResultsCardHeightForVisibleCorrectionStatus() noexcept
    {
        return resultsCardInset * 2
             + resultsTitleHeight + resultsTitleGap
             + MeasurementResultsControlsLayout::regularHeight
             + resultsToCorrectionGap + correctionTitleHeight + correctionTitleGap
             + correctionActionsHeight + correctionStatusGap + correctionStatusHeight;
    }

    static int topCardWidthFor (int workspaceWidth,
                                int gap = 16,
                                int minimumCardWidth = 600) noexcept;
    static bool usesCompactLayout (int cardWidth) noexcept;
    static int captureCardHeightFor (int workspaceWidth,
                                     int gap = 16,
                                     int minimumCardWidth = 600) noexcept;
    static int resultsCardHeightFor (int workspaceWidth,
                                     int gap = 16,
                                     int minimumCardWidth = 600) noexcept;
};

/** Shared capture -> live signal -> preview -> final result handoff geometry. */
struct MeasurementWorkspaceLayout
{
    static constexpr int preferredLiveMonitorHeight = 300;
    juce::Rectangle<int> captureCard;
    juce::Rectangle<int> resultsCard;
    juce::Rectangle<int> liveMonitor;
    juce::Rectangle<int> previewCard;
    bool topCardsSideBySide = false;

    static int preferredHeight (int totalWidth,
                                int captureCardHeight,
                                int stackedResultsCardHeight,
                                int liveMonitorHeight,
                                int previewCardHeight,
                                int gap = 16,
                                int minimumCardWidth = 600) noexcept;

    static MeasurementWorkspaceLayout calculate (juce::Rectangle<int> bounds,
                                                   int captureCardHeight,
                                                   int stackedResultsCardHeight,
                                                   int liveMonitorHeight,
                                                   int gap = 16,
                                                   int minimumCardWidth = 600) noexcept;
};

/** Shared responsive header policy for RC and Binaural Arrival / Preview cards. */
struct MeasurementPreviewHeaderLayout
{
    static constexpr int compactBreakpoint = 720;
    static constexpr int singleRowBreakpoint = 1060;

    static constexpr bool usesSeparateControlsRow (int width) noexcept
    {
        return width < compactBreakpoint;
    }

    static constexpr bool usesSeparateContextRow (int width) noexcept
    {
        return width < singleRowBreakpoint;
    }

    static constexpr int heightFor (int width) noexcept
    {
        return usesSeparateControlsRow (width) ? 106
             : usesSeparateContextRow (width) ? 68
                                               : 30;
    }
};
} // namespace xtc::measurement_ui
