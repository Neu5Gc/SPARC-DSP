#include "OutputRoutingComponent.h"
#include "UiTheme.h"
#include <algorithm>
#include <cmath>

namespace xtc::spatial
{
class OutputRoutingComponent::MatrixGrid final : public juce::Component,
                                                 public juce::SettableTooltipClient
{
public:
    MatrixGrid (OutputRoutingComponent& parent, bool finalStage) : owner (parent), hardware (finalStage) {}
    static constexpr int columnWidth = 44, rowHeight = 38, headerHeight = 54;
    int labelWidth() const { return hardware ? 222 : 146; }
    struct Cell { bool connected = false; float gain = 0.0f; juce::String tooltip; };
    void refreshOutputStatus(int row)
    {
        if(!hardware||row<0||row>=rows)return;
        rowDetails.set(row,owner.getOutputFilterText(row));
        rowTooltips.set(row,owner.getOutputFilterTooltip(row));
        repaint(0,headerHeight+row*rowHeight,labelWidth(),rowHeight);
    }
    void refresh()
    {
        rows = hardware ? owner.outputCount() : outputRoutingWidth;
        rowLabels.clear(); rowDetails.clear(); rowTooltips.clear();
        cells.assign ((size_t) rows * outputRoutingWidth, {});
        for (int row = 0; row < rows; ++row)
        {
            rowLabels.add (hardware ? owner.outputName (row) : "Virtual Input " + juce::String (row + 1));
            rowDetails.add (hardware ? owner.getOutputFilterText (row) : juce::String());
            rowTooltips.add (hardware ? owner.getOutputFilterTooltip (row) : rowLabels[row]);
            for (int input = 0; input < outputRoutingWidth; ++input)
            {
                auto& cell = cells[(size_t) row * outputRoutingWidth + (size_t) input];
                cell.connected = owner.getRoute (hardware, input, row, cell.gain);
                cell.tooltip = (hardware ? "Virtual Input " + juce::String (input + 1) : sourceName (input))
                    + " -> " + rowLabels[row] + (cell.connected
                        ? " | " + juce::String (juce::Decibels::gainToDecibels (std::abs (cell.gain), -120.0f), 1) + " dB"
                            + (cell.gain < 0.0f ? " | inverted" : "")
                        : " | disconnected");
            }
        }
        setSize (labelWidth() + outputRoutingWidth * columnWidth,
                 headerHeight + std::max (1, rows) * rowHeight);
        repaint();
    }
    void paint (juce::Graphics& g) override
    {
        g.fillAll (ui::controlBackgroundColour());
        const auto clip = g.getClipBounds();
        const auto firstRow = juce::jlimit (0, rows, (clip.getY() - headerHeight) / rowHeight);
        const auto lastRow = juce::jlimit (0, rows, (clip.getBottom() - headerHeight) / rowHeight + 1);
        const auto firstColumn = juce::jlimit (0, outputRoutingWidth, (clip.getX() - labelWidth()) / columnWidth);
        const auto lastColumn = juce::jlimit (0, outputRoutingWidth, (clip.getRight() - labelWidth()) / columnWidth + 1);
        g.setColour (ui::textColour());
        if (clip.getY() < headerHeight)
        {
            g.setFont (juce::FontOptions (16.0f));
            xtc::ui::drawFittedText (g, hardware ? "Hardware output / Virtual Input\nFIR / RC / TR after the row sum"
                                      : "Virtual Input / source\nOriginal = before Renderer",
                              7, 0, labelWidth() - 14, headerHeight, juce::Justification::centredLeft, 2);
            for (int input = firstColumn; input < lastColumn; ++input)
            {
                const auto x = labelWidth() + input * columnWidth;
                g.setFont (juce::FontOptions (14.0f));
                xtc::ui::drawText (g, hardware ? "Virtual" : input < 2 ? "Spatial" : "Original", x, 3, columnWidth, 20, juce::Justification::centred);
                g.setFont (juce::FontOptions (18.0f, juce::Font::bold));
                xtc::ui::drawText (g, hardware ? juce::String (input + 1) : input < 2 ? (input == 0 ? "L" : "R") : juce::String (input - 1),
                            x, 23, columnWidth, 26, juce::Justification::centred);
            }
        }
        for (int row = firstRow; row < lastRow; ++row)
        {
            const auto y = headerHeight + row * rowHeight;
            g.setColour (ui::textColour());
            g.setFont (juce::FontOptions (16.0f));
            xtc::ui::drawFittedText (g, rowLabels[row], 7, y, labelWidth() - 14, hardware ? 20 : rowHeight,
                              juce::Justification::centredLeft, 1);
            if (hardware)
            {
                g.setFont (juce::FontOptions (14.0f));
                g.setColour (ui::textColour().withAlpha (0.8f));
                xtc::ui::drawFittedText (g, rowDetails[row], 7, y + 20, labelWidth() - 14, 16, juce::Justification::centredLeft, 1);
            }
            for (int input = firstColumn; input < lastColumn; ++input)
            {
                const auto& cell = cells[(size_t) row * outputRoutingWidth + (size_t) input];
                const auto box = juce::Rectangle<int> (labelWidth() + input * columnWidth, y, columnWidth, rowHeight).reduced (3);
                g.setColour (cell.connected ? ui::selectionColour().withAlpha (cell.gain < 0.0f ? 0.65f : 1.0f)
                                           : ui::textColour().withAlpha (0.06f));
                g.fillRoundedRectangle (box.toFloat(), 3.0f);
                if (cell.connected)
                {
                    g.setColour (juce::Colours::white); g.setFont (juce::FontOptions (18.0f));
                    xtc::ui::drawText (g, cell.gain == 0.0f ? "0" : cell.gain < 0.0f ? "-" : "+", box, juce::Justification::centred);
                }
                if (hardware == owner.selectedHardware && input == owner.selectedInput && row == owner.selectedOutput)
                {
                    g.setColour (ui::textColour());
                    g.drawRoundedRectangle (box.toFloat().expanded (1.0f), 4.0f, 1.5f);
                }
            }
        }
        if (rows == 0)
        {
            g.setFont (juce::FontOptions (16.0f));
            xtc::ui::drawText (g, "Configure hardware outputs in Room Correction.", 7, headerHeight, 300, rowHeight, juce::Justification::centredLeft);
        }
    }
    void mouseDown (const juce::MouseEvent& event) override
    {
        const int input = (event.x - labelWidth()) / columnWidth, output = (event.y - headerHeight) / rowHeight;
        if (event.x < labelWidth() || event.y < headerHeight || input < 0 || input >= outputRoutingWidth || output < 0 || output >= rows) return;
        owner.selectRoute (hardware, input, output);
        if (! event.mods.isPopupMenu())
        {
            float gain = 0.0f;
            owner.setRoute (hardware, input, output, ! owner.getRoute (hardware, input, output, gain));
        }
    }
    void mouseMove (const juce::MouseEvent& event) override
    {
        const int input = (event.x - labelWidth()) / columnWidth, output = (event.y - headerHeight) / rowHeight;
        if (event.y >= headerHeight && output >= 0 && output < rows)
        {
            if (event.x < labelWidth()) { setTooltip (rowTooltips[output]); return; }
            if (input >= 0 && input < outputRoutingWidth)
            { setTooltip (cells[(size_t) output * outputRoutingWidth + (size_t) input].tooltip); return; }
        }
        setTooltip ({});
    }
private:
    OutputRoutingComponent& owner;
    bool hardware;
    int rows = 0;
    juce::StringArray rowLabels, rowDetails, rowTooltips;
    std::vector<Cell> cells;
};

OutputRoutingComponent::OutputRoutingComponent (SpatialConfiguration& state)
    : configuration (state), virtualGrid (std::make_unique<MatrixGrid> (*this, false)),
      hardwareGrid (std::make_unique<MatrixGrid> (*this, true))
{
    for (auto* label : { &titleLabel, &flowLabel, &policyLabel, &cHeading, &dHeading, &instructionLabel,
                        &selectionLabel, &gainLabel, &statusLabel })
    {
        addAndMakeVisible (*label); label->setFont (juce::FontOptions (16.0f));
        label->setBorderSize ({});
    }
    titleLabel.setFont (juce::FontOptions (24.0f, juce::Font::bold));
    cHeading.setFont (juce::FontOptions (16.0f, juce::Font::bold));
    dHeading.setFont (juce::FontOptions (16.0f, juce::Font::bold));
    for (auto* viewport : { &virtualViewport, &hardwareViewport })
    {
        addAndMakeVisible (*viewport); viewport->setScrollBarsShown (true, true);
        viewport->setScrollBarThickness (12);
    }
    virtualViewport.setViewedComponent (virtualGrid.get(), false);
    hardwareViewport.setViewedComponent (hardwareGrid.get(), false);
    virtualViewport.setComponentID ("outputRouting.virtualMatrix");
    hardwareViewport.setComponentID ("outputRouting.hardwareMatrix");
    selectionLabel.setComponentID ("outputRouting.selection");
    statusLabel.setComponentID ("outputRouting.status");
    for (auto* button : { &disconnectButton, &applyButton, &filtersButton })
    { addAndMakeVisible (*button); ui::styleSecondaryButton (*button); }
    ui::stylePrimaryButton (applyButton);
    ui::styleDangerButton (disconnectButton);
    addAndMakeVisible (gainSlider); addAndMakeVisible (polarityButton);
    gainSlider.setSliderStyle (juce::Slider::LinearHorizontal);
    gainSlider.setTextBoxStyle (juce::Slider::TextBoxRight, false, 78, 26);
    gainSlider.setRange (-60.0, 20.0 * std::log10 (4.0), 0.1);
    gainSlider.setTextValueSuffix (" dB");
    gainSlider.setComponentID ("outputRouting.gain");
    gainSlider.onValueChange = [this]
    {
        if (updating) return;
        const auto level = std::min (4.0f, juce::Decibels::decibelsToGain ((float) gainSlider.getValue()));
        setRouteGain (selectedHardware, selectedInput, selectedOutput, polarityButton.getToggleState() ? -level : level);
    };
    polarityButton.onClick = [this]
    {
        float gain = 0.0f;
        if (! updating && getRoute (selectedHardware, selectedInput, selectedOutput, gain))
            setRouteGain (selectedHardware, selectedInput, selectedOutput, polarityButton.getToggleState() ? -std::abs (gain) : std::abs (gain));
    };
    disconnectButton.onClick = [this] { setRoute (selectedHardware, selectedInput, selectedOutput, false); };
    applyButton.onClick = [this] { if (onApply) onApply(); };
    applyButton.setVisible (false);
    filtersButton.onClick = [this] { if (onEditOutputFilters) onEditOutputFilters(); };
    filtersButton.setTooltip ("Edit FIR, Room Correction, output EQ and TR correction on the final hardware outputs. Each output is corrected after its D row sum.");
    ui::applyThemeRecursively (*this);
    refreshFromConfiguration();
}

OutputRoutingComponent::~OutputRoutingComponent()
{
    virtualViewport.setViewedComponent (nullptr, false);
    hardwareViewport.setViewedComponent (nullptr, false);
}

int OutputRoutingComponent::outputCount() const { return std::min (32, (int) routingState.outputChannels.size()); }
juce::String OutputRoutingComponent::sourceName (int input)
{
    if (input < 2) return input == 0 ? "Renderer / XTC Left" : "Renderer / XTC Right";
    return "Original Input " + juce::String (input - 1);
}
juce::String OutputRoutingComponent::outputName (int output) const
{
    if (output < 0 || output >= outputCount()) return {};
    const auto& channel = routingState.outputChannels[(size_t) output];
    return "Output " + juce::String (output + 1) + "  "
        + (channel.speakerPosition.isNotEmpty() ? channel.speakerPosition : toDisplayString (channel.role));
}
juce::String OutputRoutingComponent::getOutputFilterText (int output) const
{
    if (output < 0 || output >= outputCount()) return {};
    const auto& channel = routingState.outputChannels[(size_t) output];
    juce::String text = filterStatus[(size_t) output];
    if (text.isEmpty())
        text = channel.convolution.mode != InputConvolutionMode::off && channel.convolution.filePath.isNotEmpty()
            ? "FIR: " + juce::File (channel.convolution.filePath).getFileName() : "FIR / RC: Output filters";
    if (channel.dsp.trSlope.enabled || channel.dsp.trCompressor.enabled) text += " | TR on";
    return text;
}
juce::String OutputRoutingComponent::getOutputFilterTooltip (int output) const
{
    if (output < 0 || output >= outputCount()) return {};
    const auto& channel = routingState.outputChannels[(size_t) output];
    juce::String text = outputName (output) + "\nCorrection is applied once, after all connected Virtual Inputs are summed.\n";
    if (filterTooltips[(size_t) output].isNotEmpty()) text += filterTooltips[(size_t) output] + "\n";
    if (channel.convolution.mode != InputConvolutionMode::off && channel.convolution.filePath.isNotEmpty())
        text += "Channel FIR: " + channel.convolution.filePath + "\n";
    else text += "No separate channel FIR assignment. Room Correction status is managed in Output filters.\n";
    const auto bands = std::count_if (channel.dsp.peqBands.begin(), channel.dsp.peqBands.end(), [] (const auto& band) { return band.enabled; });
    text += "Output EQ: " + juce::String ((int) bands) + " bands | TR slope: "
        + (channel.dsp.trSlope.enabled ? "on" : "off") + " | TR dynamics: " + (channel.dsp.trCompressor.enabled ? "on" : "off");
    return text;
}
void OutputRoutingComponent::setOutputFilterStatus (int output, const juce::String& text, const juce::String& tooltip)
{
    if (output < 0 || output >= 32 || (filterStatus[(size_t) output] == text && filterTooltips[(size_t) output] == tooltip)) return;
    filterStatus[(size_t) output] = text; filterTooltips[(size_t) output] = tooltip;
    hardwareGrid->refreshOutputStatus(output);
}
void OutputRoutingComponent::setRoutingState (const RoutingState& state)
{
    routingState = state;
    refreshFromConfiguration();
}
bool OutputRoutingComponent::validRoute (bool hardware, int input, int output) const
{ return input >= 0 && input < outputRoutingWidth && output >= 0 && output < (hardware ? outputCount() : outputRoutingWidth); }
bool OutputRoutingComponent::getRoute (bool hardware, int input, int output, float& gain) const
{
    const auto& routes = hardware ? configuration.virtualToHardware : configuration.spatialToVirtual;
    for (const auto& route : routes)
        if (route.input == input && route.output == output) { gain = route.gain; return true; }
    gain = 0.0f; return false;
}
bool OutputRoutingComponent::setRoute (bool hardware, int input, int output, bool connected)
{
    if (! validRoute (hardware, input, output)) return false;
    auto& routes = hardware ? configuration.virtualToHardware : configuration.spatialToVirtual;
    const auto found = std::find_if (routes.begin(), routes.end(), [=] (const auto& route) { return route.input == input && route.output == output; });
    if (connected == (found != routes.end()) && configuration.explicitOutputRouting) return true;
    if (connected && found == routes.end()) routes.push_back ({ input, output, 1.0f });
    if (! connected && found != routes.end()) routes.erase (found);
    configuration.explicitOutputRouting = true;
    edited(); return true;
}
bool OutputRoutingComponent::setRouteGain (bool hardware, int input, int output, float gain)
{
    if (! validRoute (hardware, input, output) || ! std::isfinite (gain) || std::abs (gain) > 4.0f) return false;
    auto& routes = hardware ? configuration.virtualToHardware : configuration.spatialToVirtual;
    const auto found = std::find_if (routes.begin(), routes.end(), [=] (const auto& route) { return route.input == input && route.output == output; });
    if (found != routes.end() && found->gain == gain && configuration.explicitOutputRouting) return true;
    if (found == routes.end()) routes.push_back ({ input, output, gain });
    else found->gain = gain;
    configuration.explicitOutputRouting = true;
    edited(); return true;
}
void OutputRoutingComponent::selectRoute (bool hardware, int input, int output)
{
    if (! validRoute (hardware, input, output)) return;
    selectedHardware = hardware; selectedInput = input; selectedOutput = output;
    refreshSelection(); virtualGrid->repaint(); hardwareGrid->repaint();
}
void OutputRoutingComponent::refreshSelection()
{
    const bool valid = validRoute (selectedHardware, selectedInput, selectedOutput);
    float gain = 0.0f;
    const bool connected = valid && getRoute (selectedHardware, selectedInput, selectedOutput, gain);
    const juce::ScopedValueSetter<bool> guard (updating, true);
    gainSlider.setEnabled (connected); polarityButton.setEnabled (connected); disconnectButton.setEnabled (connected);
    gainSlider.setValue (juce::Decibels::gainToDecibels (std::abs (gain), -60.0f), juce::dontSendNotification);
    polarityButton.setToggleState (gain < 0.0f, juce::dontSendNotification);
    selectionLabel.setText (valid
        ? "Selected: " + (selectedHardware ? "Virtual Input " + juce::String (selectedInput + 1) : sourceName (selectedInput))
            + " -> " + (selectedHardware ? outputName (selectedOutput) : "Virtual Input " + juce::String (selectedOutput + 1))
            + (connected ? "" : " (disconnected)")
        : "Select a connection to adjust its gain and polarity.", juce::dontSendNotification);
}
void OutputRoutingComponent::refreshFromConfiguration()
{
    virtualGrid->refresh(); hardwareGrid->refresh(); refreshSelection();
    int unconnected = 0, hidden = 0;
    for (int output = 0; output < outputCount(); ++output)
        if (std::none_of (configuration.virtualToHardware.begin(), configuration.virtualToHardware.end(),
                         [=] (const auto& route) { return route.output == output && route.gain != 0.0f; })) ++unconnected;
    for (const auto& route : configuration.virtualToHardware) if (route.output >= outputCount()) ++hidden;
    statusLabel.setText ("C: " + juce::String ((int) configuration.spatialToVirtual.size()) + " routes | D: "
        + juce::String ((int) configuration.virtualToHardware.size()) + " routes | " + juce::String (unconnected)
        + " outputs disconnected" + (hidden > 0 ? " | " + juce::String (hidden) + " routes retained outside this view" : ""), juce::dontSendNotification);
}
void OutputRoutingComponent::edited()
{
    refreshFromConfiguration();
    if (onEdited) onEdited();
}
void OutputRoutingComponent::paint (juce::Graphics& g) { ui::paintCard (g, getLocalBounds()); }
void OutputRoutingComponent::resized()
{
    auto area = getLocalBounds().reduced (16);
    auto title = area.removeFromTop (30);
    applyButton.setBounds ({});
    filtersButton.setBounds (title.removeFromRight (140)); titleLabel.setBounds (title);
    area.removeFromTop (6);
    flowLabel.setBounds (area.removeFromTop (20)); policyLabel.setBounds (area.removeFromTop (20));
    instructionLabel.setBounds (area.removeFromTop (28)); area.removeFromTop (4);
    auto footer = area.removeFromBottom (88);
    selectionLabel.setBounds (footer.removeFromTop (26));
    auto controls = footer.removeFromTop (30);
    disconnectButton.setBounds (controls.removeFromRight (104)); controls.removeFromRight (8);
    polarityButton.setBounds (controls.removeFromRight (76));
    gainLabel.setBounds (controls.removeFromLeft (42)); gainSlider.setBounds (controls);
    footer.removeFromTop (4); statusLabel.setBounds (footer);
    const auto halfWidth = std::max (1, (area.getWidth() - 14) / 2);
    auto left = area.removeFromLeft (halfWidth); area.removeFromLeft (14);
    cHeading.setBounds (left.removeFromTop (34)); dHeading.setBounds (area.removeFromTop (34));
    left.removeFromBottom (6); area.removeFromBottom (6);
    virtualViewport.setBounds (left); hardwareViewport.setBounds (area);
}
}
