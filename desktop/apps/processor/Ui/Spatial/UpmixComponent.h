#pragma once

#include "JuceIncludes.h"
#include "Spatialization/SpatialConfiguration.h"
#include <functional>
#include <memory>

namespace xtc::spatial
{
// Message-thread editor only. The owner prepares and installs immutable audio
// graphs after onApply; editing never mutates a running DSP object.
class UpmixComponent final : public juce::Component
{
public:
    explicit UpmixComponent (SpatialConfiguration&);
    ~UpmixComponent() override;
    std::function<void()> onEdited, onApply, onPluginEditor;
    void refreshFromConfiguration();
    void setPluginChannelNames (juce::StringArray inputs, juce::StringArray outputs);
    juce::String getPluginPortLabel (bool inputPort, int zeroBasedPort) const;
    juce::String getPluginPortTooltip (bool inputPort, int zeroBasedPort) const;
    bool mapPortsTo916();
    bool setRoute (int input, const std::string& destinationId, bool connected, float initialGain = 1.0f);
    bool setCellGain (int input, const std::string& destinationId, float linearGain);
    bool setCellImpulse (int input, const std::string& destinationId,
                         const juce::String& path, int channel);
    // Input-stage routes feed VST buses; FIR cells remain in the output stage.
    void setPluginInputStage (bool);
    bool isPluginInputStage() const noexcept { return pluginInputStage; }
    bool setPluginInputRoute (int input, int pluginInput, bool connected, float initialGain = 1.0f);
    bool setPluginInputGain (int input, int pluginInput, float gain);
    bool getPluginInputRoute (int input, int pluginInput, float& gain) const;
    void selectPluginInputCell (int input, int pluginInput);
    void setVirtualLayout (LayoutKind);
    void setSourceInputCount (int);
    void setPluginFile (const juce::String&);
    void setBypassed (bool);
    void setRoutingOnly (bool);
    void setPluginBusCounts (int inputs, int outputs);
    void selectCell (int input, const std::string& destinationId);
    int getVisibleInputCount() const noexcept;
    juce::String getStatusText() const { return statusLabel.getText(); }
    void resized() override;
    void paint (juce::Graphics&) override;

private:
    class MatrixGrid;
    void edited();
    void updateSelectionControls();
    void showCellMenu (int input, const std::string& destinationId);
    void chooseImpulse (int input, const std::string& destinationId);
    void choosePlugin();
    bool validPluginInputEdit (int input, int pluginInput) const;
    void materializePluginInputRoutes();
    void showPluginInputMenu (int input, int pluginInput);
    bool validEdit (int input, const std::string& destinationId) const;
    bool canMapPortsTo916() const noexcept;
    MatrixCell* findCell (int input, const std::string& destinationId);
    const MatrixCell* findCell (int input, const std::string& destinationId) const;
    SpatialConfiguration& configuration;
    std::unique_ptr<MatrixGrid> grid, inputGrid;
    juce::Viewport viewport, inputViewport;
    std::unique_ptr<juce::FileChooser> fileChooser;
    juce::StringArray pluginInputNames, pluginOutputNames;
    bool updating = false, pluginInputStage = false;
    UpmixMode lastActiveMode = UpmixMode::routingOnly;
    int selectedPluginInput = -1;
    int selectedInput = -1;
    std::string selectedDestination;
    juce::Label titleLabel { {}, juce::String::fromUTF8("1. 업믹스") }, layoutLabel { {}, juce::String::fromUTF8("BRIR 채널") }, inputLabel { {}, juce::String::fromUTF8("소스 입력") };
    juce::ComboBox layoutSelector, inputSelector, pluginInputSelector, pluginOutputSelector, stageSelector;
    juce::Label stageLabel { {}, juce::String::fromUTF8("채널 배분 단계") };
    juce::Label inputHeading { {}, juce::String::fromUTF8("A. 소스 입력 → 호스트 입력 (VST3)") }, outputHeading { {}, juce::String::fromUTF8("B. 호스트 출력 (VST3) → 공간 채널") }, workflowLabel;
    juce::Label pluginLabel { {}, juce::String::fromUTF8("외부 VST3") }, pluginBusLabel { {}, juce::String::fromUTF8("요청 버스: 입력 / 출력") };
    juce::Label pluginPathLabel, instructionLabel, statusLabel, selectionLabel, impulsePathLabel;
    juce::TextButton pluginBrowse { juce::String::fromUTF8("VST3 선택") }, pluginRemove { juce::String::fromUTF8("연결 해제") }, pluginEditor { juce::String::fromUTF8("편집기 열기") };
    juce::TextButton portMapping { juce::String::fromUTF8("포트 1–16을 9.1.6에 배정") };
    juce::TextButton applyButton { juce::String::fromUTF8("두 단계 적용") }, impulseBrowse { juce::String::fromUTF8("FIR 선택") }, impulseClear { juce::String::fromUTF8("직접 경로") }, disconnectButton { juce::String::fromUTF8("연결 해제") };
    juce::Label gainLabel { {}, juce::String::fromUTF8("게인") }, impulseChannelLabel { {}, juce::String::fromUTF8("FIR 채널") };
    juce::Slider gainSlider, impulseChannelSlider;
    juce::ToggleButton polarityButton { juce::String::fromUTF8("극성 반전") };
    juce::ToggleButton bypassButton { juce::String::fromUTF8("입력 소스 → BUS1 우회") };
    juce::ToggleButton routingOnlyButton { juce::String::fromUTF8("채널 배분만 사용") };
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (UpmixComponent)
};
}
