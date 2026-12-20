#pragma once
#include "HeadTracking/HeadTrackingService.h"
#include "HeadTracking/TrackingPositionEstimate.h"
#include "Xtc/SharedDummyHead/SharedTrackingModel.h"

namespace xtc::shared_tracking_ui
{
// Bounded control-path mapping. Native measured anchors remain unchanged;
// camera body-scale estimates are explicit and separate from movement calibration.
inline std::optional<double> normalizedCoordinate (
    const head_tracking::HeadTrackingRuntimeSnapshot& tracker,
    const shared_dummy_head::TrackingSettings& geometry, juce::String& error)
{
    if (tracker.state != head_tracking::HeadTrackingRuntimeState::tracking
        || ! tracker.freshness.isUsable() || ! tracker.hasReferencePose
        || ! tracker.source.latestPose || tracker.source.latestPose->sequence == 0)
    {
        error = "a fresh pose and Recenter reference are required.";
        return {};
    }
    double value = 0.0;
    if (geometry.motionAxis == 1)
    {
        if (! tracker.relativePose || ! head_tracking::isFinite (*tracker.relativePose)
            || ! std::isfinite (geometry.yawRangeDegrees) || geometry.yawRangeDegrees <= 0.0
            || (geometry.yawDirectionSign != 1 && geometry.yawDirectionSign != -1))
        {
            error = "valid yaw in degrees is required.";
            return {};
        }
        value = tracker.relativePose->yawDegrees * geometry.yawDirectionSign / geometry.yawRangeDegrees;
    }
    else if (tracker.config.inputSource == head_tracking::HeadTrackingInputSource::managedWebcam
             && geometry.webcamScaleMethod == 1)
    {
        const auto position = head_tracking::estimateTrackingPosition (tracker, geometry);
        if (! position.available || ! std::isfinite (geometry.lateralRangeCm) || geometry.lateralRangeCm <= 0.0)
        {
            error = position.detail.isNotEmpty() ? position.detail : "A valid lateral range is required.";
            return {};
        }
        value = position.xCm / geometry.lateralRangeCm;
    }
    else
    {
        if (! geometry.lateralCalibrationValid
            || geometry.lateralCalibrationSourceId.isEmpty()
            || geometry.lateralCalibrationSourceId != head_tracking::headTrackingSourceIdentity (tracker))
        {
            error = "calibrate a known rightward displacement in Head Tracking > Geometry & calibration; the tracker or coordinate version changed.";
            return {};
        }
        if (! tracker.relativeLateralCoordinate
            || ! head_tracking::isFinite (*tracker.relativeLateralCoordinate)
            || ! std::isfinite (geometry.lateralUnitsToCm)
            || std::abs (geometry.lateralUnitsToCm) < 1.0e-6
            || std::abs (geometry.lateralUnitsToCm) > 1.0e6
            || ! std::isfinite (geometry.lateralRangeCm) || geometry.lateralRangeCm <= 0.0)
        {
            error = "valid calibrated lateral coordinates are required.";
            return {};
        }
        value = tracker.relativeLateralCoordinate->value * geometry.lateralUnitsToCm / geometry.lateralRangeCm;
    }
    if (! std::isfinite (value))
    {
        error = "non-finite pose was rejected.";
        return {};
    }
    return value; // The selector handles outside [-1, +1] without clamping.
}
}
