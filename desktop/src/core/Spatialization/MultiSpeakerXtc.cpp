#include "MultiSpeakerXtc.h"
#include "Xtc/Unavailable.h"

namespace xtc::spatial
{
MultiSpeakerXtcResult designMultiSpeakerXtc (const PhysicalSpeakerBrirs&,
                                            const MultiSpeakerXtcSettings&)
{
    MultiSpeakerXtcResult result;
    result.error = xtcUnavailable;
    return result;
}

MultiSpeakerXtcResult evaluateMultiSpeakerXtc (const PhysicalSpeakerBrirs&,
    const std::vector<MimoConvolver::Path>&, const MultiSpeakerXtcSettings&)
{
    MultiSpeakerXtcResult result;
    result.error = xtcUnavailable;
    return result;
}
}
