#pragma once
#include "OmnidirectionalCorrectionDesigner.h"

namespace xtc::measurements
{
// Explicit target + playback-source variant. Produces the identical FIR and
// null protection; omits only measuredSmoothedDb when it is display-only.
// Legacy still computes that curve because its correction consumes it.
CorrectionDesignResult designSourceCorrectionCancellable(const std::vector<float>&,
    double sampleRate,const CorrectionSettings&,const TargetCurveModel&,
    int directPeakSample,const std::function<bool()>& shouldCancel);
}
