#pragma once
#include "MultiSpeakerXtc.h"

namespace xtc::spatial
{
enum class ConstrainedMultiSpeakerMethod { jointFdrp, distributedPairFdrp };

struct ConstrainedMultiSpeakerSettings
{
    // One scale for the ENTIRE physical system and every comparison/scenario.
    // The design plant is A=physicalScale*H; the raw ear target is I/physicalScale.
    // Callers may choose production-style 0.5/max|all physical taps|, explicitly.
    double physicalScale = 1.0;
    ConstrainedMultiSpeakerMethod method = ConstrainedMultiSpeakerMethod::jointFdrp;
    // Empty: strict sampled 20..20000 Hz minimum of the full-system perfect
    // inverse norm. A fixed ceiling permits fair subset/pair comparisons.
    std::optional<double> maximumFilterGainDb;
    double minimumRegularization = 1e-10; // absolute squared units of A
    int referenceDelaySamples = 1920; // absolute target including recording prefix
    std::size_t maximumWorkingBytes = 256u * 1024u * 1024u;
    std::function<bool()> isCancelled;
};

struct MultiSpeakerGainDiagnostics
{
    double requestedMaximum = 0, sampledMaximum = 0, estimatedUpperBound = 0;
    int fftSize = 0;
    bool measured = false;
    bool withinEstimatedCeiling = false; // Diagnostic only; never a generation gate.
    std::string error;
};

struct ConstrainedMultiSpeakerResult
{
    std::vector<MimoConvolver::Path> paths; // [speaker*2+input], 4096 taps incl common LP
    double physicalScale = 1, selectedGamma = 0, limitingFrequencyHz = 0;
    MultiSpeakerGainDiagnostics coreDiagnostics, finalDiagnostics;
    // Diagnostics for the selected method; 1/3-octave allocation is convex.
    std::vector<BandXtcBandDiagnostics> allocation;
    std::string error;
    explicit operator bool() const noexcept
    { return error.empty() && !paths.empty() && finalDiagnostics.measured; }
};

// Offline/control thread. Rectangular extension of scalar FDRP, not a claim of
// exact published two-speaker BACCH or geometric OSD. A^H(AA^H+beta I)^-1,
// beta=max(floor,max_i(sigma_i/Gamma-sigma_i^2),0). 3840 core + existing 257 LP.
// Pair branch blends embedded pair inverses with smooth convex frequency weights.
// Finite FIR gain diagnostics are read-only; Gamma exceedance does not reject a
// valid design. Invalid data, capacity failure or cancellation expose no paths.
ConstrainedMultiSpeakerResult designConstrainedMultiSpeakerXtc(
    const PhysicalSpeakerBrirs&, const ConstrainedMultiSpeakerSettings& = {});

// Read-only diagnostics on an ordinary 2L FFT grid. Reports sampled gain and a
// conservative centered-polynomial/curvature estimate with a numerical allowance;
// not a formal continuous-frequency certificate. Above-reference filters are
// measured successfully and are never modified, clipped, rescaled or retried.
MultiSpeakerGainDiagnostics measureMultiSpeakerGain(
    const std::vector<MimoConvolver::Path>&, double maximum,
    const std::function<bool()>& isCancelled = {});
}
