#pragma once
#include "EarlyTemporalTransport.h"
#include <cstddef>

namespace xtc::spatial
{
// Experimental worker-only, pre-decoder adapter. No producer selects it yet.
// A pass preserves inherited scalar masks, NOT their former time protection.
struct TemporalEarlyPathDiagnostic
{
    int originalPathIndex=-1,surface=-1,patchIndex=-1;
    double legacyDelaySamples=0,geometricOnsetSamples=0,conditionalPower=0;
    std::array<double,3> rawBands{},inheritedBands{};
    TemporalDiffusionPlan plan;
    double meanSpreadSamples=0,varianceSamples2=0,p05Samples=0,p95Samples=0;
    double meanMismatchSamples=0,varianceMismatchSamples2=0,apcL1Allowance=0;
    bool temporal=false,exactZero=false,hasTemporalMeasure=false;
};
struct CompiledTemporalEarlyPath
{
    RoomVector image{}; // Original world arrival, not the quadrature centroid.
    PreparedRoomPath kernel;
    TemporalEarlyPathDiagnostic diagnostic;
};
struct TemporalEarlyEnvelopeBound
{
    double maximum=0,massUpper=0,omittedTailUpper=0,betweenGridFactor=1;
    int supportSamples=0,gridEvaluations=0;
};
// Nonnegative envelope in absolute 48kHz samples. <=131072 entries; nonzero
// masses must be at least the least positive Float32 (the actual FIR domain).
// Positive Taylor bounds and outward elementary arithmetic avoid a libm exp
// accuracy assumption. Native precise-IEEE/FMA/FTZ verification remains a gate.
// Invalid input/cancellation throws; no signed cancellation is credited.
TemporalEarlyEnvelopeBound boundTemporalEarlyEnvelope(const std::vector<double>&,
    const std::function<bool()>& cancel={});

// The path primitive is public for independent support/guard/convolution tests.
// Only diffuse paths; keeps p.bands and image, applies patch minimum once.
// Throws on failure. The final coefficient budget is checked before allocation.
CompiledTemporalEarlyPath prepareTemporalEarlyPath(const RoomPath&,
    const EarlyTemporalPatch&,PerceptualEarlyCompiler&,double lowpassHz,double allpass,
    int roomTapCap,std::size_t coefficientBudget=16u*1024u*1024u,
    const std::function<bool()>& cancel={});

struct CompiledTemporalEarly
{
    std::vector<CompiledTemporalEarlyPath> entries; // Empty on ANY failure.
    std::vector<TemporalEarlyPathDiagnostic> diagnostics; // Retained on rejection.
    TemporalEarlyEnvelopeBound specularBound,diffuseBound;
    double finalBound=0,ceiling=0,oldClusterAttenuationDb=0;
    double additionalDiffuseGain=1,additionalDiffuseAttenuationDb=0; // Never tuned.
    int roomEndExclusive=0;
    int failedSurface=-1,failedPathIndex=-1; // Meaningful for transport/path failure.
    std::size_t retainedCoefficientBytes=0;
    bool inheritedScalarMaskOnly=true,newTimeProtectionValidated=false;
    bool floatingEnvironmentVerified=false;
    std::string stage,error;
    explicit operator bool()const noexcept{return error.empty()&&!entries.empty();}
};
// Const legacy compiler result is also the authoritative untouched Late input.
// Fixed grid256/legacy beam; at most256 original paths and16M retained floats.
// Complete-FIR guard is REJECT ONLY, before decoder and user Early gain.
// Decoder support and final-ear/time-protection acceptance remain caller gates.
CompiledTemporalEarly compileTemporalEarlyAdapter(const PerceptualRoomPaths&,
    const RoomVector& source,const RoomVector& receiver,const PerceptualRoomSettings&,
    double lowpassHz,double allpass,int roomTapCap,
    const std::function<bool()>& cancel={});
}
