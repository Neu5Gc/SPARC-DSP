#include "UpmixComponent.h"
#include "UiTheme.h"
#include <algorithm>
#include <cmath>

namespace xtc::spatial
{
class UpmixComponent::MatrixGrid final : public juce::Component,
                                         public juce::SettableTooltipClient
{
public:
    explicit MatrixGrid (UpmixComponent& parent, bool input) : owner (parent), inputStage (input) {}
    static constexpr int labelWidth = 172, columnWidth = 48, rowHeight = 30, headerHeight = 52;
    struct CellView { bool connected = false, fir = false; float gain = 0.0f; juce::String description; };
    void refresh()
    {
        layout = makeLayout (owner.configuration.virtualLayout);
        columns = inputStage ? owner.configuration.inputCount
            : (usesUpmixPlugin (owner.configuration)
                ? owner.configuration.pluginOutputChannels : owner.configuration.inputCount);
        rowLabels.clear(); columnLabels.clear();
        if (inputStage)
            for (int row = 0; row < owner.configuration.pluginInputChannels; ++row)
                rowLabels.add (owner.getPluginPortLabel(true,row));
        else
            for (const auto& direction : layout.channels)
                rowLabels.add (juce::String (direction.id) + "  " + juce::String (direction.label));
        cells.assign ((size_t) rowLabels.size() * (size_t) columns, {});
        const auto plugin = usesUpmixPlugin (owner.configuration) && ! inputStage;
        for (int col = 0; col < columns; ++col)
            columnLabels.add (plugin ? owner.getPluginPortLabel(false,col) : "Source " + juce::String (col + 1));
        for (int row = 0; row < rowLabels.size(); ++row)
            for (int col = 0; col < columns; ++col)
            {
                auto& view = cells[(size_t) row * (size_t) columns + (size_t) col];
                int firChannel = 0;
                if (inputStage)
                    view.connected = owner.getPluginInputRoute (col, row, view.gain);
                else if (const auto* cell = owner.findCell (col, layout.channels[(size_t) row].id))
                {
                    view.connected = true; view.fir = cell->impulseFile.isNotEmpty();
                    view.gain = cell->gain; firChannel = cell->impulseChannel;
                }
                view.description = columnLabels[col] + " -> " + rowLabels[row]
                    + " | " + juce::String (juce::Decibels::gainToDecibels (std::abs (view.gain), -120.0f), 1) + " dB"
                    + (view.gain < 0.0f ? " | inverted" : "")
                    + (view.fir ? " | FIR channel " + juce::String (firChannel + 1) : " | direct");
                if(inputStage)view.description+="\n"+owner.getPluginPortTooltip(true,row);
                else if(plugin)view.description+="\n"+owner.getPluginPortTooltip(false,col);
            }
        setSize (labelWidth + columns * columnWidth, headerHeight + rowLabels.size() * rowHeight);
        repaint();
    }
    void paint (juce::Graphics& g) override
    {
        g.fillAll (ui::controlBackgroundColour());
        g.setFont (juce::FontOptions (16.0f));
        const auto clip = g.getClipBounds();
        const auto firstRow = juce::jlimit (0, rowLabels.size(), (clip.getY() - headerHeight) / rowHeight);
        const auto lastRow = juce::jlimit (0, rowLabels.size(), (clip.getBottom() - headerHeight) / rowHeight + 1);
        const auto firstCol = juce::jlimit (0, columns, (clip.getX() - labelWidth) / columnWidth);
        const auto lastCol = juce::jlimit (0, columns, (clip.getRight() - labelWidth) / columnWidth + 1);
        g.setColour (ui::textColour());
        if (clip.getY() < headerHeight)
        {
            xtc::ui::drawFittedText (g, (inputStage ? "Host input / source" : (usesUpmixPlugin (owner.configuration) ? "Virtual / host output" : "Virtual / source")), 8, 0, labelWidth - 12, headerHeight, juce::Justification::centredLeft, 2);
            for (int col = firstCol; col < lastCol; ++col)
            {
                const auto x=labelWidth+col*columnWidth+2;
                const bool plugin=!inputStage&&usesUpmixPlugin (owner.configuration);
                g.setFont(juce::FontOptions(14.0f));
                xtc::ui::drawText (g, plugin?"Host out":juce::String::fromUTF8("소스"),x,3,columnWidth-4,20,juce::Justification::centred);
                g.setFont(juce::FontOptions(20.0f,juce::Font::bold));
                xtc::ui::drawText (g, juce::String(col+1),x,23,columnWidth-4,26,juce::Justification::centred);
            }
            g.setFont(juce::FontOptions(16.0f));
        }
        for (int row = firstRow; row < lastRow; ++row)
        {
            const auto y = headerHeight + row * rowHeight;
            g.setColour (ui::textColour());
            if (clip.getX() < labelWidth)
                xtc::ui::drawFittedText (g, rowLabels[row], 8, y, labelWidth - 12, rowHeight, juce::Justification::centredLeft, 1);
            for (int col = firstCol; col < lastCol; ++col)
            {
                const auto& cell = cells[(size_t) row * (size_t) columns + (size_t) col];
                const auto box = juce::Rectangle<int> (labelWidth + col * columnWidth, y, columnWidth, rowHeight).reduced (3);
                g.setColour (cell.connected ? ui::selectionColour().withAlpha (cell.gain < 0.0f ? 0.6f : 0.95f)
                                           : ui::textColour().withAlpha (0.055f));
                g.fillRoundedRectangle (box.toFloat(), 3.0f);
                g.setColour (cell.connected ? juce::Colours::white : ui::textColour().withAlpha (0.3f));
                if (cell.connected)
                    xtc::ui::drawText (g, cell.fir ? (cell.gain < 0.0f ? "-FIR" : "FIR") : (cell.gain < 0.0f ? "-" : "+"),
                                box, juce::Justification::centred);
                if (owner.pluginInputStage == inputStage && owner.selectedInput == col && (inputStage ? owner.selectedPluginInput == row : owner.selectedDestination == layout.channels[(size_t) row].id))
                {
                    g.setColour (ui::textColour());
                    g.drawRoundedRectangle (box.toFloat().expanded (1.0f), 4.0f, 1.5f);
                }
            }
        }
    }
    void mouseDown (const juce::MouseEvent& event) override
    {
        if (! isEnabled()) return;
        const auto col = (event.x - labelWidth) / columnWidth;
        const auto row = (event.y - headerHeight) / rowHeight;
        if (event.x < labelWidth || event.y < headerHeight || col < 0 || col >= columns
            || row < 0 || row >= rowLabels.size()) return;
        if (inputStage)
        {
            owner.selectPluginInputCell (col, row);
            if (event.mods.isPopupMenu()) owner.showPluginInputMenu (col, row);
            else { float gain = 0.0f; owner.setPluginInputRoute (col, row, ! owner.getPluginInputRoute (col, row, gain)); }
            return;
        }
        const auto id = layout.channels[(size_t) row].id;
        owner.selectCell (col, id);
        if (event.mods.isPopupMenu()) owner.showCellMenu (col, id);
        else owner.setRoute (col, id, owner.findCell (col, id) == nullptr);
    }
    void mouseMove (const juce::MouseEvent& event) override
    {
        const auto col = (event.x - labelWidth) / columnWidth;
        const auto row = (event.y - headerHeight) / rowHeight;
        if(inputStage&&event.x<labelWidth&&event.y>=headerHeight&&row>=0&&row<rowLabels.size())
        {setTooltip(owner.getPluginPortTooltip(true,row));return;}
        if(!inputStage&&event.x>=labelWidth&&event.y<headerHeight&&col>=0&&col<columns
            &&usesUpmixPlugin (owner.configuration))
        {setTooltip(owner.getPluginPortTooltip(false,col));return;}
        if (event.x < labelWidth || event.y < headerHeight || col < 0 || col >= columns
            || row < 0 || row >= rowLabels.size()) { setTooltip ({}); return; }
        const auto& cell = cells[(size_t) row * (size_t) columns + (size_t) col];
        setTooltip (cell.description + (cell.connected ? juce::String() : "\nDisconnected. Click to connect; right-click for route options."));
    }
private:
    UpmixComponent& owner;
    const bool inputStage;
    SpatialLayout layout;
    int columns = 0;
    juce::StringArray rowLabels, columnLabels;
    std::vector<CellView> cells;
};

UpmixComponent::UpmixComponent (SpatialConfiguration& state) : configuration (state), grid (std::make_unique<MatrixGrid> (*this, false)), inputGrid (std::make_unique<MatrixGrid> (*this, true))
{
    lastActiveMode = configuration.upmixMode == UpmixMode::bypass
        ? (configuration.pluginPath.isNotEmpty() ? UpmixMode::vst3 : UpmixMode::routingOnly)
        : configuration.upmixMode;
    for (auto* label : { &titleLabel, &layoutLabel, &inputLabel, &pluginLabel, &pluginBusLabel,
                        &pluginPathLabel, &instructionLabel, &statusLabel, &selectionLabel,
                        &impulsePathLabel, &gainLabel, &impulseChannelLabel, &stageLabel,
                        &inputHeading, &outputHeading, &workflowLabel })
    {
        addAndMakeVisible (*label);
        label->setColour (juce::Label::textColourId, ui::textColour());
        label->setFont (juce::FontOptions (16.0f));
    }
    titleLabel.setFont (juce::FontOptions (24.0f, juce::Font::bold));
    addAndMakeVisible (bypassButton);
    addAndMakeVisible (routingOnlyButton);
    bypassButton.setComponentID ("upmix.bypass");
    bypassButton.setColour (juce::ToggleButton::textColourId, ui::textColour());
    bypassButton.setColour (juce::ToggleButton::tickColourId, ui::textColour());
    bypassButton.onClick = [this] { if (! updating) setBypassed (bypassButton.getToggleState()); };
    routingOnlyButton.onClick = [this] { if (! updating) setRoutingOnly (routingOnlyButton.getToggleState()); };
    bypassButton.setTooltip (juce::String::fromUTF8("VST3와 두 행렬을 우회합니다. 입력 채널이 순서대로 단위 게인으로 BUS1에 전달되며 저장 설정은 유지됩니다."));
    routingOnlyButton.setTooltip (juce::String::fromUTF8("VST3를 로드하지 않고 입력 → BUS1 배분 행렬을 사용합니다. 저장된 플러그인 설정은 유지됩니다."));
    workflowLabel.setText ("Set the VST3 or bypass here. Edit all three routing stages in Mix. Changes prepare automatically while the installed sound stays active.", juce::dontSendNotification);
    workflowLabel.setJustificationType (juce::Justification::topLeft);
    applyButton.setTooltip ("Generate and install the complete Upmix + Renderer draft. Bypass and routing edits stay pending until this succeeds.");
    for (auto* combo : { &layoutSelector, &inputSelector, &pluginInputSelector, &pluginOutputSelector, &stageSelector })
    { addAndMakeVisible (*combo); ui::styleComboBox (*combo); }
    stageSelector.addItem (juce::String::fromUTF8("소스 입력 → VST 입력"), 1);
    stageSelector.addItem (juce::String::fromUTF8("VST 출력 → 가상 채널"), 2);
    stageSelector.onChange = [this] { if (! updating) setPluginInputStage (stageSelector.getSelectedId() == 1); };
    int layoutIndex=0;
    for (const auto& layout : standardLayouts())
    {
        const auto kind=(LayoutKind)layoutIndex++;
        if(kind==LayoutKind::mono||kind==LayoutKind::stereoRear||kind==LayoutKind::stereoLeft||kind==LayoutKind::stereoRight
            ||kind==LayoutKind::monoRear||kind==LayoutKind::monoLeft||kind==LayoutKind::monoRight)continue;
        layoutSelector.addItem (juce::String (layout.label), (int)kind + 1);
    }
    for (int i = 1; i <= 16; ++i) inputSelector.addItem (juce::String (i), i);
    for (int i = 1; i <= 32; ++i)
    { pluginInputSelector.addItem (juce::String (i), i); pluginOutputSelector.addItem (juce::String (i), i); }
    for (auto* button : { &pluginBrowse, &pluginRemove, &pluginEditor, &applyButton,
                         &impulseBrowse, &impulseClear, &disconnectButton, &portMapping })
        addAndMakeVisible (*button);
    for (auto* button : { &pluginBrowse, &pluginEditor, &impulseBrowse, &portMapping })
        ui::styleSecondaryButton (*button);
    for (auto* button : { &pluginRemove, &impulseClear, &disconnectButton })
        ui::styleDangerButton (*button);
    ui::stylePrimaryButton (applyButton);
    pluginRemove.setTooltip (juce::String::fromUTF8("이 업믹스 구성에서 선택한 VST3 연결을 해제합니다. 플러그인 파일은 유지됩니다."));
    impulseClear.setTooltip (juce::String::fromUTF8("선택 경로의 FIR 배정을 해제하고 직접 경로를 사용합니다. WAV 파일은 유지됩니다."));
    disconnectButton.setTooltip (juce::String::fromUTF8("선택한 행렬 경로만 연결 해제합니다."));
    impulseBrowse.setComponentID("upmix.chooseFir");
    applyButton.setComponentID("upmix.apply");
    pluginEditor.setComponentID("upmix.openEditor");
    portMapping.setComponentID("upmix.mapPorts916");
    portMapping.setTooltip("Requires virtual layout 9.1.6, 16 host output ports, a selected VST3 and Input Source -> BUS1 not bypassed. Maps host outputs 1-16 to FL FR FC LFE SL SR BL BR FWL FWR TFL TFR TML TMR TBL TBR. Verify content using the plugin's Channel test; host port numbers may differ from the plugin's internal order. No plugin content order is detected. Replaces all visible B routes, gains and FIR assignments with unity/direct routes and prepares the change automatically.");
    portMapping.onClick=[this]{mapPortsTo916();};
    addAndMakeVisible (polarityButton);
    addAndMakeVisible (viewport);
    viewport.setViewedComponent (grid.get(), false);
    viewport.setScrollBarsShown (true, true);
    viewport.setScrollOnDragMode (juce::Viewport::ScrollOnDragMode::never);
    addAndMakeVisible (inputViewport);
    inputViewport.setViewedComponent (inputGrid.get(), false);
    inputViewport.setScrollBarsShown (true, true);
    inputViewport.setScrollOnDragMode (juce::Viewport::ScrollOnDragMode::never);
    inputViewport.setComponentID ("upmix.inputMatrix");
    viewport.setComponentID ("upmix.outputMatrix");
    addAndMakeVisible (gainSlider);
    gainSlider.setSliderStyle (juce::Slider::LinearHorizontal);
    gainSlider.setTextBoxStyle (juce::Slider::TextBoxRight, false, 74, 25);
    gainSlider.setRange (-60.0, 12.0, 0.1); gainSlider.setTextValueSuffix (" dB");
    gainSlider.setScrollWheelEnabled (false); ui::styleSliderTextBox (gainSlider);
    addAndMakeVisible (impulseChannelSlider);
    impulseChannelSlider.setSliderStyle (juce::Slider::IncDecButtons);
    impulseChannelSlider.setTextBoxStyle (juce::Slider::TextBoxLeft, false, 46, 25);
    impulseChannelSlider.setRange (1.0, 1024.0, 1.0); impulseChannelSlider.setScrollWheelEnabled (false);
    ui::styleSliderTextBox (impulseChannelSlider);
    instructionLabel.setText (juce::String::fromUTF8("입력·채널 배분에서 경로를 편집하세요. 변경은 자동 준비됩니다."), juce::dontSendNotification);
    statusLabel.setJustificationType (juce::Justification::topLeft);
    selectionLabel.setComponentID("upmix.selection");
    statusLabel.setMinimumHorizontalScale (0.85f);
    pluginPathLabel.setTooltip ("VST3 loads outside the audio callback; requested bus counts must be supported by the plugin.");
    layoutSelector.onChange = [this] { if (! updating) setVirtualLayout ((LayoutKind) (layoutSelector.getSelectedId() - 1)); };
    inputSelector.onChange = [this] { if (! updating) setSourceInputCount (inputSelector.getSelectedId()); };
    pluginInputSelector.onChange = [this] { if (! updating) setPluginBusCounts (pluginInputSelector.getSelectedId(), configuration.pluginOutputChannels); };
    pluginOutputSelector.onChange = [this] { if (! updating) setPluginBusCounts (configuration.pluginInputChannels, pluginOutputSelector.getSelectedId()); };
    pluginBrowse.onClick = [this] { choosePlugin(); };
    pluginRemove.onClick = [this] { setPluginFile ({}); };
    pluginEditor.onClick = [this] { if (onPluginEditor) onPluginEditor(); };
    applyButton.onClick = [this] { if (onApply) onApply(); };
    applyButton.setVisible (false);
    routingOnlyButton.setVisible(false);
    inputSelector.setEnabled(false);
    gainSlider.onValueChange = [this]
    {
        if (updating) return;
        if (pluginInputStage)
        {
            float gain = 1.0f; getPluginInputRoute (selectedInput, selectedPluginInput, gain);
            setPluginInputGain (selectedInput, selectedPluginInput,
                (gain < 0.0f ? -1.0f : 1.0f) * juce::Decibels::decibelsToGain ((float) gainSlider.getValue()));
            return;
        }
        const auto* cell = findCell (selectedInput, selectedDestination);
        const auto sign = cell != nullptr && cell->gain < 0.0f ? -1.0f : 1.0f;
        setCellGain (selectedInput, selectedDestination, sign * juce::Decibels::decibelsToGain ((float) gainSlider.getValue()));
    };
    polarityButton.onClick = [this]
    {
        if (updating) return;
        if (pluginInputStage)
        {
            float gain = 0.0f;
            if (getPluginInputRoute (selectedInput, selectedPluginInput, gain))
                setPluginInputGain (selectedInput, selectedPluginInput, std::abs (gain) * (polarityButton.getToggleState() ? -1.0f : 1.0f));
            return;
        }
        if (const auto* cell = findCell (selectedInput, selectedDestination))
            setCellGain (selectedInput, selectedDestination, std::abs (cell->gain) * (polarityButton.getToggleState() ? -1.0f : 1.0f));
    };
    impulseChannelSlider.onValueChange = [this]
    {
        if (updating) return;
        if (const auto* cell = findCell (selectedInput, selectedDestination))
            setCellImpulse (selectedInput, selectedDestination, cell->impulseFile, (int) impulseChannelSlider.getValue() - 1);
    };
    impulseBrowse.onClick = [this] { chooseImpulse (selectedInput, selectedDestination); };
    impulseClear.onClick = [this] { setCellImpulse (selectedInput, selectedDestination, {}, 0); };
    disconnectButton.onClick = [this] { if (pluginInputStage) setPluginInputRoute (selectedInput, selectedPluginInput, false); else setRoute (selectedInput, selectedDestination, false); };
    refreshFromConfiguration();
    // Mix is the sole routing editor. Keep these widgets alive for legacy
    // state/accessors, but do not expose a second copy of either matrix here.
    for (auto* component : std::initializer_list<juce::Component*>
         { &inputViewport, &viewport, &inputHeading, &outputHeading,
           &selectionLabel, &gainSlider, &gainLabel, &polarityButton,
           &disconnectButton, &impulseBrowse, &impulseClear,
           &impulseChannelSlider, &impulseChannelLabel, &impulsePathLabel,
           &instructionLabel })
        component->setVisible (false);
}

UpmixComponent::~UpmixComponent()
{
    fileChooser.reset();
    viewport.setViewedComponent (nullptr, false);
    inputViewport.setViewedComponent (nullptr, false);
}

int UpmixComponent::getVisibleInputCount() const noexcept
{
    return usesUpmixPlugin (configuration) && ! pluginInputStage ? juce::jlimit (1, 32, configuration.pluginOutputChannels)
                                                : juce::jlimit (1, 16, configuration.inputCount);
}

MatrixCell* UpmixComponent::findCell (int input, const std::string& id)
{
    for (auto& cell : configuration.matrix)
        if (cell.input == input && cell.destinationId == id) return &cell;
    return nullptr;
}
const MatrixCell* UpmixComponent::findCell (int input, const std::string& id) const
{
    for (const auto& cell : configuration.matrix)
        if (cell.input == input && cell.destinationId == id) return &cell;
    return nullptr;
}
bool UpmixComponent::validEdit (int input, const std::string& id) const
{
    return input >= 0 && input < (usesUpmixPlugin (configuration) ? configuration.pluginOutputChannels : configuration.inputCount) && findChannel (makeLayout (configuration.virtualLayout), id) >= 0;
}
bool UpmixComponent::setRoute (int input, const std::string& id, bool connected, float initialGain)
{
    if (! validEdit (input, id) || (connected && (! std::isfinite (initialGain) || std::abs (initialGain) > 4.0f))) return false;
    auto* cell = findCell (input, id);
    if (connected == (cell != nullptr)) return true;
    if (connected)
    {
        if (configuration.matrix.size() >= 1024) return false;
        configuration.matrix.push_back ({ input, id, initialGain, {}, 0 });
    }
    else configuration.matrix.erase (std::remove_if (configuration.matrix.begin(), configuration.matrix.end(),
        [&] (const auto& value) { return value.input == input && value.destinationId == id; }), configuration.matrix.end());
    edited(); return true;
}
bool UpmixComponent::setCellGain (int input, const std::string& id, float gain)
{
    if (! validEdit (input, id) || ! std::isfinite (gain) || gain < -4.0f || gain > 4.0f) return false;
    if (auto* cell = findCell (input, id)) cell->gain = gain;
    else
    {
        if (configuration.matrix.size() >= 1024) return false;
        configuration.matrix.push_back ({ input, id, gain, {}, 0 });
    }
    edited(); return true;
}
bool UpmixComponent::setCellImpulse (int input, const std::string& id, const juce::String& path, int channel)
{
    if (! validEdit (input, id) || channel < 0 || channel > 1023) return false;
    if (auto* cell = findCell (input, id)) { cell->impulseFile = path; cell->impulseChannel = channel; }
    else
    {
        if (configuration.matrix.size() >= 1024) return false;
        configuration.matrix.push_back ({ input, id, 1.0f, path, channel });
    }
    edited(); return true;
}
bool UpmixComponent::validPluginInputEdit (int input, int output) const
{
    return usesUpmixPlugin (configuration) && input >= 0 && input < configuration.inputCount
        && output >= 0 && output < configuration.pluginInputChannels;
}
bool UpmixComponent::getPluginInputRoute (int input, int output, float& gain) const
{
    gain = 0.0f;
    if (! validPluginInputEdit (input, output)) return false;
    if (! configuration.pluginInputRoutingExplicit)
    {
        if (input != output) return false;
        gain = 1.0f; return true;
    }
    for (const auto& route : configuration.pluginInputRoutes)
        if (route.input == input && route.output == output) { gain = route.gain; return true; }
    return false;
}
void UpmixComponent::materializePluginInputRoutes()
{
    if (configuration.pluginInputRoutingExplicit) return;
    configuration.pluginInputRoutes.clear();
    for (int channel = 0; channel < std::min (configuration.inputCount, configuration.pluginInputChannels); ++channel)
        configuration.pluginInputRoutes.push_back ({ channel, channel, 1.0f });
    configuration.pluginInputRoutingExplicit = true;
}
bool UpmixComponent::setPluginInputRoute (int input, int output, bool connected, float initialGain)
{
    if (! validPluginInputEdit (input, output) || (connected && (! std::isfinite (initialGain) || std::abs (initialGain) > 4.0f))) return false;
    float gain = 0.0f;
    if (getPluginInputRoute (input, output, gain) == connected) return true;
    materializePluginInputRoutes();
    if (connected) configuration.pluginInputRoutes.push_back ({ input, output, initialGain });
    else configuration.pluginInputRoutes.erase (
        std::remove_if (configuration.pluginInputRoutes.begin(), configuration.pluginInputRoutes.end(),
            [=] (const auto& route) { return route.input == input && route.output == output; }),
        configuration.pluginInputRoutes.end());
    edited(); return true;
}
bool UpmixComponent::setPluginInputGain (int input, int output, float gain)
{
    if (! validPluginInputEdit (input, output) || ! std::isfinite (gain) || std::abs (gain) > 4.0f) return false;
    materializePluginInputRoutes();
    for (auto& route : configuration.pluginInputRoutes)
        if (route.input == input && route.output == output) { route.gain = gain; edited(); return true; }
    configuration.pluginInputRoutes.push_back ({ input, output, gain });
    edited(); return true;
}
void UpmixComponent::setPluginInputStage (bool inputStage)
{
    pluginInputStage = inputStage && usesUpmixPlugin (configuration);
    selectedInput = -1; selectedDestination.clear(); selectedPluginInput = -1;
    refreshFromConfiguration();
}
void UpmixComponent::selectPluginInputCell (int input, int output)
{
    if (! validPluginInputEdit (input, output)) return;
    if (! pluginInputStage) setPluginInputStage (true);
    selectedInput = input; selectedPluginInput = output;
    updateSelectionControls(); grid->repaint(); inputGrid->repaint();
}
void UpmixComponent::showPluginInputMenu (int input, int output)
{
    float gain = 0.0f;
    const auto connected = getPluginInputRoute (input, output, gain);
    juce::PopupMenu menu;
    menu.addItem (1, connected ? "Gain: 0 dB" : "Connect at 0 dB");
    menu.addItem (2, "Gain: -3 dB"); menu.addItem (3, "Gain: -6 dB");
    menu.addItem (4, "Invert polarity", connected, gain < 0.0f);
    menu.addItem (7, juce::String::fromUTF8("연결 해제"), connected);
    const juce::Component::SafePointer<UpmixComponent> safe (this);
    menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (inputGrid.get()), [safe, input, output] (int choice)
    {
        if (safe == nullptr) return;
        float current = 0.0f;
        const auto exists = safe->getPluginInputRoute (input, output, current);
        if (choice >= 1 && choice <= 3)
            safe->setPluginInputGain (input, output, (current < 0.0f ? -1.0f : 1.0f)
                * juce::Decibels::decibelsToGain ((float) (-3 * (choice - 1))));
        else if (choice == 4 && exists) safe->setPluginInputGain (input, output, -current);
        else if (choice == 7) safe->setPluginInputRoute (input, output, false);
    });
}
void UpmixComponent::setVirtualLayout (LayoutKind kind)
{
    if (makeLayout (kind).channels.empty() || configuration.virtualLayout == kind) return;
    configuration.virtualLayout = kind; edited();
}
void UpmixComponent::setSourceInputCount (int count)
{
    if (count < 1 || count > 16 || configuration.inputCount == count) return;
    configuration.inputCount = count; edited();
}
void UpmixComponent::setPluginFile (const juce::String& path)
{
    auto normalized = path;
    if (path.isNotEmpty() && juce::File::isAbsolutePath (path))
    {
        auto candidate = juce::File (path);
        // Windows bundles may contain another .vst3 module: prefer the outer package.
        for (;;)
        {
            if (candidate.hasFileExtension (".vst3")) normalized = candidate.getFullPathName();
            const auto parent = candidate.getParentDirectory();
            if (parent == candidate) break;
            candidate = parent;
        }
    }
    if (configuration.pluginPath == normalized) return;
    configuration.pluginPath = normalized;
    if (normalized.isNotEmpty() && configuration.upmixMode != UpmixMode::bypass)
        configuration.upmixMode = UpmixMode::vst3;
    else if (normalized.isEmpty() && configuration.upmixMode == UpmixMode::vst3)
        configuration.upmixMode = lastActiveMode = UpmixMode::routingOnly;
    configuration.pluginIdentifier.clear(); configuration.pluginStateBase64.clear();
    pluginInputNames.clear(); pluginOutputNames.clear(); edited();
}
void UpmixComponent::setBypassed (bool bypassed)
{
    if(isUpmixBypassed(configuration)==bypassed)return;
    if(configuration.upmixMode==UpmixMode::bypass)
        configuration.upmixMode=configuration.pluginPath.isNotEmpty()?UpmixMode::vst3:UpmixMode::routingOnly;
    configuration.upmixBypassed=bypassed;
    lastActiveMode=configuration.upmixMode;
    edited();
}

void UpmixComponent::setRoutingOnly (bool enabled)
{
    const auto mode = enabled ? UpmixMode::routingOnly
        : configuration.pluginPath.isNotEmpty() ? UpmixMode::vst3 : UpmixMode::routingOnly;
    if (configuration.upmixMode == mode) return;
    configuration.upmixMode = mode;
    lastActiveMode = mode;
    edited();
}
void UpmixComponent::setPluginBusCounts (int inputs, int outputs)
{
    if (inputs < 1 || inputs > 32 || outputs < 1 || outputs > 32
        || (configuration.pluginInputChannels == inputs && configuration.pluginOutputChannels == outputs)) return;
    configuration.pluginInputChannels = inputs; configuration.pluginOutputChannels = outputs; edited();
}
void UpmixComponent::setPluginChannelNames (juce::StringArray inputs, juce::StringArray outputs)
{
    pluginInputNames = std::move (inputs); pluginOutputNames = std::move (outputs); refreshFromConfiguration();
}
juce::String UpmixComponent::getPluginPortLabel(bool inputPort,int port) const
{
    const int count=inputPort?configuration.pluginInputChannels:configuration.pluginOutputChannels;
    return port>=0&&port<count?juce::String(inputPort?"Host in ":"Host out ")+juce::String(port+1):juce::String();
}
juce::String UpmixComponent::getPluginPortTooltip(bool inputPort,int port) const
{
    const auto label=getPluginPortLabel(inputPort,port);if(label.isEmpty())return {};
    const auto& names=inputPort?pluginInputNames:pluginOutputNames;
    return label+"\nHost-reported name (metadata): "+(port<names.size()?names[port]:"not reported")
        +"\nThis name does not establish the audio content. Host buffer ports can differ from the plugin's internal channel numbers. Verify the numbered route with the plugin's Channel test.";
}
bool UpmixComponent::canMapPortsTo916() const noexcept
{
    return configuration.virtualLayout==LayoutKind::atmos916&&configuration.pluginOutputChannels==16
        &&usesUpmixPlugin (configuration);
}
bool UpmixComponent::mapPortsTo916()
{
    if(!canMapPortsTo916())return false;
    // Explicit host-buffer port -> virtual row order. This does not establish
    // the plugin's content order or its internal VST wire-channel numbering.
    static constexpr const char* destinations[]{"FL","FR","FC","LFE","SL","SR","BL","BR",
        "FWL","FWR","TFL","TFR","TML","TMR","TBL","TBR"};
    const auto visible=makeLayout(LayoutKind::atmos916);
    auto next=configuration.matrix;
    next.erase(std::remove_if(next.begin(),next.end(),[&](const auto& cell)
        {return cell.input>=0&&cell.input<16&&findChannel(visible,cell.destinationId)>=0;}),next.end());
    if(next.size()+16>1024)return false;
    for(int port=0;port<16;++port)next.push_back({port,destinations[port],1.0f,{},0});
    configuration.matrix=std::move(next);
    pluginInputStage=false;
    selectedInput=-1;selectedDestination.clear();selectedPluginInput=-1;
    edited();
    statusLabel.setText("Host ports 1-16 -> 9.1.6: visible B routes reset to unity/direct. Preparing the change.\nVerify content using the plugin's Channel test. "+statusLabel.getText(),juce::dontSendNotification);
    statusLabel.setTooltip(statusLabel.getText());return true;
}
void UpmixComponent::selectCell (int input, const std::string& id)
{
    if (! validEdit (input, id)) return;
    if (pluginInputStage) setPluginInputStage (false);
    selectedInput = input; selectedDestination = id; updateSelectionControls(); grid->repaint();
}
void UpmixComponent::edited()
{
    refreshFromConfiguration();
    if (onEdited) onEdited();
}
void UpmixComponent::refreshFromConfiguration()
{
    const juce::ScopedValueSetter<bool> guard (updating, true);
    layoutSelector.setSelectedId ((int) configuration.virtualLayout + 1, juce::dontSendNotification);
    inputSelector.setSelectedId (configuration.inputCount, juce::dontSendNotification);
    pluginInputSelector.setSelectedId (configuration.pluginInputChannels, juce::dontSendNotification);
    pluginOutputSelector.setSelectedId (configuration.pluginOutputChannels, juce::dontSendNotification);
    const auto plugin = usesUpmixPlugin (configuration);
    const bool bypassed = isUpmixBypassed(configuration);
    portMapping.setEnabled(canMapPortsTo916());
    bypassButton.setToggleState (bypassed, juce::dontSendNotification);
    routingOnlyButton.setToggleState (configuration.upmixMode == UpmixMode::routingOnly, juce::dontSendNotification);
    routingOnlyButton.setEnabled (! bypassed);
    stageSelector.setVisible (false); stageLabel.setVisible (false);
    inputGrid->setEnabled (! bypassed && plugin); grid->setEnabled (! bypassed);
    inputViewport.setAlpha (bypassed ? 0.45f : 1.0f); viewport.setAlpha (bypassed ? 0.45f : 1.0f);
    if (! plugin) pluginInputStage = false;
    stageSelector.changeItemText (2, plugin ? juce::String::fromUTF8("VST 출력 → 가상 채널") : "Source inputs -> virtual channels");
    stageSelector.setItemEnabled (1, plugin);
    stageSelector.setSelectedId (pluginInputStage ? 1 : 2, juce::dontSendNotification);
    stageSelector.setEnabled (plugin);
    instructionLabel.setText ("Routing is edited in Mix; changes prepare and install automatically.", juce::dontSendNotification);
    pluginPathLabel.setText (configuration.pluginPath.isNotEmpty() ? configuration.pluginPath : "No VST3: routing matrix", juce::dontSendNotification);
    pluginInputSelector.setEnabled (plugin); pluginOutputSelector.setEnabled (plugin);
    pluginEditor.setEnabled (plugin); pluginRemove.setEnabled (plugin);
    pluginInputSelector.setTooltip ("Requested number of VST3 input ports. Host-reported names (metadata only): "+pluginInputNames.joinIntoString (", "));
    pluginOutputSelector.setTooltip ("Requested number of VST3 output ports. Host-reported names (metadata only): "+pluginOutputNames.joinIntoString (", "));
    const auto layout = makeLayout (configuration.virtualLayout);
    const auto count = plugin ? configuration.pluginOutputChannels : configuration.inputCount;
    int active = 0, inactive = 0, fir = 0;
    std::vector<double> rowSums (layout.channels.size(), 0.0);
    std::vector<bool> hasSource ((size_t) count, false), hasDestination (layout.channels.size(), false);
    for (const auto& cell : configuration.matrix)
    {
        const auto row = findChannel (layout, cell.destinationId);
        if (row < 0 || cell.input < 0 || cell.input >= count) { ++inactive; continue; }
        ++active; hasSource[(size_t) cell.input] = true; hasDestination[(size_t) row] = true;
        if (cell.impulseFile.isNotEmpty()) ++fir;
        else rowSums[(size_t) row] += std::abs ((double) cell.gain);
    }
    const auto sum = rowSums.empty() ? 0.0 : *std::max_element (rowSums.begin(), rowSums.end());
    juce::String status = juce::String (active) + " active routes; " + juce::String (inactive) + " retained outside this view. "
        + juce::String ((int) std::count (hasSource.begin(), hasSource.end(), false)) + " unused sources; "
        + juce::String ((int) std::count (hasDestination.begin(), hasDestination.end(), false)) + " unconnected virtual channels.\n";
    status += "Direct-route coherent sum: " + juce::String (sum, 2) + "x";
    if (sum > 1.0) status += " (" + juce::String (20.0 * std::log10 (sum), 1) + " dB headroom required).";
    else status += ".";
    if (fir > 0) status += " FIR paths are excluded from this estimate; their gain depends on the loaded response.";
    if (pluginInputStage)
    {
        int routeCount = 0; double maxSum = 0.0;
        for (int out = 0; out < configuration.pluginInputChannels; ++out)
        {
            double sumGain = 0.0;
            for (int in = 0; in < configuration.inputCount; ++in)
            {
                float gain = 0.0f;
                if (getPluginInputRoute (in, out, gain)) { ++routeCount; sumGain += std::abs ((double) gain); }
            }
            maxSum = std::max (maxSum, sumGain);
        }
        status = juce::String (routeCount) + " source -> VST input routes. "
            + (configuration.pluginInputRoutingExplicit ? "Custom routing." : "Default one-to-one routing.")
            + "\nMaximum coherent input sum: " + juce::String (maxSum, 2) + "x. VST outputs have a separate routing matrix.";
    }
    statusLabel.setText (status, juce::dontSendNotification); statusLabel.setTooltip (status);
    if (bypassed)
    {
        juce::StringArray mapping;
        for (int i=0;i<std::min(configuration.inputCount,(int)layout.channels.size());++i)
            mapping.add (juce::String(i+1)+"="+juce::String(layout.channels[(size_t)i].id));
        statusLabel.setText ("Upmix BYPASSED. Direct input is audible; prepared processing stays warm for instant return.\nRetained input-stage latency. Direct source order: "+mapping.joinIntoString(", ")+". Installing automatically.", juce::dontSendNotification);
    }
    else if (! plugin)
        statusLabel.setText ((configuration.upmixMode==UpmixMode::legacyRouting
            ? "Direct Input Source -> BUS1 matrix is active in Mix. Select a VST3 to add plugin processing.\n"
            : configuration.upmixMode==UpmixMode::routingOnly
                ? "Input Source -> BUS1: the direct matrix in Mix is active.\n"
                : "Select a VST3 or bypass Input Source -> BUS1.\n")+status, juce::dontSendNotification);
    statusLabel.setTooltip (statusLabel.getText());
    instructionLabel.setText ("Edit both host matrices in Mix. Plugin-internal channel numbers may differ; verify them with the plugin's Channel test.", juce::dontSendNotification);
    outputHeading.setText (!plugin ? "Input -> BUS1" : "VST3 host outputs -> BUS1", juce::dontSendNotification);
    grid->refresh(); inputGrid->refresh(); updateSelectionControls();
}
void UpmixComponent::updateSelectionControls()
{
    const juce::ScopedValueSetter<bool> guard (updating, true);
    if (isUpmixBypassed(configuration))
    {
        selectionLabel.setText ("Bypassed: plugin and matrix settings are retained. Uncheck Bypass Upmix to edit routing.", juce::dontSendNotification);
        for (juce::Component* c : std::initializer_list<juce::Component*> { &gainSlider, &polarityButton, &disconnectButton, &impulseBrowse, &impulseClear, &impulseChannelSlider }) c->setEnabled (false);
        return;
    }
    juce::Component* firControls[] { &impulseBrowse, &impulseClear, &impulseChannelSlider, &impulseChannelLabel, &impulsePathLabel };
    for (auto* component : firControls)
        component->setVisible (false);
    if (pluginInputStage)
    {
        const auto visible = validPluginInputEdit (selectedInput, selectedPluginInput);
        float gain = 0.0f;
        const auto connected = visible && getPluginInputRoute (selectedInput, selectedPluginInput, gain);
        const auto destination = getPluginPortLabel(true,selectedPluginInput);
        selectionLabel.setText (visible ? "Selected: Source " + juce::String (selectedInput + 1) + " -> " + destination
            : "Select a source -> VST input cell to edit gain and polarity.", juce::dontSendNotification);
        selectionLabel.setTooltip(visible?getPluginPortTooltip(true,selectedPluginInput):juce::String());
        gainSlider.setEnabled (connected); polarityButton.setEnabled (connected); disconnectButton.setEnabled (connected);
        gainSlider.setValue (connected ? juce::Decibels::gainToDecibels (std::abs (gain), -60.0f) : 0.0f, juce::dontSendNotification);
        polarityButton.setToggleState (connected && gain < 0.0f, juce::dontSendNotification);
        return;
    }
    const auto visible = validEdit (selectedInput, selectedDestination);
    const auto* cell = visible ? findCell (selectedInput, selectedDestination) : nullptr;
    const bool plugin=usesUpmixPlugin (configuration);
    selectionLabel.setText (visible ? "Selected: " + (plugin?getPluginPortLabel(false,selectedInput):"Source "+juce::String(selectedInput+1)) + " -> " + juce::String (selectedDestination)
                                    : "Select a matrix cell to edit its gain and FIR.", juce::dontSendNotification);
    selectionLabel.setTooltip(visible&&plugin?getPluginPortTooltip(false,selectedInput):juce::String());
    gainSlider.setEnabled (cell != nullptr); polarityButton.setEnabled (cell != nullptr);
    impulseBrowse.setEnabled (visible); impulseClear.setEnabled (cell != nullptr && cell->impulseFile.isNotEmpty());
    disconnectButton.setEnabled (cell != nullptr);
    impulseChannelSlider.setEnabled (cell != nullptr && cell->impulseFile.isNotEmpty());
    gainSlider.setValue (cell == nullptr ? 0.0 : juce::Decibels::gainToDecibels (std::abs (cell->gain), -60.0f), juce::dontSendNotification);
    polarityButton.setToggleState (cell != nullptr && cell->gain < 0.0f, juce::dontSendNotification);
    impulseChannelSlider.setValue (cell == nullptr ? 1 : cell->impulseChannel + 1, juce::dontSendNotification);
    impulsePathLabel.setText (cell != nullptr && cell->impulseFile.isNotEmpty() ? cell->impulseFile : "Direct path (one-tap gain)", juce::dontSendNotification);
    impulsePathLabel.setTooltip (impulsePathLabel.getText());
}
void UpmixComponent::showCellMenu (int input, const std::string& id)
{
    juce::PopupMenu menu;
    const auto* cell = findCell (input, id);
    menu.addItem (1, cell == nullptr ? "Connect at 0 dB" : "Gain: 0 dB");
    menu.addItem (2, "Gain: -3 dB"); menu.addItem (3, "Gain: -6 dB");
    menu.addItem (4, "Invert polarity", cell != nullptr, cell != nullptr && cell->gain < 0.0f);
    menu.addItem (5, "Choose FIR channel...");
    menu.addItem (6, "Use direct path", cell != nullptr && cell->impulseFile.isNotEmpty());
    menu.addItem (7, juce::String::fromUTF8("연결 해제"), cell != nullptr);
    const juce::Component::SafePointer<UpmixComponent> safe (this);
    menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (grid.get()), [safe, input, id] (int choice)
    {
        if (safe == nullptr) return;
        const auto* selected = safe->findCell (input, id);
        const auto sign = selected != nullptr && selected->gain < 0.0f ? -1.0f : 1.0f;
        if (choice >= 1 && choice <= 3) safe->setCellGain (input, id, sign * juce::Decibels::decibelsToGain ((float) (-3 * (choice - 1))));
        else if (choice == 4 && selected != nullptr) safe->setCellGain (input, id, -selected->gain);
        else if (choice == 5) safe->chooseImpulse (input, id);
        else if (choice == 6) safe->setCellImpulse (input, id, {}, 0);
        else if (choice == 7) safe->setRoute (input, id, false);
    });
}
void UpmixComponent::chooseImpulse (int input, const std::string& id)
{
    if (! validEdit (input, id) || fileChooser != nullptr) return;
    const auto* cell = findCell (input, id);
    fileChooser = std::make_unique<juce::FileChooser> (juce::String::fromUTF8("임펄스 응답 선택 (채널은 아래에서 선택)"),
        cell != nullptr && cell->impulseFile.isNotEmpty() ? juce::File (cell->impulseFile) : juce::File(), "*.wav;*.aif;*.aiff;*.flac");
    const juce::Component::SafePointer<UpmixComponent> safe (this);
    fileChooser->launchAsync (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
        [safe, input, id] (const juce::FileChooser& chooser)
        {
            if (safe == nullptr) return;
            const auto result = chooser.getResult();
            safe->fileChooser.reset();
            if (safe != nullptr && result != juce::File()) safe->setCellImpulse (input, id, result.getFullPathName(), 0);
        });
}
void UpmixComponent::choosePlugin()
{
    if (fileChooser != nullptr) return;
    fileChooser = std::make_unique<juce::FileChooser> ("Choose a VST3 plugin", configuration.pluginPath.isNotEmpty()
        ? juce::File (configuration.pluginPath) : juce::File(), "*.vst3");
    const juce::Component::SafePointer<UpmixComponent> safe (this);
    fileChooser->launchAsync (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles
                            | juce::FileBrowserComponent::canSelectDirectories,
        [safe] (const juce::FileChooser& chooser)
        {
            if (safe == nullptr) return;
            const auto result = chooser.getResult(); safe->fileChooser.reset();
            if (safe != nullptr && result != juce::File()) safe->setPluginFile (result.getFullPathName());
        });
}
void UpmixComponent::paint (juce::Graphics& g)
{
    g.fillAll (ui::bodyColour());
    ui::paintCard (g, getLocalBounds().reduced (6));
}
void UpmixComponent::resized()
{
    const bool compact = getHeight() < 650;
    auto area = getLocalBounds().reduced (compact ? 10 : 18);
    auto row = area.removeFromTop (32);
    applyButton.setBounds ({});
    bypassButton.setBounds (row.removeFromRight (260));
    routingOnlyButton.setBounds ({});
    titleLabel.setBounds (row);
    workflowLabel.setVisible (! compact);
    workflowLabel.setBounds (area.removeFromTop (compact ? 0 : 40));
    titleLabel.setTooltip (workflowLabel.getText());
    area.removeFromTop (compact ? 2 : 7);
    row = area.removeFromTop (28);
    layoutLabel.setBounds (row.removeFromLeft (110));
    inputSelector.setBounds (row.removeFromRight (64)); inputLabel.setBounds (row.removeFromRight (94));
    row.removeFromRight (10); layoutSelector.setBounds (row);
    area.removeFromTop (compact ? 2 : 7);
    row = area.removeFromTop (28);
    pluginLabel.setBounds (row.removeFromLeft (108));
    pluginEditor.setBounds (row.removeFromRight (102)); row.removeFromRight (6);
    pluginRemove.setBounds (row.removeFromRight (78)); row.removeFromRight (6);
    pluginBrowse.setBounds (row.removeFromLeft (112)); pluginPathLabel.setBounds (row);
    area.removeFromTop (compact ? 2 : 6);
    row = area.removeFromTop (26);
    pluginBusLabel.setBounds (row.removeFromLeft (190));
    pluginInputSelector.setBounds (row.removeFromLeft (68)); row.removeFromLeft (8);
    pluginOutputSelector.setBounds (row.removeFromLeft (68));
    portMapping.setBounds(row.removeFromRight(230));
    area.removeFromTop (compact ? 2 : 6);
    instructionLabel.setVisible (false);
    instructionLabel.setBounds (area.removeFromTop (compact ? 0 : 42));
    auto bottom = area.removeFromBottom (compact ? 110 : 148);
    statusLabel.setBounds (bottom.removeFromBottom (compact ? 30 : 55));
    selectionLabel.setBounds (bottom.removeFromTop (compact ? 22 : 25));
    row = bottom.removeFromTop (compact ? 26 : 28);
    gainLabel.setBounds (row.removeFromLeft (44));
    disconnectButton.setBounds (row.removeFromRight (106));
    polarityButton.setBounds (row.removeFromRight (86)); gainSlider.setBounds (row);
    bottom.removeFromTop (5); row = bottom.removeFromTop (27);
    impulseBrowse.setBounds (row.removeFromLeft (102)); row.removeFromLeft (5);
    impulseClear.setBounds (row.removeFromLeft (66));
    impulseChannelSlider.setBounds (row.removeFromRight (86));
    impulseChannelLabel.setBounds (row.removeFromRight (82)); impulsePathLabel.setBounds (row);
    area.removeFromBottom (8);
    // Two independent viewports keep both matrices visible at every width.
    // Stack at narrow widths, place side by side when each grid has useful space.
    const bool sideBySide = getWidth() >= 1250 || compact;
    auto first = sideBySide ? area.removeFromLeft ((area.getWidth()-12)/2)
                           : area.removeFromTop (std::min ((area.getHeight()-12)/2, inputGrid->getHeight()+40));
    if (sideBySide) area.removeFromLeft (12); else area.removeFromTop (12);
    inputHeading.setBounds (first.removeFromTop (26)); inputViewport.setBounds (first);
    outputHeading.setBounds (area.removeFromTop (26)); viewport.setBounds (area);
}
}
