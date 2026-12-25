#pragma once

#include "Brir/BrirData.h"
#include "JuceIncludes.h"
#include "Xtc/Adaptive/AdaptiveStaticFilterRenderer.h"
#include "Xtc/Evaluation/FractionalOctaveSmoothing.h"

#include <vector>

namespace xtc
{
enum class AnalysisCanonicalMode
{
    inPhase = 0,
    outOfPhase
};

enum class AnalysisStaticMode
{
    publicStatic = 0
};

using AnalysisSmoothingMode = FractionalOctaveSmoothingMode;

// The destination ear/speaker represented by a curve. Stereo-wide diagnostics
// remain visible for either side; labels and colours are not channel metadata.
enum class AnalysisOutputSide
{
    both = 0,
    left,
    right
};

struct AnalysisSeries
{
    juce::String name;
    juce::Colour colour;
    std::vector<double> frequenciesHz;
    std::vector<double> rawValuesDb;
    std::vector<double> valuesDb;
    bool defaultVisible = true;
    AnalysisOutputSide outputSide = AnalysisOutputSide::both;
};

struct AnalysisGuideLine
{
    juce::String label;
    juce::Colour colour;
    double valueDb = 0.0;
    float thickness = 1.0f;
};

struct AnalysisPlotData
{
    juce::String title;
    juce::String subtitle;
    juce::String emptyMessage;
    juce::Range<double> suggestedRangeDb;
    bool lockSuggestedRangeDb = false;
    std::vector<AnalysisSeries> series;
    std::vector<AnalysisGuideLine> guideLines;
};

struct AnalysisResult
{
    juce::String status;
    std::vector<AnalysisPlotData> plots;

    bool isReady() const noexcept
    {
        return ! plots.empty();
    }
};

class XtcAnalysis
{
public:
    static void shareResponseRange (AnalysisPlotData& original, AnalysisPlotData& estimate);
    static AnalysisResult analyse (const BrirData&,
                                   const adaptive::Design&,
                                   const DesignedFilterSet* staticFiltersOverride,
                                   AnalysisStaticMode staticMode,
                                   AnalysisCanonicalMode,
                                   AnalysisSmoothingMode);
};
} // namespace xtc
