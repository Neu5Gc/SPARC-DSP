#pragma once

#include "JuceIncludes.h"
#include "Spatialization/SpatialPreparationAnalysis.h"
#include <functional>
#include <memory>
#include <vector>

namespace xtc
{
// Presentation of an immutable, worker-produced source/preparation snapshot.
// Selection and resize rebuild display paths; paint never analyses responses.
class SpatialPreparationAnalysisComponent final : public juce::Component
{
public:
    SpatialPreparationAnalysisComponent();
    ~SpatialPreparationAnalysisComponent() override;

    void setData (std::shared_ptr<const spatial::SpatialPreparationAnalysis>);
    void setStatus (const juce::String&);
    int getPreferredContentHeight (int width) const;
    void paint (juce::Graphics&) override;
    void resized() override;

    // The host can coalesce outer viewport layout after a selection/data change.
    std::function<void()> onContentHeightChanged;
    std::function<void()> onOpenSourceRequested;

private:
    class PlotCard;
    void rebuildChannelControls();
    void rebuildPlots();
    void selectionChanged();
    bool hasResponseData() const noexcept;
    int emptyHeaderHeight(int width) const;

    std::shared_ptr<const spatial::SpatialPreparationAnalysis> data;
    juce::Label title, description, status;
    juce::Label channelHeading, stageHeading, earHeading, selectionHelp;
    juce::ToggleButton original { "Original" }, corrected { "Corrected" }, bass { "Effective original" }, field { "Field" };
    juce::ToggleButton leftEar { "Left ear" }, rightEar { "Right ear" };
    std::vector<std::unique_ptr<juce::ToggleButton>> channelButtons;
    std::unique_ptr<PlotCard> omniPlot, brirPlot, latencyPlot, differencePlot;
    juce::TextEditor report;
    juce::TextButton openSourceButton;
    juce::Rectangle<int> headerCard, selectionCard, reportCard;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (SpatialPreparationAnalysisComponent)
};
}
