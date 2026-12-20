#pragma once

#include "Brir/BrirData.h"
#include "SharedDummyHeadTypes.h"

#include <array>

namespace xtc::shared_dummy_head
{
/** Parameters for an explicit synthetic shared-HRTF tracking model.
    The reference width is a model assumption, not a measured 5128 dimension.
    Positive lateral displacement and yaw both mean listener right.
*/
struct TrackingSettings
{
    int acousticModel = 0; // 0: legacy; 1: sphere; 2: geometry-linked 5128
    // New model uses actual equal speaker-to-head slant range, never the legacy forward distance.
    double speakerDistanceCm = 150.0;
    int hrtfElevationDegrees = 0;
    int hrtfEarReference = 1; // 1: mirror left-ear profile; 2: mirror right-ear profile.
    int templateTiming = 1; // 1: model-assumed common arrival; 0: stored timing comparison.
    double speakerHeightCm = 0.0; // Above the head centre; used only by the analytic model.
    double earSpacingCm = 17.5;
    double referenceEarSpacingCm = 17.5;
    double speakerSpacingCm = 150.0;
    double listeningDistanceCm = 130.0;
    double lateralRangeCm = 4.0;
    double yawRangeDegrees = 15.0;
    int motionAxis = 0; // 0: lateral only; 1: yaw only
    double lateralUnitsToCm = 1.0;
    bool lateralCalibrationValid = false;
    juce::String lateralCalibrationSourceId;
    int yawDirectionSign = 1;
    // Listener/tracker controls are also used in Personal-Tracking. The width
    // estimate is an explicit proxy for the fixed OSF facial contour, not ears.
    int webcamScaleMethod = 1; // 0: measured lateral move; 1: ear-spacing estimate.
    double faceWidthOffsetCm = 0.0; // Estimated contour span = ear spacing + offset.
    double noseToHeadCentreCm = 9.0; // Approximate backward offset from tracked nose to ear-midpoint plane.
    bool mirrorTrackingView = true; // Display only, never changes measured anchors.

    void sanitise() noexcept;
    bool operator== (const TrackingSettings&) const noexcept = default;
};

inline constexpr std::array<double, 5> sharedTrackingCellCoordinates { -1.0, -0.5, 0.0, 0.5, 1.0 };

struct TrackingBankBuildResult
{
    // These are synthetic transfer functions, never measured HeadTrackedBrirBundle data.
    std::array<std::shared_ptr<BrirData>, 5> measurements;
    juce::String error;
    juce::String summary;
    // Added once to every path in every cell, in samples at the source rate.
    double commonDelaySamples = 0.0;
    // Legacy: SOFA Data.Delay + manual cross offset + geometry delta.
    // Analytic: head-centre propagation delta; diffraction phase is in the HRIR.
    // Storage order is FLL, FLR, FRL, FRR. Final delay adds commonDelaySamples.
    std::array<std::array<double, 4>, 5> pathDelaySamples {};
    std::array<std::array<double, 4>, 5> pathGains {};

    explicit operator bool() const noexcept;
};

// Offline/control-worker functions. Never call from an audio callback.
TrackingBankBuildResult buildSharedTrackingBank (Settings hrir, TrackingSettings geometry,
    const std::array<double,5>& coordinates = sharedTrackingCellCoordinates);
TrackingBankBuildResult buildSharedTrackingBank (std::shared_ptr<const SofaSource> source,
                                                 Settings hrir, TrackingSettings geometry,
                                                 const std::array<double,5>& coordinates = sharedTrackingCellCoordinates);
// Static geometry modes use the same centre source and common delay as tracking.
BuildResult buildSharedStaticBrir (Settings hrir, TrackingSettings geometry);
juce::String describeSharedTrackingSettings (const TrackingSettings&);
} // namespace xtc::shared_dummy_head
