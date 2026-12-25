#pragma once

#include "SpatialBrir.h"

namespace xtc::spatial
{
struct BrirSourcePreparationSettings
{
    bool bassEnabled = false;
    bool alignDirectSound = true; // New sessions align by default; archived missing fields retain recording timing.
    double crossoverLowHz = 180.0, crossoverHighHz = 360.0;
    juce::String bassTargetFile;
    int bassTargetChannel = 0;
    bool binauralMimo = false; // Optional offline correction of the two measured ears per direction.
};

bool validBrirSourcePreparationSettings (const BrirSourcePreparationSettings&) noexcept;

struct BrirSourcePreparationChannel
{
    juce::String directionId;
    std::array<int, 2> originalEarPeaks { -1, -1 };
    // Actual same-polarity corresponding peaks after fractional alignment,
    // with 1025-tap continuous reconstruction; not a fresh absolute argmax.
    std::array<double, 2> alignedCorrespondingPeaks { -1.0, -1.0 };
};

struct BrirSourcePreparationResult
{
    std::vector<StereoBrir> responses;
    std::vector<BrirSourcePreparationChannel> channels;
    std::vector<BrirTimingReport> alignmentTiming;
    double alignmentHeadCentreSample = 0.0; // Ear-specific shifts are reported separately, not common FIR transport.
    // Offline evidence: exact causal low-pass used by the complementary blend.
    std::vector<double> bassKernel;
    double bassBridgeGainDb = 0.0, crossoverMaximumWeightError = 0.0;
    double worstCancellationDb = 0.0, worstCancellationFrequencyHz = 0.0;
    int delaySamples = 0;
    int commonLeadSamples = 0; // Direct reference already in the BRIR, before bass and MIMO delays.
    juce::String report, error;
    explicit operator bool() const noexcept { return error.isEmpty() && ! responses.empty(); }
};

// Source-domain companion to prepareFilterLatency: remove its exact common
// BRIR prefix from ORIRs without changing relative timing or gain. Rejects
// consumed direct sound, loss of its 32-sample guard, or <64 retained samples.
bool applyBrirSourceOmniPrefix(std::vector<StereoBrir>&, int trimSamples,
    juce::String& error, const std::function<bool()>& cancelled = {});

// Offline native preparation, 48 kHz, 64..262144 input samples per ear/target.
// The bass bridge uses BOTH ears of EVERY selected non-LFE BRIR direction,
// independently of omni availability/duplication, ordering or source-correction selection.
// Its estimator is Gaussian FDW 6 cycles + 1/3-octave dB smoothing, then a
// per-frequency median over those ears and a 700..2000 Hz arithmetic dB mean.
// The archive instead uses full-FFT/log-frequency per-ear level estimates;
// neither that estimator nor its fixed membership is reproduced exactly here.
// This selected-set native policy differs from the archive's fixed 19-direction
// bass reference; wide BRIR directions are never silently excluded.
// Optional direct alignment precedes bass: signed ordered peak
// correspondence, ipsilateral local energy then contralateral mean. Original
// amplitude/tails retained. Unmatched directions retain measured ear timing.
// No noise/decay processing here; reports include match uncertainty.
// Bass keeps measured target phase and aligns its peak to each original ear's
// detected direct peak (aligned detected peak when alignment is enabled). A common lead preserves the entire target prefix; a
// 2049-tap complementary FIR adds another 1024 samples. All convolution support
// is retained (up to 262144 samples), with no circular wrap or peak normalisation.
// The caller loads the selected mono target and must verify its 48 kHz rate.
// Attached ORIR is preserved by default. Explicit source-domain preparation
// opts into the direction's mean ear alignment shift, the same bass bridge
// gain/FIR delay with its own direct arrival, and complete retained support.
// Optional worker-only observation sees the exact aligned source output
// and optional alignment before bass placement/blending. It adds no retained
// response copy and is empty for playback callers.
BrirSourcePreparationResult prepareBrirSource (const std::vector<StereoBrir>&,
    const BrirSourcePreparationSettings& = {}, const std::vector<float>& targetMono = {},
    const std::function<bool()>& cancelled = {},
    const std::function<void(const std::vector<StereoBrir>&)>& observeCorrected = {},
    bool processOmnidirectional = false);
} // namespace xtc::spatial
