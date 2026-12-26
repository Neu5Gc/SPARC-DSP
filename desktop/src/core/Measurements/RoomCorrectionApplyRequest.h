#pragma once

#include "JuceIncludes.h"
#include "Measurements/AcousticTimingAnalysis.h"
#include "Routing/RoutingModel.h"

#include <cstdint>
#include <vector>

namespace xtc::measurements
{
inline constexpr double maximumRoomCorrectionDelayMs = 999.0;

struct RoomCorrectionChannelRequest
{
    int outputChannel = -1;
    juce::String filterFilePath;
    double delayMs = 0.0;
    juce::String description;
    OutputRole expectedOutputRole = OutputRole::speaker;
    bool restrictedRoleExplicitlyAuthorised = false;
    // Legacy v1 mirror retained for old request readers.
    bool allowTrOutput = false;
    juce::String measurementStableId;
    juce::String measurementDisplayName;
    std::uint64_t measurementRevision = 0;
    std::uint64_t previewSourceRevision = 0;
    double gainDb = 0.0;
};

struct RoomCorrectionApplyRequest
{
    double sampleRate = 0.0;
    int expectedOutputChannelCount = 0;
    std::vector<OutputRole> expectedOutputRoles;
    juce::String expectedTopologyIdentifier;
    juce::String createdUtc;
    juce::String requestId;
    std::vector<RoomCorrectionChannelRequest> channels;
    juce::String expectedOutputPlantIdentifier;
};

enum class RoomCorrectionApplyPhase
{
    none,
    pending,
    applied,
    rejected
};

struct RoomCorrectionApplyOutputState
{
    int outputChannel = -1;
    juce::String installedFilterFilePath;
    juce::String installedMeasurementStableId;
    juce::String installedMeasurementDisplayName;
    juce::String installedRequestId;
    juce::String latestRequestId;
    juce::String latestMeasurementStableId;
    juce::String latestMeasurementDisplayName;
    RoomCorrectionApplyPhase latestPhase = RoomCorrectionApplyPhase::none;
    juce::String latestReason;
};

struct RoomCorrectionApplyState
{
    juce::String updatedUtc;
    std::vector<RoomCorrectionApplyOutputState> outputs;
};

struct RoomCorrectionTargetSnapshot
{
    double sampleRate = 0.0;
    int outputChannelCount = 0;
    std::vector<OutputRole> outputRoles;
    juce::String topologyIdentifier;
    // Legacy v1 mirror retained for old snapshot readers.
    std::vector<int> trOutputChannels;
    juce::String createdUtc;
    juce::String responseCalibrationIdentity;
};

struct RoomCorrectionApplyCandidate
{
    int outputChannel = -1;
    OutputRole measuredOutputRole = OutputRole::speaker;
    int capturedOutputChannelCount = 0;
    std::vector<OutputRole> capturedOutputRoles;
    double measurementSampleRate = 0.0;
    double previewSampleRate = 0.0;
    AcousticTimingMetadata acousticTiming;
    std::uint64_t measurementRevision = 0;
    std::uint64_t previewSourceRevision = 0;
    double appliedDelayMs = 0.0;
    bool previewValid = false;
    bool restrictedRoleExplicitlyAuthorised = false;
};

struct RoomCorrectionApplyValidation
{
    bool valid = false;
    int sharedTimingReferenceOutput = -1;
    juce::String error;
};

/** Validates every candidate before Filter Design creates any FIR files. */
RoomCorrectionApplyValidation validateRoomCorrectionApplyCandidates (
    const std::vector<RoomCorrectionApplyCandidate>&,
    const RoomCorrectionTargetSnapshot&);

// Only for the verified worn-ear catalog. No headphone FIR is installed.
RoomCorrectionApplyValidation validateWornSubApplyCandidates (
    const std::vector<RoomCorrectionApplyCandidate>&,
    const RoomCorrectionTargetSnapshot&);

/** Revalidates the exact processor topology immediately before Routing
    consumes a file-backed Apply request. */
bool roomCorrectionApplyRequestMatchesTopology (
    const RoomCorrectionApplyRequest&,
    const RoomCorrectionTargetSnapshot&,
    juce::String& error);

juce::File pendingRoomCorrectionRequestFile (const juce::File& sharedFilterDirectory);
/** Recovers the oldest same-directory in-flight request first. With no
    in-flight request, claims the fixed pending request by atomically renaming
    it to a unique same-directory in-flight file. On success, only the returned
    file may be read, archived, or removed by the consumer. A false result with
    an empty error means no request was pending. */
bool claimPendingRoomCorrectionApplyRequest (const juce::File& sharedFilterDirectory,
                                             juce::File& claimedRequestFile,
                                             juce::String& error);
juce::File roomCorrectionTargetSnapshotFile (const juce::File& sharedFilterDirectory);
juce::File roomCorrectionApplyStateFile (const juce::File& sharedFilterDirectory);
juce::String roomCorrectionApplyPhaseToPersistentString (RoomCorrectionApplyPhase phase);
juce::String roomCorrectionApplyPhaseToDisplayString (RoomCorrectionApplyPhase phase);
bool roomCorrectionApplyPhaseFromPersistentString (const juce::String& value,
                                                   RoomCorrectionApplyPhase& phase);
bool writeRoomCorrectionApplyRequest (const juce::File& target,
                                      const RoomCorrectionApplyRequest&,
                                      juce::String& error);
bool readRoomCorrectionApplyRequest (const juce::File& source,
                                     RoomCorrectionApplyRequest&,
                                     juce::String& error);
bool writeRoomCorrectionTargetSnapshot (const juce::File& target,
                                        const RoomCorrectionTargetSnapshot&,
                                        juce::String& error);
bool readRoomCorrectionTargetSnapshot (const juce::File& source,
                                       RoomCorrectionTargetSnapshot&,
                                       juce::String& error);
bool writeRoomCorrectionApplyState (const juce::File& target,
                                    const RoomCorrectionApplyState&,
                                    juce::String& error);
bool readRoomCorrectionApplyState (const juce::File& source,
                                   RoomCorrectionApplyState&,
                                   juce::String& error);
} // namespace xtc::measurements
