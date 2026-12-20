#include "BandDistributedXtc.h"
#include "Xtc/Unavailable.h"

namespace xtc::spatial
{
BandXtcResult designBandDistributedXtc (const PhysicalSpeakerBrirs&, const BandXtcSettings&)
{
    BandXtcResult result;
    result.error = xtcUnavailable;
    return result;
}
}
