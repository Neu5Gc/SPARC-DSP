#pragma once
#include "JuceIncludes.h"
#include "Spatialization/LayoutSessionManifest.h"
#include <optional>
#include <cmath>

namespace xtc::measurement_ui
{
// Listener frame is front, left, up. Guide distances use right, up, forward cm.
struct BrirPose
{
    double x{}, y{}, z{}, yaw{}, pitch{}, roll{};
    juce::String source;
    std::uint64_t reference{}, sequence{};
    bool estimated{};
    std::optional<double> landmarkScore;
    std::optional<spatial::measurement::Transform> cameraHead;
    void applyCamera(const spatial::measurement::CameraExtrinsics& camera)
    {
        if (!cameraHead || camera.source==spatial::measurement::Calibration::recenterAssumed) return;
        const auto room=fromWorld(spatial::measurement::poseOf(camera.T_room_cam * *cameraHead));
        x=room.x; y=room.y; z=room.z;
        yaw=room.yaw; pitch=room.pitch; roll=room.roll;
    }
    spatial::measurement::WorldPose world() const { return {{z,-x,y},yaw,pitch,roll}; }
    static BrirPose fromWorld(const spatial::measurement::WorldPose& p)
    {
        BrirPose result;
        result.x=-p.positionCm[1]; result.y=p.positionCm[2]; result.z=p.positionCm[0];
        result.yaw=p.yawDegrees; result.pitch=p.pitchDegrees; result.roll=p.rollDegrees;
        return result;
    }
    static BrirPose fromListener(const spatial::ListenerPose& pose)
    {
        const auto front = pose.rotation.apply({1,0,0});
        const auto left = pose.rotation.apply({0,1,0});
        const auto up = pose.rotation.apply({0,0,1});
        BrirPose p;
        p.x = -100 * pose.position[1]; p.y = 100 * pose.position[2]; p.z = 100 * pose.position[0];
        p.yaw = juce::radiansToDegrees(std::atan2(front[1], front[0]));
        p.pitch = juce::radiansToDegrees(std::atan2(front[2], std::hypot(front[0], front[1])));
        p.roll = juce::radiansToDegrees(std::atan2(left[2], up[2]));
        p.estimated = pose.positionEstimated;
        return p;
    }
    static juce::String angle(double degrees)
    {
        const auto v = juce::roundToInt(degrees);
        if (v == 0) return juce::String::fromUTF8("정면 0도");
        return juce::String::fromUTF8(v > 0 ? "왼쪽 " : "오른쪽 ") + juce::String(std::abs(v)) + juce::String::fromUTF8("도");
    }
};

struct BrirPoseGoal
{
    double x{}, z{}, yaw{};

    juce::String correction(const BrirPose& p) const
    {
        auto cm = [](const char* message, double error)
        {
            return juce::String::fromUTF8(message) + juce::String(juce::roundToInt(std::abs(error)))
                + juce::String::fromUTF8(" 센티미터 이동하세요.");
        };
        if (std::abs(p.z-z)>3) return cm(p.z>z ? "너무 앞입니다. 뒤로 " : "너무 뒤입니다. 앞으로 ",p.z-z);
        if (std::abs(p.x-x)>3) return cm(p.x>x ? "너무 오른쪽입니다. 왼쪽으로 " : "너무 왼쪽입니다. 오른쪽으로 ",p.x-x);
        if (std::abs(p.y)>4) return cm(p.y>0 ? "머리를 아래로 " : "머리를 위로 ", p.y);
        if (std::abs(p.pitch)>5) return juce::String::fromUTF8(p.pitch>0?"턱을 조금 내리세요.":"턱을 조금 올리세요.");
        if (std::abs(p.roll)>5) return juce::String::fromUTF8("머리 기울기를 바로잡으세요.");
        const auto change = std::remainder(yaw-p.yaw,360.);
        if (std::abs(change)<=2) return {};
        return BrirPose::angle(change) + juce::String::fromUTF8(change*p.yaw<0
            ? " 되돌리세요." : " 더 돌리세요.");
    }

    juce::var describe(const BrirPose& p) const
    {
        auto* m = new juce::DynamicObject();
        juce::var result(m);
        m->setProperty("position", "X"+juce::String(x,0)+"_Z"+juce::String(z,0));
        m->setProperty("xCm",p.x); m->setProperty("yCm",p.y); m->setProperty("zCm",p.z);
        m->setProperty("targetXCm",x); m->setProperty("targetZCm",z);
        m->setProperty("targetYawDegrees",yaw); m->setProperty("yawDegrees",p.yaw);
        m->setProperty("pitchDegrees",p.pitch); m->setProperty("rollDegrees",p.roll);
        m->setProperty("source",p.estimated?"webcam":"OpenTrack");
        m->setProperty("positionEstimated",p.estimated);
        m->setProperty("frame","recentered: right +X, up +Y, forward +Z (cm), left yaw positive");
        return result;
    }
};

inline juce::var legacySweepPose(const juce::var& start,const spatial::measurement::PoseStats& stats)
{
    if (!start.isObject() || stats.remeasure()) return start;
    auto p=BrirPose::fromWorld(stats.poseMean);
    p.estimated=bool(start["positionEstimated"]);
    return BrirPoseGoal{}.describe(p);
}

// Preserve world roles and room coordinates, expose the head-relative ray to the existing importer.
inline bool applyMeasuredPose(juce::DynamicObject& row, const juce::var& pose)
{
    if (!pose.isObject()) return true;
    const double az = row.getProperty("azimuthDegrees"), el = row.getProperty("elevationDegrees");
    const double distance = row.getProperty("distanceMetres");
    auto v = spatial::ListenerRotation::fromDegrees(az,el,0).apply({distance,0,0});
    v[0] -= double(pose["zCm"])*.01; v[1] += double(pose["xCm"])*.01; v[2] -= double(pose["yCm"])*.01;
    v = spatial::ListenerRotation::fromDegrees(pose["yawDegrees"],pose["pitchDegrees"],pose["rollDegrees"]).inverse().apply(v);
    const auto planar = std::hypot(v[0],v[1]), length = std::hypot(planar,v[2]);
    if (!(length>=.1 && length<=20)) return false;
    row.setProperty("roomAzimuthDegrees",az); row.setProperty("roomElevationDegrees",el);
    row.setProperty("roomDistanceMetres",distance);
    row.setProperty("azimuthDegrees",juce::radiansToDegrees(std::atan2(v[1],v[0])));
    row.setProperty("elevationDegrees",juce::radiansToDegrees(std::atan2(v[2],planar)));
    row.setProperty("distanceMetres",length);
    return true;
}
}
