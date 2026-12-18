#pragma once

#include "BrirInterpolation.h"
#include "PersonalHrirProfile.h"

#include <array>
#include <memory>
#include <vector>

namespace xtc
{
struct HybridBrtfAnchor
{
    double normalizedLateralPosition = 0.0;
    /** SOFA azimuth convention, one value for the left and right speaker. */
    std::array<double, 2> loudspeakerAzimuthDegrees { 0.0, 0.0 };
    std::shared_ptr<BrirData> brir;
};

struct HybridBrtfOptions
{
    /** Expected direct arrival in the capture-aligned measured BRIR. */
    double expectedDirectSample = -1.0;
    double directSearchBeforeSeconds = 0.0015;
    double directSearchAfterSeconds = 0.003;
    int directFitSamplesBefore = 24;
    int directFitSamplesAfter = 128;
    double minimumDirectCorrelation = 0.35;
    /** Rejects implausible normalisation mismatch before residual subtraction. */
    double maximumAbsoluteDirectGain = 1000.0;
    BrirInterpolationOptions brirInterpolation;
};

enum class HybridBrtfEvaluationMode
{
    /** The existing measured-BRIR interpolation path, with no HRIR contribution. */
    brirOnly,
    /** Use the personal direct field when valid, otherwise return brirOnly. */
    preferPersonalHrir
};

class HybridBrtfField;

struct HybridBrtfBuildResult
{
    std::shared_ptr<HybridBrtfField> field;
    juce::String warning;
    juce::String error;

    explicit operator bool() const noexcept { return field != nullptr; }
};

struct HybridBrtfEvaluationResult
{
    std::shared_ptr<BrirData> brir;
    bool usedPersonalHrir = false;
    bool fellBackToBrirOnly = false;
    juce::String diagnostics;
    juce::String error;

    explicit operator bool() const noexcept { return brir != nullptr; }
};

/**
    Offline personal-HRIR plus measured-room-residual field.

    The fitted direct component is additive:

        measured BRIR = fitted personal direct HRIR + measured room residual.

    Residuals are interpolated through the existing BRIR interpolator and the
    personal direct component is reconstructed at the requested azimuth. This
    object performs allocation and FFT work and must never be evaluated from an
    audio callback.
*/
class HybridBrtfField
{
public:
    static HybridBrtfBuildResult build (
        std::vector<HybridBrtfAnchor> anchors,
        std::shared_ptr<const PersonalHrirProfile> personalHrir,
        HybridBrtfOptions options = {});

    HybridBrtfEvaluationResult evaluate (
        double normalizedLateralPosition,
        HybridBrtfEvaluationMode mode = HybridBrtfEvaluationMode::preferPersonalHrir) const;

    bool isHybridReady() const noexcept;
    int getAnchorCount() const noexcept;
    juce::String describe() const;

private:
    struct Impl;
    explicit HybridBrtfField (std::shared_ptr<const Impl>);
    std::shared_ptr<const Impl> impl;
};
} // namespace xtc
