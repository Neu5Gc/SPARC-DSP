#pragma once

#include "Common/MeasurementResultPlotComponent.h"
#include "Measurements/MeasurementResultSet.h"

#include <optional>

namespace xtc::measurement_ui
{
struct MeasurementPathPlotOptions
{
    juce::String displayName;
    juce::Colour colour;
    bool selected = false;
    bool highlighted = false;
};

struct MeasurementPathPlotBuildResult
{
    MeasurementPlotSeries series;
    juce::String windowWarning;
};

/** Capture-independent adapter used by Measurements and future Filter Design.
    It never mutates or windows the stored raw impulse. */
MeasurementPathPlotBuildResult buildMeasurementPathPlotSeries (
    const measurements::MeasurementPath&,
    MeasurementPathPlotOptions);
} // namespace xtc::measurement_ui
