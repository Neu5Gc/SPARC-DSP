#pragma once
#include "JuceIncludes.h"
#include "Xtc/SharedDummyHead/SharedTrackingModel.h"
#include <cstdint>
#include <optional>
namespace xtc
{
// Display-only message-thread snapshot; MainComponent retains renderer ownership.
struct HeadTrackingMonitorProcessingState
{
    juce::String modeName;
    juce::String detail;
    juce::String alignmentDetail;
    juce::String headroomDetail;
    bool trackingMode = false;
    bool continuousRotation = false;
    bool measuredYaw = false;
    bool poseAdaptiveXtc = false;
    bool sharedTrackingMode = false;
    bool listenerSetupAvailable = false;
    shared_dummy_head::TrackingSettings listenerSettings;
    bool filtersReady = false;
    bool bankStale = false;
    bool bypassed = true;
    bool transitioning = false;
    int audibleCell = -1;
    int pendingCell = -1;
    std::uint64_t bankGeneration = 0;
    std::optional<double> normalizedCoordinate;
};
}
