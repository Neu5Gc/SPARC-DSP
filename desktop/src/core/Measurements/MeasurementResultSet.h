#pragma once

#include "Measurements/AcousticTimingAnalysis.h"
#include "Measurements/ImpulseWindow.h"
#include "Routing/RoutingModel.h"
#include "JuceIncludes.h"

#include <array>
#include <cstdint>
#include <optional>
#include <vector>

namespace xtc::measurements
{
// Projects predating device response correction captured the neutral chain.
inline bool responseCalibrationMatches(const juce::String& captured, const juce::String& current)
{
    const auto neutral = [](const juce::String& id){return id.isEmpty() || id == "physical-response-v1-neutral";};
    return captured == current || (neutral(captured) && neutral(current));
}

enum class MeasurementTargetDomain
{
    processorInput,
    hardwareOutput
};

enum class MeasurementReceiverRole
{
    leftEar,
    rightEar,
    omnidirectionalMicrophone
};

struct MeasurementTargetKey
{
    MeasurementTargetDomain domain = MeasurementTargetDomain::processorInput;
    int logicalIndex = -1;

    bool operator== (const MeasurementTargetKey&) const noexcept = default;
};

struct MeasurementPathKey
{
    MeasurementTargetKey target;
    MeasurementReceiverRole receiver = MeasurementReceiverRole::leftEar;

    bool operator== (const MeasurementPathKey&) const noexcept = default;
};

/** Stable UI/analysis identity independent of mutable display labels. */
juce::String measurementPathStableId (MeasurementPathKey);

struct MeasurementPath
{
    MeasurementPathKey key;
    juce::String stableLabel;
    double sampleRate = 0.0;
    int playbackOutputChannel = -1;
    int routingOutputIndex = -1;
    int physicalMicChannel = -1;
    OutputRole outputRole = OutputRole::speaker;
    // Full output topology captured with this path. Keeping this per path
    // prevents a partial remeasurement after a routing change from making old
    // paths appear compatible with the new topology.
    int capturedOutputChannelCount = 0;
    std::vector<OutputRole> capturedOutputRoles;
    juce::String capturedTopologyIdentifier;
    juce::String measurementPositionId;
    juce::String capturedUtc;
    juce::String responseCalibrationIdentity;
    juce::String captureCondition; // e.g. headphones-worn; empty preserves legacy measurements.
    juce::String headphoneIdentifier;
    std::vector<int> verificationOutputChannels;
    std::uint64_t verificationAppliedRevision = 0;
    bool verificationLimited = false;
    juce::String verificationNote;
    std::vector<float> impulseSamples;
    std::uint64_t analysisRevision = 0;
    // Crop-relative direct-arrival anchor selected by the capture processor.
    // This is stored with the path so plots, exports, and Filter Design resolve
    // the same non-manual impulse window without consulting transient UI state.
    int validatedDirectPeakSample = -1;
    AcousticTimingMetadata acousticTiming;
    ImpulseWindowSettings impulseWindow;
    bool visible = true;
    bool selectedForExport = true;
    // Resolved excitation limits for in-band normalised captures. Absent on legacy paths.
    std::optional<std::array<double, 2>> sweepRangeHz;
};

/** A target-keyed measurement catalog. Logical and physical channel indices are zero-based. */
class MeasurementResultSet
{
public:
    bool replaceTarget (MeasurementTargetKey target,
                        std::vector<MeasurementPath> replacement,
                        juce::String& error);

    void clearTarget (MeasurementTargetKey target);
    void clear() noexcept;

    const std::vector<MeasurementPath>& pathsInDisplayOrder() const;
    std::vector<MeasurementPath> selectedPathsInDisplayOrder() const;
    std::vector<MeasurementPath> selectedPathsInExportOrder() const;
    bool hasSelectedPaths() const noexcept;
    MeasurementPath* findPath (MeasurementPathKey) noexcept;
    const MeasurementPath* findPath (MeasurementPathKey) const noexcept;

private:
    std::vector<MeasurementPath> paths;
    bool displayOrderDirty = true;

    void rebuildDisplayOrder();
};
} // namespace xtc::measurements
