#pragma once
#include "PerceptualRoom.h"

namespace xtc::spatial
{
// Experimental worker-only transport, not a pressure FIR or an installed recipe.
// All masses precede scattering split, absorption, clarity and cluster limiting.
struct EarlyTemporalEnergyBin
{
    double power=0;
    RoomVector directionMoment{}; // sum(power * unit arrival direction)
};
struct EarlyTemporalStratum
{
    double power=0;
    double excessSamples=0; // mean actual broken-path excess, not centroid distance
    double varianceSamples2=0;
    RoomVector surfaceCentroid{};
    RoomVector meanArrivalDirection{}; // NOT normalized: length retains spread
};
struct EarlyTemporalPatch
{
    int firstSample=0;
    std::vector<EarlyTemporalEnergyBin> bins;
    std::array<EarlyTemporalStratum,8> strata{}; // equal power, chronological
    double power=0,meanExcessSamples=0,varianceSamples2=0;
    double gridVarianceAddedSamples2=0; // floor/ceil mass split, bounded by .25
    double minimumExcessSamples=0,maximumExcessSamples=0;
};
struct EarlyTemporalTransport
{
    std::array<EarlyTemporalPatch,8> patches{}; // fixed4horizontal x2vertical
    RoomSurface surface; // owned copy, for later material/split policy
    RoomVector source{},receiver{};
    double sampleRate=0,directDistance=0,geometricPower=0,beamPower=0;
    int quadratureGrid=0,maximumSamples=0;
    PerceptualBeamLawV1 beamLaw=PerceptualBeamLawV1::legacy;
};
// Midpoint quadrature uses an explicit fixed-origin beam. Legacy is the default
// for causal ablation against the current producer; cosine is a separate case.
// Grid4..512, multiple4; rate8..192kHz; maxSamples1..131072 (exclusive bound).
// Every positive-power arrival INCLUDING its ceil-bin must fit. No cropping.
// Cell scratch <=512^2 entries; <=8*maximumSamples output bins. Cancellation
// throws and never returns a partial transport. No callback-safe claim.
EarlyTemporalTransport integrateEarlyTemporalTransport(const RoomSurface&,
    const RoomVector& source,const RoomVector& receiver,const PerceptualRoomSettings&,
    double sampleRate,int maximumSamples,int grid=256,
    PerceptualBeamLawV1 law=PerceptualBeamLawV1::legacy,
    const std::function<bool()>& cancel={});

// No pressure-node conversion is exposed: the first equal-quantile/Hadamard
// candidate failed its collapsed-distribution coherent-transfer limit in review.
// See the task record and the independent counterexample in the focused fixture.

// Experimental MOMENT-MATCHED TEMPORAL DIFFUSION, not a measured phase model,
// distribution-preserving filter or exact finite allpass. Worker-only APIs.
// A plan is captured by value and compile revalidates every authoritative input.
struct TemporalDiffusionPlan
{
    int version=1;
    double sampleRate=48000,onsetExcessSamples=0;
    double targetMeanSpreadSamples=0,targetVarianceSamples2=0;
    std::array<int,4> delaysSamples{};
    double gain=0; // SAME real gain for every active section, 0..0.9
    int maximumCompleteSupport=0;
    int followingSupportSamples=0; // caller-declared material/guard/decoder growth
};
struct TemporalDiffusionKernel
{
    TemporalDiffusionPlan plan;
    std::vector<float> taps; // entire finite prefix; no crop or normalization
    std::vector<double> energyCdf; // normalized DIAGNOSTIC only, not audio gain
    int echoLimit=0;
    double analyticTailL1Bound=0,quantizationL1Error=0,roundoffModelL1Allowance=0;
    double analyticTailTimeL1Bound=0; // sum(n*abs(error[n])) bound, in samples
    double totalL1Allowance=0;
    std::array<double,3> rawEnergyMomentErrorAllowances{}; // powers n^0,n^1,n^2
    double energy=0,meanSpreadSamples=0,varianceSamples2=0;
    double p05Samples=0,p95Samples=0; // discrete weighted quantiles, no pre-arrival interpolation
    double idealMeanSpreadSamples=0,idealVarianceSamples2=0;
    double meanMismatchSamples=0,varianceMismatchSamples2=0;
    // False until a separate native compiler/FMA/FTZ audit establishes the
    // floating recurrence model. This is not a machine-certified result.
    bool roundoffAssumptionsVerified=false;
};
// Raw patch power sets no output gain. Existing callers retain their own band
// budgets, Direct/material/Late and spatial approximation. The geometric onset
// is copied exactly. Nearest-integer mean and sub-sample mismatch are explicit.
// Positive spread with no active integer delay maps to identity; its unmatched
// variance is reported, never presented as a fitted distribution.
TemporalDiffusionPlan fitTemporalDiffusionPlan(const EarlyTemporalPatch&,double sampleRate,
    int maximumCompleteSupport,int followingSupportSamples,
    const std::function<bool()>& cancel={});
// Fixed bounds: K1..512, analytic tail<=2.5e-7, total allowance<=1e-6.
// Require ceil(onset)+entireKernel+followingSupport<=maximumCompleteSupport.
// The caller must count its FULL subsequent convolution support explicitly.
// Failure/cancellation throws; a partial kernel cannot escape for installation.
TemporalDiffusionKernel compileTemporalDiffusionKernel(const TemporalDiffusionPlan&,
    const std::function<bool()>& cancel={});
}
