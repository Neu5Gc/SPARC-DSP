#pragma once

#include "JuceIncludes.h"
#include "Ui/Routing/BusMatrixComponent.h"
#include <functional>
#include <memory>
#include <optional>
#include <vector>

namespace xtc
{
class AudioEngine;
class RoutingComponent;
class ChannelPanelComponent;

/** Compact physical-output controls owned by Room Correction. */
class HardwareOutputProcessingComponent final : public juce::Component,
                                                private juce::ChangeListener,
                                                private juce::AsyncUpdater
{
public:
    HardwareOutputProcessingComponent (RoutingComponent&, AudioEngine&);
    ~HardwareOutputProcessingComponent() override;

    int getPreferredContentHeight (int width) const noexcept;
    int getPreferredContentWidth (int availableWidth) const noexcept;
    void paint (juce::Graphics&) override;
    void resized() override;
    void visibilityChanged() override;
    void refreshFromRouting();
    void setHighlightedOutputIndex (int outputIndex);
    void setHighlightedOutputIndices (const std::vector<int>& outputIndices);
    /** Restricts visible strips to the caller's eligible physical output indices.
        An empty list displays no outputs; clearOutputFilter restores all outputs. */
    void setEligibleOutputIndices (const std::vector<int>& outputIndices);
    void clearOutputFilter();
    const std::vector<int>& getDisplayedOutputIndices() const noexcept { return displayedOutputIndices; }
    void setDeviceAction (std::function<void()> action) { deviceSettings.onClick = std::move (action); resized(); }
    std::function<void(int)> onOutputSelected;
    std::function<void()> onPreferredHeightChanged;

private:
    friend struct ToneControlTestAccess;
    friend struct StagedRoomCorrectionTestAccess;
    void changeListenerCallback (juce::ChangeBroadcaster*) override;
    void handleAsyncUpdate() override;
    [[nodiscard]] bool rebuildRowsIfNeeded();
    void refreshHighlights();
    void selectRow(int);
    int selectedRow=0;
    juce::ComboBox selector;
    juce::TextButton previous {juce::String::fromUTF8("↑")}, following {juce::String::fromUTF8("↓")};

    juce::TextButton deviceSettings { juce::String::fromUTF8 ("장치 설정") };
    RoutingComponent& routing;
    AudioEngine& audioEngine;
    std::vector<std::unique_ptr<ChannelPanelComponent>> rows;
    std::vector<int> displayedOutputIndices;
    std::vector<int> highlightedOutputIndices;
    std::optional<std::vector<int>> eligibleOutputIndices;
};

class RoomOutputSettingsComponent final : public juce::Component
{
public:
    RoomOutputSettingsComponent (RoutingComponent&, AudioEngine&);
    int getPreferredContentHeight (int width) const;
    void setPreferredContentSizeChangedCallback (std::function<void()> callback);
    void setStages (std::array<BusMatrixStageSnapshot, 3>);
    std::function<void(const BusMatrixEdit&)> onEdit;
    void resized() override;
    void paint (juce::Graphics&) override;
private:
    BusMatrixComponent matrix;
    std::function<void()> sizeChanged;
};
} // namespace xtc
