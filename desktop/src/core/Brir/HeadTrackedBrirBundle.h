#pragma once

#include "BrirData.h"
#include "HeadTracking/HeadTrackingTypes.h"

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

namespace xtc
{
/** Whether an anchor is used to render or reserved to validate the fitted field. */
enum class HeadTrackedBrirAnchorRole
{
    production,
    validation
};

/** A complete four-response BRIR captured at one horizontal head anchor. */
struct HeadTrackedBrirAnchor
{
    /** Stable, archive-safe identifier unique within one bundle. */
    juce::String id;

    HeadTrackedBrirAnchorRole role = HeadTrackedBrirAnchorRole::production;

    /** Normalised renderer coordinate in the closed interval [-1, +1]. */
    double canonicalLateralPosition = 0.0;

    /** Raw source coordinate on the calibrated lateral axis. */
    double rawLateralCoordinate = 0.0;
    head_tracking::LateralCoordinateSpace lateralCoordinateSpace =
        head_tracking::LateralCoordinateSpace::openTrackXCentimetres;

    /** Unmodified source-coordinate pose at the instant this anchor was accepted. */
    head_tracking::Pose6D rawPose;
    double capturedAtSeconds = 0.0;
    std::uint64_t poseSequence = 0;

    /** Source-native diagnostics; absent when the adapter does not publish them. */
    std::optional<double> rawLandmarkScore;
    std::optional<double> fitError;
    /** Stable tracker/device/axis compatibility key, not a display label. */
    juce::String trackingSource;

    /** Four impulse responses in fixed FLL, FLR, FRL, FRR order. */
    std::shared_ptr<BrirData> brir;
};

/**
    A measured, ordered lateral BRIR set for horizontal head tracking.

    Audio is deliberately never mirrored or resampled by this model.  The
    coordinate normalisation only assigns renderer coordinates to the measured
    anchors. `leftDirectionSign` is the sign of raw lateral (L - C); it
    lets a renderer map either supported source convention onto canonical
    lateral position, where left is negative and right is positive.
*/
struct HeadTrackedBrirBundle
{
    static constexpr int schemaVersion = 3;
    static constexpr std::array<const char*, 4> channelIds { "FLL", "FLR", "FRL", "FRR" };

    /** Strictly increasing canonical lateral position, from left to right. */
    std::vector<HeadTrackedBrirAnchor> anchors;

    double sampleRate = 0.0;
    int numSamples = 0;

    head_tracking::LateralCoordinateSpace lateralCoordinateSpace =
        head_tracking::LateralCoordinateSpace::openTrackXCentimetres;

    /** Positive C-to-L span in the source coordinate space. */
    double rawLateralSpan = 0.0;
    double centerRawLateralCoordinate = 0.0;
    double leftRawLateralDelta = 0.0;
    int leftDirectionSign = 0;
    double observedRightRawLateralDelta = 0.0;

    /** Canonical right-coordinate error, where zero is perfectly symmetric. */
    double observedRightResidualNormalized = 0.0;

    /** SHA-256 of the validated bundle.json; assigned when a bundle is loaded. */
    juce::String fingerprint;
};

struct HeadTrackedBrirBundleLoadResult
{
    std::shared_ptr<HeadTrackedBrirBundle> bundle;
    juce::String error;

    explicit operator bool() const noexcept { return bundle != nullptr; }
};

/** Strict, transactional .sparcbrir persistence for measured lateral BRIR sets. */
class HeadTrackedBrirBundleSerializer
{
public:
    /**
        Writes `bundle.json` and four mono IEEE float32 WAV assets per anchor
        into one ZIP.
        The target is only replaced after the staged archive has been loaded
        and fully validated.
    */
    static bool save (const juce::File& requested,
                      const HeadTrackedBrirBundle& bundle,
                      juce::String& error);

    /** Does not publish a partial bundle when validation fails. */
    static HeadTrackedBrirBundleLoadResult load (const juce::File& source);

    /** Performs the same model checks used by save without accessing disk. */
    static bool validate (const HeadTrackedBrirBundle& bundle,
                          juce::String& error);
};
} // namespace xtc
