#include "ConstrainedMultiSpeakerXtc.h"
#include "Xtc/Unavailable.h"

namespace xtc::spatial
{
ConstrainedMultiSpeakerResult designConstrainedMultiSpeakerXtc (
    const PhysicalSpeakerBrirs&, const ConstrainedMultiSpeakerSettings&)
{
    ConstrainedMultiSpeakerResult result;
    result.error = xtcUnavailable;
    return result;
}

MultiSpeakerGainDiagnostics measureMultiSpeakerGain (
    const std::vector<MimoConvolver::Path>&, double,
    const std::function<bool()>&)
{
    MultiSpeakerGainDiagnostics result;
    result.error = xtcUnavailable;
    return result;
}
}
