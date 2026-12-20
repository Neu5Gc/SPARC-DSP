#pragma once
#include "JuceIncludes.h"
#include "Spatialization/SpatialBrirExport.h"
#include <functional>
#include <memory>

namespace xtc
{
// Read-only presentation of an immutable, worker-prepared successful graph.
// No audio ownership, analysis, timer, file I/O or editor/session references.
class SpatialBrirReviewComponent final : public juce::Component
{
public:
    explicit SpatialBrirReviewComponent (std::shared_ptr<const spatial::SpatialBrirExportData>);
    ~SpatialBrirReviewComponent() override;
    std::function<void()> onExport;
    void paint (juce::Graphics&) override;
    void resized() override;

private:
    class Plot;
    void channelChanged();
    void viewChanged();
    void refreshDetails();
    const spatial::BrirReviewChannel* selectedChannel() const;
    const std::shared_ptr<const spatial::SpatialBrirExportData> snapshot;
    std::unique_ptr<Plot> plot;
    juce::Label heading, provenance, channelLabel, viewLabel, bandLabel, plotHelp;
    juce::ComboBox channel, view, band;
    juce::TextEditor details;
    juce::TextButton exportButton { "Export BRIR set..." };
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (SpatialBrirReviewComponent)
};
}
