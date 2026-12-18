#pragma once

#include "Measurements/AcousticTimingAnalysis.h"
#include "Routing/RoutingModel.h"

#include <vector>

namespace xtc::measurements
{
enum class OmnidirectionalMeasurementInstallAction
{
    installNew,
    preserveExistingValid
};

struct OmnidirectionalMeasurementInstallDecision
{
    OmnidirectionalMeasurementInstallAction action = OmnidirectionalMeasurementInstallAction::preserveExistingValid;
    bool unresolved = false;
};

struct OmnidirectionalOutputRolePolicy
{
    bool includeInBatch = false;
    bool allowExplicitMeasurement = false;
    bool allowTimingReference = false;
    bool allowCorrection = false;
    bool requireExplicitConfirmation = false;
    bool preferLowFrequencyLevelCheck = false;
};

const OmnidirectionalOutputRolePolicy& omnidirectionalPolicyForRole (OutputRole) noexcept;
bool isRestrictedRoomCorrectionRole (OutputRole) noexcept;

/** Decides whether a captured omnidirectional IR may replace its target result. */
OmnidirectionalMeasurementInstallDecision decideOmnidirectionalMeasurementInstall (
    bool targetSliceAvailable,
    bool processingSucceeded,
    AcousticTimingStatus timingStatus,
    bool hasPriorValidResult) noexcept;

void setOmnidirectionalTimingUnresolved (std::vector<int>& outputs,
                                         int output,
                                         bool unresolved);

/** User-facing target label. Persistent path labels retain their microphone identity. */
juce::String formatOmnidirectionalOutputDisplayLabel (int routingOutputIndex,
                                                       OutputRole,
                                                       bool topologyStale);
} // namespace xtc::measurements
