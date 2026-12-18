#pragma once

#include "SpatialBrir.h"
#include "MimoConvolver.h"
#include "Xtc/Generation/GeneratorSettings.h"
#include <array>
#include <memory>
#include <vector>

namespace xtc { struct MonoCorrectionProfile; }

namespace xtc::spatial
{
struct HeadphoneRoomSettings
{
    // 0: selected BRIR playback; 1: stereo ear-target audition;
    // 2: multichannel BRIR ear-target audition. Modes1/2 use the same unscaled
    // H*C; only mode1 can opt into the additional common comparison reference.
    int mode = 0;
    bool decayEnabled = false;
    double relativeRegularization = 0.01;
    double designDelayMs = 32.0;
    bool automaticDelay = true;
    bool matchReferenceLevel = false;
    // Missing in saved projects retains the original unit-ear finite inverse.
    bool useSpeakerGenerator = false;
    int designPreparation = 0; // 0 full response, 1 short linked-ear gate, 2 frequency-dependent ETC.
    double designWindowMs = 2.5; // Gate ends after the later direct peak; playback H is retained.
    generation::Settings generator;
    // Explicit new audition policy: public physical C is designed against aH,
    // so audition that same plant. Missing in saved recipes preserves raw H*C.
    // Research filters use their own raw-input units and retain factor one.
    bool physicalReferencePlayback = false;
};

bool validHeadphoneRoomSettings (const HeadphoneRoomSettings&) noexcept;

struct HeadphoneRoomResult
{
    std::vector<StereoBrir> responses;
    // Empty with decay off; otherwise one entry per response in the same order.
    // Retained offline before/after ETC evidence, with no timing transformation.
    std::vector<BrirChannelAnalysis> analysis;
    // Exact full-support linear H*C (or aH*C for explicit public-reference
    // playback): input = ear target, output = rendered ear.
    // H is the source-prepared FL/FR pair in responses; C can use design-only extraction.
    std::vector<MimoConvolver::Path> transfer;
    // input = ear target (0=L,1=R), output = simulated speaker (0=FL,1=FR).
    std::vector<MimoConvolver::Path> xtc;
    // Separate nonlinear stage before the exact unscaled virtual C. transfer
    // and xtc below/above remain the underlying linear reference, not a full
    // programme-dependent response. Only active fixed stereo owns this data.
    std::shared_ptr<const ::xtc::MonoCorrectionProfile> monoProfile;
    std::array<std::vector<float>,4> monoParentW4; // output-major; trim1,48k
    double monoReferenceGainLinear = 1.0; // existing common scalar, profile only
    // Selected common recording origin plus local modelling delay. The
    // generator's minimum-phase low-pass has
    // frequency-dependent phase, not a further constant 128-sample delay.
    int delaySamples = 0;
    int referenceOriginSamples = 0;
    int modellingDelaySamples = 0;
    double referenceLevelGainDb = 0.0;
    double playbackPlantScale = 1.0; // H only; physical C/source samples unchanged.
    double unscaledTransferPeakDb = 0.0, finalTransferPeakDb = 0.0;
    double designTransferRmsError = 0.0; // Legacy design-plant QA; not retained-room playback error.
    juce::String report, error;
    explicit operator bool() const noexcept { return error.isEmpty() && ! responses.empty(); }
};

// Offline only. The caller supplies the selected WAV prefix and any parsed ETC
// target, optionally already processed by a source preparation stage. Up to
// 262144 samples per ear; H*C retains up to 266239 samples. No alignment,
// cropping, file access or headphone EQ. Stereo reference matching is a user-
// selected common white-noise energy scalar, off by default and applied only
// after unscaled inverse QA; mode2 retains the binaural target scale.
// Source decay modifies playback H; design-only gate/decay modifies H_design for C.
// Full linear playback convolution retains H*C(H_design). Mode 0 never designs
// XTC, and with decay disabled preserves every supplied sample exactly.
// processOmnidirectional opts into the same source-edit envelope at the ORIR's
// own trusted direct arrival; ordinary room/design callers leave it false.
HeadphoneRoomResult prepareHeadphoneRoom (const std::vector<StereoBrir>&,
    const HeadphoneRoomSettings& = {}, const acoustic::EtcSettings& = {},
    const std::function<bool()>& cancelled = {}, bool processOmnidirectional = false);
} // namespace xtc::spatial
