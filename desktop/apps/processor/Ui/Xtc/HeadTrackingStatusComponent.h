#pragma once

#include "JuceIncludes.h"

namespace xtc::head_tracking
{
class HeadTrackingService;
}

namespace xtc
{
class HeadTrackingStatusComponent final : public juce::Component
{
public:
    explicit HeadTrackingStatusComponent (head_tracking::HeadTrackingService&);

    [[nodiscard]] int getPreferredHeight (int width) const noexcept;
    void paint (juce::Graphics&) override;
    void resized() override;
    void refreshFromService();

    // This is deliberately display-only. MainComponent owns the mode and
    // renderer lifecycle; the status card merely explains their current state.
    void setSpatialProcessingState (bool headTrackingModeActive,
                                    juce::String detail);

private:
    head_tracking::HeadTrackingService& service;

    juce::Label title { {}, "Head Tracking" };
    juce::Label stateLabel;
    juce::Label sourceLabel;
    juce::Label endpointLabel;
    juce::Label backendDetailLabel;
    juce::Label poseLabel;
    juce::Label packetLabel;
    juce::Label telemetryNotice;
    juce::Label interactionMessage;
    juce::TextButton recenterButton { "Recenter" };
    juce::TextButton clearCenterButton { "Clear Center" };

    bool isHeadTrackingModeActive = false;
    juce::String spatialProcessingDetail;

    void refreshSpatialProcessingNotice();
};
} // namespace xtc
