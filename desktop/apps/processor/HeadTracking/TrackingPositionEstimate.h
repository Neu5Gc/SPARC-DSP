#pragma once
#include "HeadTracking/HeadTrackingService.h"
#include "Xtc/SharedDummyHead/SharedTrackingModel.h"
#include "Spatialization/SphericalHrtfBank.h"
#include <cmath>
namespace xtc::head_tracking
{
struct TrackingPositionEstimate
{
    bool available = false;
    bool estimated = false;
    double xCm = 0.0, yCm = 0.0, zCm = 0.0;
    juce::String detail;
};
// Native OSF v1.20.4 fixed face_3d points0/16 contour span. This is NOT an
// anatomical ear distance. The helper pins --no-3d-adapt1; user width is a proxy.
inline constexpr double openSeeFaceContourModelSpan = 0.9103539385344;
inline spatial::ListenerRotation cameraHeadRotationFromNeutral(const Pose6D& p,int yawSign)noexcept
{
    const auto raw=[&](const Pose6D& v){return spatial::ListenerRotation::fromDegrees(v.rollDegrees+90,yawSign*v.yawDegrees,-v.pitchDegrees-180);};
    const spatial::ListenerRotation basis{.5,-.5,-.5,.5};
    return basis*raw({}).inverse()*raw(p)*basis.inverse();
}
inline TrackingPositionEstimate estimateTrackingPosition (
    const HeadTrackingRuntimeSnapshot& snapshot, const shared_dummy_head::TrackingSettings& settings)
{
    TrackingPositionEstimate result;
    if (! snapshot.freshness.isUsable() || snapshot.state != HeadTrackingRuntimeState::tracking
        || ! snapshot.hasReferencePose || ! snapshot.source.latestPose)
    {
        result.detail = "Fresh tracking and Recenter are required."; return result;
    }
    if (snapshot.config.inputSource == HeadTrackingInputSource::openTrackUdp)
    {
        if (snapshot.relativePose && isFinite (*snapshot.relativePose))
        {
            result.available = true;
            result.xCm = snapshot.relativePose->xCentimetres;
            result.yCm = snapshot.relativePose->yCentimetres;
            result.zCm = snapshot.relativePose->zCentimetres;
            result.detail = "OpenTrack coordinates in cm; axes follow the sender.";
        }
        return result;
    }
    result.estimated = true;
    if (! snapshot.referenceSample || ! snapshot.referenceSample->cameraPose
        || ! snapshot.source.latestPose->cameraPose)
    {
        result.detail = "No camera position reference. Recenter with the webcam active."; return result;
    }
    if (! isFinite (snapshot.referenceSample->pose) || ! isFinite (snapshot.source.latestPose->pose))
    { result.detail = "Invalid camera orientation."; return result; }
    const auto& reference = snapshot.referenceSample->cameraPose->translation;
    const auto& current = snapshot.source.latestPose->cameraPose->translation;
    const auto width = settings.earSpacingCm + settings.faceWidthOffsetCm;
    if (! std::isfinite (width) || width < 5.0 || width > 35.0)
    { result.detail = "Estimated face width is outside 5..35 cm."; return result; }
    for (int i = 0; i < 3; ++i)
        if (! std::isfinite (reference[i]) || ! std::isfinite (current[i]))
        { result.detail = "Invalid camera position."; return result; }
    if (std::abs (reference[2]) < 1.0e-6 || std::abs (current[2]) < 1.0e-6
        || std::signbit (reference[2]) != std::signbit (current[2]))
    { result.detail = "Camera depth branch changed. Recenter after tracking stabilises."; return result; }
    const auto scale = width / openSeeFaceContourModelSpan;
    if (! std::isfinite (settings.noseToHeadCentreCm) || settings.noseToHeadCentreCm < 0.0 || settings.noseToHeadCentreCm > 20.0)
    { result.detail = "Nose-to-head-centre offset is outside 0..20 cm."; return result; }
    // OSF solves PnP with row/column input; raw X is vertical and raw Y horizontal.
    // On its usual negative-depth branch, +tY/right, +tX/up, +tZ/toward camera.
    const auto sign = reference[2] < 0.0 ? 1.0 : -1.0;
    const auto centre = [&] (const PoseSample& sample)
    {
        const auto& t = sample.cameraPose->translation;
        if(sign>0)
        {
            // Use the same OpenCV quaternion composition as the audio adapter.
            // Euler-order approximation makes combined yaw/pitch/roll look
            // like translation even when the actual head centre stays fixed.
            const auto nose=cameraHeadRotationFromNeutral(sample.pose,settings.yawDirectionSign).apply({settings.noseToHeadCentreCm,0,0});
            return std::array<double,3>{scale*t[1]+nose[1],scale*t[0]-nose[2],scale*t[2]-nose[0]};
        }
        // Work in physical listener axes before subtracting the rotating offset.
        // Forward = Rz(-roll) * Ry(yaw) * Rx(-pitch) * (0, 0, 1).
        // Positive-depth PnP reverses the horizontal/vertical rotation basis too.
        // Subtracting it removes the nose arc during rotation about a fixed centre.
        const auto p = juce::degreesToRadians (sample.pose.pitchDegrees);
        const auto y = juce::degreesToRadians (sample.pose.yawDegrees);
        const auto r = juce::degreesToRadians (sample.pose.rollDegrees);
        const auto d = settings.noseToHeadCentreCm;
        return std::array<double, 3> {
            sign * scale * t[1] - sign * d * (std::cos (r) * std::sin (y) * std::cos (p) + std::sin (r) * std::sin (p)),
            sign * scale * t[0] - sign * d * (-std::sin (r) * std::sin (y) * std::cos (p) + std::cos (r) * std::sin (p)),
            sign * scale * t[2] - d * std::cos (y) * std::cos (p)
        };
    };
    const auto referenceCentre = centre (*snapshot.referenceSample);
    const auto currentCentre = centre (*snapshot.source.latestPose);
    result.xCm = currentCentre[0] - referenceCentre[0];
    result.yCm = currentCentre[1] - referenceCentre[1];
    result.zCm = currentCentre[2] - referenceCentre[2];
    result.available = std::isfinite (result.xCm) && std::isfinite (result.yCm) && std::isfinite (result.zCm);
    if (result.available && (std::abs (result.xCm) > 200.0 || std::abs (result.yCm) > 200.0 || std::abs (result.zCm) > 200.0))
        result.available = false;
    result.detail = result.available
        ? "Estimated head-centre position; +X your right, +Y up, +Z toward camera. Ears are not measured."
        : "Camera position exceeds the supported 2 m reference range.";
    return result;
}
}
