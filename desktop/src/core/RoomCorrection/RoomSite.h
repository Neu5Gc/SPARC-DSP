#pragma once
#include "../Spatialization/ListeningPlan.h"
#include "../Spatialization/SphericalHrtfBank.h"
namespace xtc::room
{
struct Site
{
    enum Sensor
    {
        left,
        right,
        omni
    } sensor = omni;
    spatial::ListenerPose listener{};
    std::array<double, 3> emitterMetres{};
    std::uint64_t seat = 0, capture = 0, frameId = 0, monotonicNs = 0;
};
// Canonical WAV order. Site IDs label captures, not tracked translations.
inline Site measurementSite(unsigned index) noexcept
{
    Site s;
    s.sensor = index == 6 ? Site::omni : (index % 2 ? Site::right : Site::left);
    s.seat = index == 6 ? 0 : index / 2;
    s.capture = index / 2;
    return s;
}
// Non-owning common pose source. Frame ID is the caller's capture frame.
struct TrackingPort
{
    const spatial::PosePort &source;
    bool tryLatest(std::uint64_t frameId, Site &dst) const noexcept
    {
        spatial::ListenerPose pose;
        std::uint64_t time = 0;
        if (!source.latest(pose, time) || !pose.valid() || time < dst.monotonicNs)
            return false;
        dst.listener = pose;
        dst.frameId = frameId;
        dst.monotonicNs = time;
        return true;
    }
};
} // namespace xtc::room
