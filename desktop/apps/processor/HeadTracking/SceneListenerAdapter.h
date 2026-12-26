#pragma once
#include "HeadTrackingService.h"
#include "TrackingPositionEstimate.h"
#include "Spatialization/SphericalHrtfBank.h"

namespace xtc::head_tracking
{
// Control path only. nullopt means HOLD, rather than inventing a zero pose for
// stale/missing/unreferenced input. The source service owns freshness/references.
inline std::optional<spatial::ListenerRotation> sceneListenerRotation(
    const HeadTrackingRuntimeSnapshot& tracker,int yawDirectionSign)noexcept
{
    if(!tracker.config.enabled)return spatial::ListenerRotation{};
    if(tracker.state!=HeadTrackingRuntimeState::tracking||!tracker.freshness.isUsable()
        ||!tracker.source.latestPose||!tracker.referenceSample||(yawDirectionSign!=1&&yawDirectionSign!=-1)
        ||!isFinite(tracker.source.latestPose->pose)||!isFinite(tracker.referenceSample->pose))return {};
    // OpenTrack / neutral OSF convention: yaw/roll right, pitch up. Renderer
    // front/left/up convention: yaw left, pitch up, roll right. Recenter is a
    // relative quaternion; subtracting yaw/pitch/roll is wrong for combined turns.
    spatial::ListenerRotation q;
    if(tracker.config.inputSource==HeadTrackingInputSource::managedWebcam)
    {
        // OSF sends OpenCV RQDecomp3x3 XYZ angles. Neutral UI angles are only
        // an offset/sign presentation, not a renderer ZYX orientation. Undo
        // OpenSeeFacePacketParser::toSparcNeutralPose, reconstruct Rz*Ry*Rx,
        // then change the head-model basis (X,Y,Z)->(left,-up,-front).
        const auto raw=[&](const Pose6D& p){return spatial::ListenerRotation::fromDegrees(p.rollDegrees+90,yawDirectionSign*p.yawDegrees,-p.pitchDegrees-180);};
        const spatial::ListenerRotation basis{.5,-.5,-.5,.5};
        q=basis*raw(tracker.referenceSample->pose).inverse()*raw(tracker.source.latestPose->pose)*basis.inverse();
    }
    else
    {
        const auto rotation=[&](const Pose6D& p){return spatial::ListenerRotation::fromDegrees(-yawDirectionSign*p.yawDegrees,p.pitchDegrees,p.rollDegrees);};
        q=rotation(tracker.referenceSample->pose).inverse()*rotation(tracker.source.latestPose->pose);
    }
    return q.valid()?std::optional<spatial::ListenerRotation>(q):std::nullopt;
}
// The tracked pose without the movement range of the headphone filter model, for
// guides that have to tell a listener who moved too far how to come back.
inline std::optional<spatial::ListenerPose> trackedListenerPose(
    const HeadTrackingRuntimeSnapshot& tracker,const shared_dummy_head::TrackingSettings& settings)noexcept
{
    const auto q=sceneListenerRotation(tracker,settings.yawDirectionSign);if(!q)return {};
    spatial::ListenerPose result;result.rotation=*q;if(!tracker.config.enabled)return result;
    if(tracker.config.inputSource==HeadTrackingInputSource::managedWebcam)
    {
        // The older image-X movement calibration has no metric camera-depth
        // scale. Do not silently replace it with the face-width approximation.
        if(settings.webcamScaleMethod!=1||!tracker.referenceSample||!tracker.referenceSample->cameraPose
            ||!tracker.source.latestPose||!tracker.source.latestPose->cameraPose
            ||tracker.referenceSample->cameraPose->translation[2]>=0
            ||tracker.source.latestPose->cameraPose->translation[2]>=0)return {};
    }
    const auto position=estimateTrackingPosition(tracker,settings);if(!position.available)return {};
    // Camera-facing neutral reference: front=toward camera,left=-camera right.
    // The display mirror preference never changes these acoustic coordinates.
    result.position={position.zCm*.01,-position.xCm*.01,position.yCm*.01};result.positionEstimated=position.estimated;
    if(tracker.config.inputSource==HeadTrackingInputSource::managedWebcam&&tracker.referenceSample)
        result.position=cameraHeadRotationFromNeutral(tracker.referenceSample->pose,settings.yawDirectionSign).inverse().apply(result.position);
    for(double metres:result.position)if(!std::isfinite(metres))return {};
    return result;
}
inline std::optional<spatial::ListenerPose> sceneListenerPose(
    const HeadTrackingRuntimeSnapshot& tracker,const shared_dummy_head::TrackingSettings& settings)noexcept
{
    const auto pose=trackedListenerPose(tracker,settings);
    return pose&&pose->valid()?pose:std::nullopt;
}
}
