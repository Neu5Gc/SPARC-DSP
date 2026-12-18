#pragma once

#include "Xtc/Evaluation/XtcAnalysis.h"
#include "ResponsePlotFrame.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>

namespace xtc::analysis_ui
{
constexpr int pageMargin = 18;
constexpr int sectionGap = 12;
constexpr int plotCardHeight = 450;

constexpr int plotColumnCount (int pageWidth) noexcept
{
    return pageWidth - 2 * pageMargin < 1220 ? 1 : 2;
}

constexpr int plotRowCount (int pageWidth, int count) noexcept
{
    return (std::max (0, count) + plotColumnCount (pageWidth) - 1) / plotColumnCount (pageWidth);
}

constexpr bool matchesOutput (AnalysisOutputSide side, AnalysisOutputSide selected) noexcept
{
    return selected == AnalysisOutputSide::both || side == AnalysisOutputSide::both || side == selected;
}

struct ControlGroupLayout
{
    std::array<juce::Rectangle<int>, 8> groups {};
    int height = 28;
};

// Keep a label and its editor together, and use the same plan for layout and
// preferred height so a narrow developer control row cannot clip its last editor.
inline ControlGroupLayout layoutControlGroups (int availableWidth, const std::array<int, 8>& widths)
{
    ControlGroupLayout layout;
    const auto width = std::max (1, availableWidth);
    int x = 0, y = 0;
    for (size_t index = 0; index < widths.size(); ++index)
    {
        if (widths[index] <= 0)
            continue;
        const auto groupWidth = std::min (width, widths[index]);
        if (x > 0 && x + groupWidth > width)
        {
            x = 0;
            y += 36;
        }
        layout.groups[index] = { x, y, groupWidth, 28 };
        x += groupWidth + 12;
        layout.height = y + 28;
    }
    return layout;
}

using ui::ValueTicks;
using ui::valueTicksFor;

// Derived from the raw analysis payload only: this status must not follow plot
// smoothing, visibility, or output-selection presentation state.
struct MaximumColorationSummary
{
    bool hasPlot = false;
    bool hasGamma = false;
    bool hasSolverMaximum = false;
    bool hasFirMaximum = false;
    bool hasFrequencyRange = false;
    double gammaDb = 0.0;
    double solverMaximumDb = 0.0;
    double firMaximumDb = 0.0;
    juce::Range<double> frequencyRangeHz;

    bool canEvaluateCeiling() const noexcept
    {
        return hasGamma && hasSolverMaximum && hasFirMaximum;
    }

    bool exceedsCeiling() const noexcept
    {
        return hasGamma
            && ((hasSolverMaximum && solverMaximumDb > gammaDb)
                || (hasFirMaximum && firMaximumDb > gammaDb));
    }
};

inline MaximumColorationSummary summariseMaximumColoration (const AnalysisResult& result)
{
    MaximumColorationSummary summary;
    const auto plotIt = std::find_if (result.plots.begin(), result.plots.end(), [] (const AnalysisPlotData& plot)
    {
        return plot.title == "Maximum Coloration";
    });
    if (plotIt == result.plots.end())
        return summary;

    summary.hasPlot = true;
    for (const auto& guide : plotIt->guideLines)
        if (guide.label == "Gamma ceiling" && std::isfinite (guide.valueDb))
        {
            summary.hasGamma = true;
            summary.gammaDb = guide.valueDb;
            break;
        }

    const auto scanRawMaximum = [&summary] (const AnalysisSeries& series, double& maximum, bool& hasMaximum)
    {
        for (size_t bin = 0; bin < series.rawValuesDb.size() && bin < series.frequenciesHz.size(); ++bin)
        {
            const auto frequencyHz = series.frequenciesHz[bin];
            const auto valueDb = series.rawValuesDb[bin];
            if (! std::isfinite (frequencyHz) || ! std::isfinite (valueDb))
                continue;

            maximum = hasMaximum ? std::max (maximum, valueDb) : valueDb;
            hasMaximum = true;
            if (! summary.hasFrequencyRange)
            {
                summary.frequencyRangeHz = { frequencyHz, frequencyHz };
                summary.hasFrequencyRange = true;
            }
            else
            {
                summary.frequencyRangeHz = { std::min (summary.frequencyRangeHz.getStart(), frequencyHz),
                                             std::max (summary.frequencyRangeHz.getEnd(), frequencyHz) };
            }
        }
    };

    for (const auto& series : plotIt->series)
    {
        if (series.name == "Solver ||H_beta||2")
            scanRawMaximum (series, summary.solverMaximumDb, summary.hasSolverMaximum);
        else if (series.name == "Installed FIR ||H_FIR||2")
            scanRawMaximum (series, summary.firMaximumDb, summary.hasFirMaximum);
    }
    return summary;
}

inline juce::String formatMaximumColorationSummary (const MaximumColorationSummary& summary)
{
    if (! summary.hasPlot)
        return "Maximum Coloration diagnostics unavailable.";

    const auto formatDb = [] (bool available, double valueDb)
    {
        return available ? juce::String (valueDb, 2) + " dB" : juce::String ("unavailable");
    };
    juce::String text;
    text << "Gamma: " << formatDb (summary.hasGamma, summary.gammaDb)
         << " | Solver max: " << formatDb (summary.hasSolverMaximum, summary.solverMaximumDb)
         << " | FIR max: " << formatDb (summary.hasFirMaximum, summary.firMaximumDb)
         << " | Ceiling: ";
    if (summary.exceedsCeiling())
        text << "exceeded";
    else if (summary.canEvaluateCeiling())
        text << "within";
    else if (summary.hasGamma || summary.hasSolverMaximum || summary.hasFirMaximum)
        text << "incomplete";
    else
        text << "unavailable";
    text << "\nBasis: raw, unsmoothed Maximum Coloration bins";
    if (summary.hasFrequencyRange)
        text << " (" << juce::String (summary.frequencyRangeHz.getStart(), 1)
             << " Hz to " << juce::String (summary.frequencyRangeHz.getEnd(), 1) << " Hz).";
    else
        text << " (frequency range unavailable).";
    return text;
}

// No DSP or smoothing is performed here: this only fits the already-built
// display data. Guided gain-limit plots and explicit Fit use the whole axis.
inline juce::Range<double> visibleValueRange (const AnalysisPlotData& plot,
                                               const std::vector<bool>& visible,
                                               AnalysisOutputSide selected,
                                               bool forceFit = false)
{
    if (plot.lockSuggestedRangeDb && ! forceFit)
        return plot.suggestedRangeDb;

    auto minimumDb = std::numeric_limits<double>::infinity();
    auto maximumDb = -std::numeric_limits<double>::infinity();
    bool found = false;
    const auto scan = [&] (double lowHz, double highHz)
    {
        for (size_t seriesIndex = 0; seriesIndex < plot.series.size(); ++seriesIndex)
        {
            const auto& series = plot.series[seriesIndex];
            if (seriesIndex >= visible.size() || ! visible[seriesIndex]
                || ! matchesOutput (series.outputSide, selected))
                continue;
            for (size_t bin = 0; bin < series.valuesDb.size() && bin < series.frequenciesHz.size(); ++bin)
            {
                const auto frequency = series.frequenciesHz[bin];
                const auto value = series.valuesDb[bin];
                if (! std::isfinite (frequency) || ! std::isfinite (value)
                    || frequency < lowHz || frequency > highHz)
                    continue;
                minimumDb = std::min (minimumDb, value);
                maximumDb = std::max (maximumDb, value);
                found = true;
            }
        }
    };
    const auto fullAxis = forceFit || ! plot.guideLines.empty();
    scan (fullAxis ? 20.0 : 100.0, fullAxis ? 20000.0 : 10000.0);
    if (! found && ! fullAxis)
        scan (20.0, 20000.0);
    for (const auto& guide : plot.guideLines)
    {
        if (! std::isfinite (guide.valueDb))
            continue;
        minimumDb = std::min (minimumDb, guide.valueDb);
        maximumDb = std::max (maximumDb, guide.valueDb);
        found = true;
    }
    if (! found)
        return plot.suggestedRangeDb;
    const auto padding = std::max (6.0, maximumDb - minimumDb) / 6.0;
    return { minimumDb - padding, maximumDb + padding };
}
} // namespace xtc::analysis_ui
