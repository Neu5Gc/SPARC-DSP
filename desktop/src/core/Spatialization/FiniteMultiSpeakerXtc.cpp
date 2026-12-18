#include "FiniteMultiSpeakerXtc.h"
#include "Xtc/Unavailable.h"

namespace xtc::spatial
{
FiniteMultiSpeakerXtcResult designFiniteMultiSpeakerXtc (
    const std::vector<MultiSpeakerXtcScenario>&,
    const FiniteMultiSpeakerXtcSettings&)
{
    FiniteMultiSpeakerXtcResult result;
    result.error = xtcUnavailable;
    return result;
}
}
