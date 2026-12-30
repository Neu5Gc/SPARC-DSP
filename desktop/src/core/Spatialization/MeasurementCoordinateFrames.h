#pragma once
#include "SphericalHrtfBank.h"
#include <optional>

namespace xtc::spatial::measurement
{
// All bases are front, left, up in cm after sensor axis conversion.
enum class Frame { Camera, Room, Head, Torso };
enum class Calibration { calibratedFiducial, userMeasured, recenterAssumed };
enum class TurnMode { wholeBody, headOnly, mixed };
enum class TorsoProvenance { measuredExternal, userDeclared, estimated, unknown };
enum class ReceiverKind { earPairBrir, windowedDirectBrir, anechoicHrir, omniOrir };
using Point = std::array<double,3>;

struct Transform
{
    Point positionCm {};
    ListenerRotation rotation {};
    Point apply(Point v) const
    {
        v = rotation.apply(v);
        for (size_t i=0; i<3; ++i) v[i] += positionCm[i];
        return v;
    }
    Transform inverse() const
    {
        const auto r = rotation.inverse();
        const auto& p = positionCm;
        return {r.apply({-p[0],-p[1],-p[2]}),r};
    }
    Transform operator*(const Transform& local) const
    {
        return {apply(local.positionCm),rotation*local.rotation};
    }
};

struct CameraExtrinsics
{
    Transform T_room_cam;
    Calibration source = Calibration::recenterAssumed;
};

struct TorsoPose
{
    double yawDegrees {};
    TorsoProvenance provenance = TorsoProvenance::unknown;
    Point chairPivotOffsetCm {}; // pivot to neutral head centre
    Point chairArcCm() const
    {
        const auto& p = chairPivotOffsetCm;
        return Transform{{-p[0],-p[1],-p[2]},ListenerRotation::fromDegrees(yawDegrees,0,0)}.apply(p);
    }
};

struct CoordinateFrames
{
    CameraExtrinsics camera;
    Transform head, torso; // T_room_head and T_room_torso
    Transform toRoom(Frame f) const
    {
        switch (f)
        {
            case Frame::Camera: return camera.T_room_cam;
            case Frame::Head: return head;
            case Frame::Torso: return torso;
            case Frame::Room: return {};
        }
        return {};
    }
    Transform between(Frame from, Frame to) const { return toRoom(to).inverse()*toRoom(from); }
};

struct WorldPose
{
    Point positionCm {};
    double yawDegrees {}, pitchDegrees {}, rollDegrees {};
    Transform transform() const
    {
        return {positionCm, ListenerRotation::fromDegrees(yawDegrees,pitchDegrees,rollDegrees)};
    }
};

inline WorldPose poseOf(const Transform& t)
{
    auto front=t.rotation.apply({1,0,0}), left=t.rotation.apply({0,1,0}), up=t.rotation.apply({0,0,1});
    return {t.positionCm, juce::radiansToDegrees(std::atan2(front[1],front[0])),
        juce::radiansToDegrees(std::atan2(front[2],std::hypot(front[0],front[1]))),
        juce::radiansToDegrees(std::atan2(left[2],up[2]))};
}
}
