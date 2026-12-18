#pragma once
#include "MultiSpeakerXtc.h"

namespace xtc::spatial
{
// Each scenario is one listener position/calibration realization, with exactly
// the same physical speaker order and clock/amplitude convention. Weights are
// nonnegative and normalized to sum one in the expected-error objective.
struct MultiSpeakerXtcScenario
{
    PhysicalSpeakerBrirs plant;
    double weight = 1.0;
};

struct FiniteMultiSpeakerXtcSettings : MultiSpeakerXtcSettings
{
    int filterTaps = 4096; // 1..8192, explicit finite causal support
    int maximumIterations = 160; // 1..512 per target ear
    double relativeResidualTolerance = 1e-6;
    // Optional strictly positive diagonal effort penalties, one per speaker.
    // Empty means all ones. Never normalizes physical paths or output filters.
    std::vector<double> speakerEffortWeights;
};

struct FiniteMultiSpeakerXtcColumn
{
    int iterations = 0;
    double objectiveBefore = 0, objectiveAfter = 0;
    double initialResidualNorm = 0, finalResidualNorm = 0, relativeResidual = 0;
    bool converged = false;
    std::string stopReason;
};

struct FiniteMultiSpeakerXtcResult
{
    std::vector<MimoConvolver::Path> paths; // speaker*2+target ear
    std::array<FiniteMultiSpeakerXtcColumn, 2> columns;
    int plantFftSize = 0, operatorFftSize = 0;
    std::size_t estimatedWorkingBytes = 0;
    std::string error;
    explicit operator bool() const noexcept { return error.empty() && !paths.empty(); }
};

// Offline/control-thread only. Minimize sum_q wq ||Hq*C-delta_D I||_F^2
// +lambda sum_s effortWeight_s ||C_s||_2^2 over real causal finite FIRs.
// Full original IR support defines the exact Toeplitz normal operator. No
// frequency-bin crop, hidden low-pass, peak normalization or output trim.
// Bounded PCG may return an objective-improving finite iterate at iteration
// limit, explicitly marked not converged. Fail/cancel clears all paths.
FiniteMultiSpeakerXtcResult designFiniteMultiSpeakerXtc(
    const std::vector<MultiSpeakerXtcScenario>&,
    const FiniteMultiSpeakerXtcSettings& = {});
}
