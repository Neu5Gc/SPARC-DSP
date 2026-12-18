#pragma once

#include "MimoConvolver.h"
#include <array>
#include <functional>
#include <string>
#include <vector>

namespace xtc::spatial
{
// Actual speaker -> {left ear, right ear}. All paths retain one physical time
// origin and calibrated amplitude units. Never independently align/normalise
// these speakers. Head-centre alignment of virtual source BRIRs is a separate
// stage and is explicitly unsuitable for the plant passed to this generator.
using PhysicalSpeakerBrirs = std::vector<std::array<std::vector<float>, 2>>;

struct BandXtcSettings
{
    double sampleRate = 48000.0;
    double relativeRegularization = 0.01;
    double effortWeight = 0.02;
    double conditioningWeight = 0.002;
    double weightTemperature = 0.15;
    int referenceDelaySamples = 1920;
    std::function<bool()> isCancelled;
    // Preserve existing callers' capacity. The headphone room preparation
    // stage explicitly opts into 262144 for its processed FL/FR snapshot.
    // Only these two bounded capacities are accepted.
    int maximumPlantTaps = 32768;
    // Optional common recording/preparation origin for the desired identity.
    // Does not shift or crop the plant or increase the FIR length. The bounded
    // referenceDelaySamples search is relative to this fixed origin.
    int referenceOriginSamples = 0;
    bool automaticDelay = true;
    // Explicit headphone-room-only finite causal least-squares refinement.
    // Existing physical callers retain their established generator by default.
    bool refineFiniteSupport = false;
};

struct BandXtcPairDiagnostics
{
    int firstSpeaker = 0, secondSpeaker = 0;
    double weight = 0.0;
    double conditionNumber = 0.0;
    double idealEarError = 0.0;
    double scaledOutputEffort = 0.0;
};

struct BandXtcBandDiagnostics
{
    double frequencyHz = 0.0;
    std::vector<BandXtcPairDiagnostics> pairs;
    // Measured from the final float32 FIR and ORIGINAL physical plant.
    double achievedRelativeEarError = 0.0;
    double achievedXtcDb = 0.0;
    double achievedFilterGainDb = 0.0;
};

struct BandXtcRefinementColumnDiagnostics
{
    int iterations = 0;
    double initialTrueResidualNorm = 0.0, finalTrueResidualNorm = 0.0;
    double relativeTrueResidual = 0.0; // ||b-A*x_final|| / ||b-A*x_initial||
    double objectiveBefore = 0.0, objectiveAfter = 0.0;
    bool converged = false;
    std::string stopReason;
};

struct BandXtcResult
{
    // input = binaural ear-target input (0=L,1=R); output = actual speaker.
    // Exactly 4096 float32 taps/path, including the common 257-tap LP.
    std::vector<MimoConvolver::Path> paths;
    std::vector<BandXtcBandDiagnostics> bands;
    int delaySamples = 0; // referenceOriginSamples + chosen local modelling delay
    int fftSize = 0;
    int delayCandidatesEvaluated = 0;
    double globalPlantEnergy = 0.0;
    double regularization = 0.0;
    double relativeEarError = 0.0;
    double meanXtcDb = 0.0;
    double peakFilterGainDb = 0.0;
    double peakTransferGainDb = 0.0, transferRmsError = 0.0;
    double beforeRefinementPeakTransferGainDb = 0.0, beforeRefinementRmsError = 0.0;
    double refinementObjectiveBefore = 0.0, refinementObjectiveAfter = 0.0;
    int refinementIterations = 0;
    std::array<BandXtcRefinementColumnDiagnostics,2> refinementColumns;
    std::string error;
    bool success() const noexcept { return error.empty() && ! paths.empty(); }
};

// Worker/control-thread only. Up to 32 actual speakers; 32768 measured taps per
// path by default, or an explicit maximumPlantTaps=262144, 48kHz only.
// A bounded local-delay search at the explicit reference origin compares final linear CH
// response with delayed identity times the common LP. No Gamma flattening,
// individual path minimum-phase conversion, plant normalisation, or output trim.
// This discrete, measured-pair weighting is a SPARC extension informed by OSD;
// it is not an exact reproduction or a globally optimal speaker placement solver.
BandXtcResult designBandDistributedXtc (const PhysicalSpeakerBrirs&, const BandXtcSettings& = {});
} // namespace xtc::spatial
