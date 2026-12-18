#pragma once
#include "SpatialBrir.h"
#include "Routing/LowbandMimoCorrection.h"

namespace xtc::spatial
{
// Source preparation only. Not a physical output correction/qualification.
struct SourceOrirMimoSettings
{
    bool sharedTimeAndLevelReference = false;
    double upperHz = 120.0;
    double regularization = 0.05;
    static constexpr int referenceDelay = 480; // 10 ms, baked once, no live buffer
    static constexpr int taps = 8192;
    static constexpr int directProtection = 384, directFade = 576; // peak +8 ms, then12 ms cosine
    static constexpr double idealRowGainDb = 5.0; // analytic design bound; realized FIR must stay <=6 dB
};

struct SourceOrirMimoDesign
{
    std::vector<juce::String> ids; // output and input order, non-LFE directions
    std::vector<std::vector<float>> paths; // [output * N + input][tap]
    int referenceDelaySamples = SourceOrirMimoSettings::referenceDelay;
    double beforeError = 0, afterError = 0, maximumRowGainDb = 0;
    double bandBeforeError = 0, bandAfterError = 0, maximumStopbandCorrectionDb = -300;
    double discardedCorrectionEnergy = 0;
    juce::String report, error;
    explicit operator bool() const noexcept { return error.isEmpty() && !ids.empty() && paths.size()==ids.size()*ids.size(); }
};

// One receiver x N sources. At every bin solve
// min_G ||H G - T||^2 + lambda ||G-I||_F^2, with a low-band transition.
// T is the original ORIR through direct peak+8 ms, followed by a12 ms cosine
// fade. This is a short direct/early target, not extrapolated HATS decay below
// its valid band, nor a flat/minimum-phase target. Original time/level scale.
// Lambda also satisfies an analytic coherent-row bound on G-I (5 dB total-row
// sufficient bound); actual causal float FIRs must improve the target residual and stay within a
// +6 dB coherent row-drive bound. No iterative gain correction or normalization.
SourceOrirMimoDesign designSourceOrirMimo(const std::vector<StereoBrir>&,
    const SourceOrirMimoSettings&,
    const std::function<bool()>& cancelled = {});

// Same complete artifact used by physical RC. Worker only; qualification domain
// is checked separately, rejected acoustic results never become source-qualified.
// FIR bytes are exact. IIR is realized to finite FIR with an explicit -100 dB
// dense-grid complex-error gate and tail check, otherwise rejected (no live IIR).
SourceOrirMimoDesign sourceOrirMimoFromArtifact(const std::vector<StereoBrir>&,
    const LowbandMimoArtifact&, const std::function<bool()>& cancelled = {});

// Worker-only admission for the exact retained source and realized matrix.
// Shared with composition; no FFT, output allocation, trim or approximation.
struct SourceOrirMimoAdmission
{
    std::vector<size_t> sourceIndices;
    size_t samples = 0, fftSamples = 0, workspaceBytes = 0;
    int fftOrder = 0;
    juce::String error;
    explicit operator bool() const noexcept { return error.isEmpty() && !sourceIndices.empty(); }
};
SourceOrirMimoAdmission admitSourceOrirMimo(const std::vector<StereoBrir>&,
    const SourceOrirMimoDesign&, const std::function<bool()>& cancelled = {});
// Plans the unchanged complete FIR / fixed65536-tap IIR support without
// realizing coefficients or composing the source. Realization gates still run
// independently when the playback graph is prepared.
SourceOrirMimoAdmission admitSourceOrirMimo(const std::vector<StereoBrir>&,
    const LowbandMimoArtifact&, const std::function<bool()>& cancelled = {});

// Offline full linear composition; same matrix for both ears, all cross paths.
// Input order must match the design. LFE is passed with the same reference
// delay. Full ears AND ORIR support retained, up to 262144 samples; otherwise fail.
PreparedSpatialBrir applySourceOrirMimo(const std::vector<StereoBrir>&,
    const SourceOrirMimoDesign&, const std::function<bool()>& cancelled = {});
}
