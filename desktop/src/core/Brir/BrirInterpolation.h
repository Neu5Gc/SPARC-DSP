#pragma once

#include "BrirData.h"

#include <array>
#include <memory>
#include <vector>

namespace xtc
{
/** Offline-only controls for plant-BRIR interpolation. */
struct BrirInterpolationOptions
{
    /**
        Expected direct-arrival sample in a capture-aligned BRIR. Negative keeps
        the generic whole-response detector. SPARC measurements are cropped so
        their validated direct arrival is near ProcessingOptions::preRollSamples.
    */
    double expectedDirectSample = -1.0;
    /** Allowed arrival lead relative to expectedDirectSample. */
    double directSearchBeforeSeconds = 0.0015;
    /** Allowed arrival lag relative to expectedDirectSample. */
    double directSearchAfterSeconds = 0.003;
    /** Nearby lobes treated as one direct-arrival wavelet. */
    double directWaveletClusterSeconds = 0.0006;
    /** Minimum direct peak relative to the strongest sample in the response. */
    double minimumExpectedDirectPeakRelativeDb = -60.0;
    /** Direct plus early-reflection region. 2048 samples at 48 kHz. */
    double earlyWindowSeconds = 2048.0 / 48000.0;
    /** Complementary zero-phase low/high split used in the early region. */
    double lowHighSplitHz = 150.0;
    /** Raised-cosine merge from the warped early response to the late tail. */
    double earlyLateOverlapSeconds = 0.005;
    int maximumEarlyLandmarks = 12;
    double minimumLandmarkSpacingSeconds = 100.0 / 48000.0;
};

struct BrirInterpolationPathDiagnostics
{
    double firstDirectSample = -1.0;
    double secondDirectSample = -1.0;
    double interpolatedDirectSample = -1.0;
    double firstDirectPeakRelativeDb = -180.0;
    double secondDirectPeakRelativeDb = -180.0;
    bool usedExpectedDirectWindow = false;
    int matchedLandmarkCount = 0;
    bool usedLandmarkWarp = false;
    bool usedDirectAlignmentFallback = false;
    bool usedNearestTailFallback = false;
};

struct BrirInterpolationDiagnostics
{
    std::array<BrirInterpolationPathDiagnostics, 4> paths;
    juce::String warning;
};

struct BrirInterpolationResult
{
    std::shared_ptr<BrirData> brir;
    BrirInterpolationDiagnostics diagnostics;
    juce::String error;

    explicit operator bool() const noexcept { return brir != nullptr; }
};

/** Validates controls without performing interpolation or inspecting audio. */
bool validateBrirInterpolationOptions (const BrirInterpolationOptions& options,
                                       double sampleRate,
                                       int numSamples,
                                       juce::String& error);

/**
    Interpolates two compatible four-path plant BRIRs before XTC inversion.

    Endpoints return the original BRIR pointer exactly.  For interior weights,
    each FLL/FLR/FRL/FRR response is independently split into complementary
    low/high early components. The low component and late tail are blended
    after direct-arrival alignment; the high early component is additionally
    warped through ordered matched reflection landmarks. This deliberately
    avoids interpolating final inverse FIR filters.
*/
BrirInterpolationResult interpolateBrir (const std::shared_ptr<BrirData>& first,
                                          const std::shared_ptr<BrirData>& second,
                                          double weight,
                                          BrirInterpolationOptions options = {});

struct InterpolatedBrirNode
{
    double normalizedLateralPosition = 0.0;
    std::shared_ptr<BrirData> brir;
    bool isMeasuredAnchor = false;
    BrirInterpolationDiagnostics diagnostics;
};

struct InterpolatedBrirBankResult
{
    std::vector<InterpolatedBrirNode> nodes;
    int virtualNodeCount = 0;
    int landmarkWarpedPathCount = 0;
    int directAlignmentFallbackPathCount = 0;
    int nearestTailFallbackPathCount = 0;
    juce::String diagnosticsSummary;
    juce::String error;

    explicit operator bool() const noexcept { return error.isEmpty() && ! nodes.empty(); }
};

/**
    Produces a sorted normalised bank from measured L/C/R anchors.  A value of
    `subdivisionsPerSpan == 4` gives [-1, -.75, -.5, -.25, 0, .25, .5, .75, 1].
    The L, C, and R nodes retain their exact input shared_ptr identity.
*/
InterpolatedBrirBankResult buildInterpolatedLateralBrirBank (
    const std::shared_ptr<BrirData>& left,
    const std::shared_ptr<BrirData>& centre,
    const std::shared_ptr<BrirData>& right,
    int subdivisionsPerSpan = 4,
    BrirInterpolationOptions options = {});
} // namespace xtc
