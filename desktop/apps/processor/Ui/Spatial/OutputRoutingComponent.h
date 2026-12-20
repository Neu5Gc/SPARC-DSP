#pragma once

#include "JuceIncludes.h"
#include "Routing/RoutingModel.h"
#include "Spatialization/SpatialConfiguration.h"
#include <functional>
#include <memory>

namespace xtc::spatial
{
// Legacy standalone editor retained for saved tab state; Mix owns visible routing.
class OutputRoutingComponent final : public juce::Component
{
public:
    explicit OutputRoutingComponent (SpatialConfiguration&);
    ~OutputRoutingComponent() override;
    std::function<void()> onEdited, onApply, onEditOutputFilters;
    void setRoutingState (const RoutingState&);
    void refreshFromConfiguration();
    // Optional installed RC status supplied by its owner, independent of channel FIR.
    void setOutputFilterStatus (int output, const juce::String& text, const juce::String& tooltip);
    bool setRoute (bool hardware, int input, int output, bool connected);
    bool setRouteGain (bool hardware, int input, int output, float gain);
    bool getRoute (bool hardware, int input, int output, float& gain) const;
    void selectRoute (bool hardware, int input, int output);
    juce::String getStatusText() const { return statusLabel.getText(); }
    juce::String getOutputFilterText (int output) const;
    juce::String getOutputFilterTooltip (int output) const;
    void paint (juce::Graphics&) override;
    void resized() override;

private:
    class MatrixGrid;
    bool validRoute (bool hardware, int input, int output) const;
    void edited();
    void refreshSelection();
    int outputCount() const;
    juce::String outputName (int output) const;
    static juce::String sourceName (int input);
    SpatialConfiguration& configuration;
    RoutingState routingState;
    std::array<juce::String, 32> filterStatus, filterTooltips;
    std::unique_ptr<MatrixGrid> virtualGrid, hardwareGrid;
    juce::Viewport virtualViewport, hardwareViewport;
    bool selectedHardware = false, updating = false;
    int selectedInput = -1, selectedOutput = -1;
    juce::Label titleLabel { {}, "4. Output Routing" };
    juce::Label flowLabel { {}, "Renderer / Stereo XTC -> Virtual Inputs -> Hardware Outputs" };
    juce::Label policyLabel { {}, "Field bypass skips C; D and hardware output correction remain active. Changes install automatically." };
    juce::Label cHeading { {}, "C. Renderer / XTC + original inputs -> Virtual Inputs" };
    juce::Label dHeading { {}, "D. Virtual Inputs -> Hardware Outputs" };
    juce::Label instructionLabel { {}, "Click to connect / disconnect. Right-click to select gain and polarity. Scroll each matrix to see all channels." };
    juce::Label selectionLabel, gainLabel { {}, "Gain" }, statusLabel;
    juce::Slider gainSlider;
    juce::ToggleButton polarityButton { "Invert" };
    juce::TextButton disconnectButton { "Disconnect" }, applyButton { "Apply routing" }, filtersButton { "Output filters..." };
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (OutputRoutingComponent)
};
}
