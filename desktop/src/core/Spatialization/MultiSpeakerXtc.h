#pragma once

#include "BandDistributedXtc.h"
#include <array>
#include <complex>
#include <cstddef>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace xtc::spatial
{
enum class MultiSpeakerXtcSpectralMethod { ridgeProjection, orthogonalVectorRejection, weightedVectorRejection };
struct MultiSpeakerXtcRidgeKnot { double frequencyHz = 0, multiplier = 1; };
// Offline research only. Two desired ear signals -> N jointly solved speakers.
// This is not the production stereo solver or a measured moving-head model.
struct MultiSpeakerXtcSettings
{
    double sampleRate = 48000.0;
    // Absolute ridge scalar in the squared-amplitude units of the supplied H.
    // Keep it identical when comparing speaker subsets. No path normalisation.
    // Reject lambda below 64*double-epsilon*trace(H*H^H) at any nonzero bin;
    // values below numerical resolution are never silently increased.
    double regularization = 0.001;
    MultiSpeakerXtcSpectralMethod spectralMethod = MultiSpeakerXtcSpectralMethod::ridgeProjection;
    // Positive multipliers, strictly increasing frequencies. Linear interpolation
    // in Hz; endpoint extension. Applies only to the spectral ridge branch.
    std::vector<MultiSpeakerXtcRidgeKnot> ridgeProfile;
    // Raises spectral ridge to bound the IDEAL inverse singular gain. Finite FIR
    // projection can exceed this; actual peakFilterEffortDb is always evaluated.
    std::optional<double> maximumIdealFilterGainDb;
    // Absolute sample location of the desired identity impulse, including the
    // recording prefix. It is NOT an independently measured playback latency.
    int referenceDelaySamples = 1920;
    std::size_t maximumWorkingBytes = 256u * 1024u * 1024u;
    std::function<bool()> isCancelled;
};

struct MultiSpeakerXtcBin
{
    double frequencyHz = 0.0;
    // Row-major: {earL<-targetL, earL<-targetR, earR<-targetL, earR<-targetR}.
    std::array<std::complex<double>, 4> transfer {};
    std::array<double, 2> diagonalGainDb {}, diagonalComplexError {}, xtcDb {};
    double relativeEarError = 0.0;
    double idealRelativeEarError = 0.0; // Before truncation to the finite FIR.
    double filterEffortDb = 0.0; // Largest singular value of N-by-2 C, in dB.
    double plantCondition = 0.0;
    bool rankDeficient = false;
    double appliedRegularization = 0;
};

struct MultiSpeakerXtcResult
{
    static constexpr int filterTaps = 4096;
    // Exactly two paths per speaker: [speaker*2 + target ear].
    // input = target ear (L=0,R=1); output = physical speaker index.
    std::vector<MimoConvolver::Path> paths;
    // Complete linear H*C, row-major, length longest H + 4096 - 1. No crop.
    std::array<std::vector<float>, 4> achievedImpulse;
    std::vector<MultiSpeakerXtcBin> bins; // All bins, including DC/Nyquist.
    int fftSize = 0, referenceDelaySamples = 0, evaluatedBins = 0, rankDeficientBins = 0;
    std::size_t estimatedWorkingBytes = 0;
    double regularization = 0.0, plantEnergy = 0.0;
    // Frequency metrics use equal weight per log frequency, 20 Hz to 20 kHz.
    double relativeEarError = 0.0, idealRelativeEarError = 0.0, meanXtcDb = 0.0;
    double meanDiagonalGainDb = 0.0, peakFilterEffortDb = 0.0;
    // Full-band Parseval error, checked against achievedImpulse in regression.
    double fullBandRelativeEarError = 0.0;
    double discardedInverseEnergyFraction = 0.0;
    bool idealSpectrumAvailable = false;
    std::vector<double> speakerPeakGainDb, speakerPeakBound; // row L2 gain; sum |taps| across both inputs
    std::string error;
    explicit operator bool() const noexcept { return error.empty() && ! paths.empty(); }
};

// C(w)=H(w)^H [H(w)H(w)^H + lambda I]^-1 exp(-j*w*D), followed by
// causal 4096-tap projection. Independently evaluates the realised finite FIR.
// Based on standard regularised multichannel inverse control; does not claim
// the exact finite MINT construction in Huang/Benesty/Chen (2007), or the
// geometric far-field model in Hamdan/Fazi (2021). No low-pass, trim or gain.
MultiSpeakerXtcResult designMultiSpeakerXtc (const PhysicalSpeakerBrirs&,
                                            const MultiSpeakerXtcSettings& = {});
// Independent full-support evaluation of arbitrary 1..8192-tap float32 FIRs.
// Spectral design settings are unused here; no ideal-spectrum claim is made.
MultiSpeakerXtcResult evaluateMultiSpeakerXtc (const PhysicalSpeakerBrirs&,
    const std::vector<MimoConvolver::Path>&, const MultiSpeakerXtcSettings& = {});
} // namespace xtc::spatial
