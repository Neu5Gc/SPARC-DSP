#pragma once

#include "JuceIncludes.h"

#include <optional>
#include <vector>

namespace xtc::measurement_ui
{
struct MeasurementLiveChannel
{
    juce::String name;
    juce::Colour colour;
};

struct MeasurementLiveLevel
{
    float rmsDbfs = -90.0f;
    float peakDbfs = -90.0f;
    bool clipped = false;
    /** Optional raw-input RMS converted with a validated microphone
        sensitivity or physical SPL calibrator. Meter bars remain dBFS. */
    std::optional<float> rmsDbSpl;
};

/** UI-thread-only live meter. It intentionally has no audio-thread entry point. */
class MeasurementLiveMonitorComponent final : public juce::Component
{
public:
    MeasurementLiveMonitorComponent();

    void setChannels (std::vector<MeasurementLiveChannel> channels);
    void updateLevels (const std::vector<MeasurementLiveLevel>& levels);
    void clear();
    void setHistoryLength (int points);
    void setNumericReadoutsVisible (bool shouldShow);

    void paint (juce::Graphics&) override;
    void resized() override;

private:
    void rebuildLayout();
    void rebuildPaintCache();

    std::vector<MeasurementLiveChannel> channels;
    std::vector<MeasurementLiveLevel> levels;
    std::vector<std::vector<float>> rmsHistory;
    std::vector<juce::Path> historyPaths;
    std::vector<juce::Rectangle<float>> meterBounds;
    std::vector<juce::Rectangle<float>> channelLabelBounds;
    std::vector<juce::TextLayout> channelLabelLayouts;
    int axisLabelWidth = 0;
    std::vector<juce::Rectangle<float>> numericReadoutBounds;
    int historyLength = 180;
    juce::Rectangle<int> historyBounds;
    bool numericReadoutsVisible = false;
};
} // namespace xtc::measurement_ui
