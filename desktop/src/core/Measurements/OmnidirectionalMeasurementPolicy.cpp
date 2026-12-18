#include "OmnidirectionalMeasurementPolicy.h"

#include <algorithm>

namespace xtc::measurements
{
const OmnidirectionalOutputRolePolicy& omnidirectionalPolicyForRole (OutputRole role) noexcept
{
    static const OmnidirectionalOutputRolePolicy speaker {
        true, true, true, true, false, false
    };
    static const OmnidirectionalOutputRolePolicy lfe {
        true, true, false, true, false, true
    };
    static const OmnidirectionalOutputRolePolicy tr {
        false, true, false, true, true, true
    };
    static const OmnidirectionalOutputRolePolicy headphone {
        false, true, false, true, true, false
    };

    static const OmnidirectionalOutputRolePolicy none { false, false, false, false, false, false };
    switch (role)
    {
        case OutputRole::speaker:   return speaker;
        case OutputRole::lfe:       return lfe;
        case OutputRole::tr:        return tr;
        case OutputRole::headphone: return headphone;
        case OutputRole::custom:
        case OutputRole::none: return none;
    }

    return speaker;
}

bool isRestrictedRoomCorrectionRole (OutputRole role) noexcept
{
    return role == OutputRole::tr || role == OutputRole::headphone;
}

OmnidirectionalMeasurementInstallDecision decideOmnidirectionalMeasurementInstall (
    bool targetSliceAvailable,
    bool processingSucceeded,
    AcousticTimingStatus timingStatus,
    bool hasPriorValidResult) noexcept
{
    if (! targetSliceAvailable || ! processingSucceeded)
        return { OmnidirectionalMeasurementInstallAction::preserveExistingValid, ! hasPriorValidResult };

    if (timingStatus == AcousticTimingStatus::valid || timingStatus == AcousticTimingStatus::referenceAligned)
        return { OmnidirectionalMeasurementInstallAction::installNew, false };

    return hasPriorValidResult
        ? OmnidirectionalMeasurementInstallDecision { OmnidirectionalMeasurementInstallAction::preserveExistingValid, false }
        : OmnidirectionalMeasurementInstallDecision { OmnidirectionalMeasurementInstallAction::installNew, true };
}

void setOmnidirectionalTimingUnresolved (std::vector<int>& outputs,
                                         int output,
                                         bool unresolved)
{
    const auto found = std::find (outputs.begin(), outputs.end(), output);
    if (unresolved)
    {
        if (found == outputs.end())
            outputs.push_back (output);
    }
    else if (found != outputs.end())
    {
        outputs.erase (found);
    }
}

juce::String formatOmnidirectionalOutputDisplayLabel (int routingOutputIndex,
                                                       OutputRole role,
                                                       bool topologyStale)
{
    auto label = "Output " + juce::String (routingOutputIndex + 1);
    if (role != OutputRole::speaker)
        label += " (" + toDisplayString (role) + ")";
    if (topologyStale)
        label += " (stale topology)";
    return label;
}
} // namespace xtc::measurements
