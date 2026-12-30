#pragma once
#include "LayoutSessionManifest.h"
#include <bit>
#include <map>
#include <span>
#include <stdexcept>

namespace xtc::spatial::measurement
{
enum class Coverage { unmeasured, planned };
struct Assignment
{
    Coverage state = Coverage::unmeasured;
    std::string speakerId;
    double yawDegrees {};
};
struct CoveragePlan
{
    std::vector<double> rotations;
    std::vector<Assignment> targets;
};

// Exact set cover for the desktop's <=32 directions. Minimise take count,
// breaking ties by total absolute yaw from neutral. Never infer height or LFE.
inline CoveragePlan planCoverage(const SpatialLayout& physical, const SpatialLayout& target)
{
    if (target.channels.size()>maximumVirtualChannels) throw std::invalid_argument("Too many targets");
    using Mask = std::uint32_t;
    const auto matches=[](const SpeakerDirection& p,const SpeakerDirection& t,double yaw)
    {
        return !p.isLfe && !t.isLfe && std::abs(p.elevationDegrees-t.elevationDegrees)<1.e-6
            && (std::abs(t.elevationDegrees)==90 || std::abs(std::remainder(p.azimuthDegrees-yaw-t.azimuthDegrees,360.))<1.e-6);
    };
    std::map<Mask,double> candidates;
    Mask reachable=0;
    const auto consider=[&](double yaw)
    {
        Mask mask=0;
        for (size_t i=0;i<target.channels.size();++i)
            for (const auto& p:physical.channels)
                if (matches(p,target.channels[i],yaw)) { mask |= Mask(1)<<i; break; }
        if (!mask) return;
        reachable |= mask;
        auto [it,added]=candidates.emplace(mask,yaw);
        if (!added && std::abs(yaw)<std::abs(it->second)) it->second=yaw;
    };
    consider(0);
    for (const auto& p:physical.channels)
        for (const auto& t:target.channels)
            consider(std::remainder(p.azimuthDegrees-t.azimuthDegrees,360.));

    struct Cost { int count {}; double travel {}, yaw {}; Mask rest {}; };
    std::map<Mask,Cost> cache;
    const auto solve=[&](auto&& self,Mask remaining)->Cost
    {
        if (!remaining) return {};
        if (auto found=cache.find(remaining);found!=cache.end()) return found->second;
        const auto first=Mask(1)<<std::countr_zero(remaining);
        Cost best {maximumVirtualChannels+1};
        for (auto [cover,yaw]:candidates)
        {
            if (!(cover&first)) continue;
            const auto rest=remaining&~cover;
            const auto next=self(self,rest);
            const auto travel=next.travel+std::abs(yaw);
            if (next.count+1<best.count || (next.count+1==best.count && travel<best.travel))
                best={next.count+1,travel,yaw,rest};
        }
        cache.emplace(remaining,best);
        return best;
    };
    CoveragePlan result;
    result.targets.resize(target.channels.size());
    while (reachable)
    {
        const auto choice=solve(solve,reachable);
        result.rotations.push_back(choice.yaw);
        for (size_t i=0;i<result.targets.size();++i)
            if ((reachable^choice.rest)&(Mask(1)<<i))
                for (const auto& p:physical.channels)
                    if (matches(p,target.channels[i],choice.yaw))
                    { result.targets[i]={Coverage::planned,p.id,choice.yaw}; break; }
        reachable=choice.rest;
    }
    return result;
}

inline Point headRay(const Sweep& s)
{
    const auto& d=s.speaker;
    const auto room=ListenerRotation::fromDegrees(d.azimuthDegrees,d.elevationDegrees,0).apply({100*d.distanceMetres,0,0});
    return s.stats.poseMean.transform().inverse().apply(room);
}

// Non-owning WAV windows use a shared onset interval for both ears to preserve ITD.
// Indices address immutable originals in the session, even for repeated directions.
struct SourceIndex { size_t take, sweep; };
struct RoomBrirView { std::vector<SourceIndex> entries; };
struct PhysicalOmniOrirView { std::vector<SourceIndex> entries; };
struct DirectWindow
{
    SourceIndex source;
    Point ray;
    std::span<const float> left,right;
    static constexpr ReceiverKind kind=ReceiverKind::windowedDirectBrir;
};
class HeadRelativeDirectView
{
public:
    // A fixed half-degree bin permits sub-degree tracking jitter. A bank
    // compares each observation to its centre, never to the previous sample.
    static constexpr double hatoToleranceDegrees=.5;
    HeadRelativeDirectView(TurnMode turn,double hatoDegrees) : mode(turn),hato(hatoDegrees) {}
    bool append(const LayoutSessionManifest& session,SourceIndex index,
                std::span<const float> left,std::span<const float> right,size_t begin,size_t count)
    {
        const auto& t=session.takes.at(index.take);
        const auto& s=t.sweeps.at(index.sweep);
        if (s.receiverKind!=ReceiverKind::earPairBrir || s.speaker.isLfe || !t.trackingEnabled
            || s.itdMismatch || s.stats.remeasure() || t.turnMode!=mode || t.torso.provenance==TorsoProvenance::unknown
            || !std::isfinite(hato) || !std::isfinite(t.torso.yawDegrees) || !std::isfinite(s.stats.poseMean.yawDegrees)
            || std::abs(std::remainder(s.stats.poseMean.yawDegrees-t.torso.yawDegrees-hato,360.))>hatoToleranceDegrees
            || !count || left.size()!=right.size() || count>=left.size() || begin>left.size()-count)
            return false;
        windows.push_back({index,headRay(s),left.subspan(begin,count),right.subspan(begin,count)});
        return true;
    }
    const auto& entries() const { return windows; }
private:
    TurnMode mode;
    double hato;
    std::vector<DirectWindow> windows;
};

struct PhysicalViews
{
    RoomBrirView brir;
    PhysicalOmniOrirView orir;
};
inline PhysicalViews physicalViews(const LayoutSessionManifest& session)
{
    PhysicalViews views;
    for (size_t i=0;i<session.takes.size();++i)
    {
        const auto& sweeps=session.takes[i].sweeps;
        for (size_t j=0;j<sweeps.size();++j)
        {
            if (sweeps[j].receiverKind==ReceiverKind::earPairBrir) views.brir.entries.push_back({i,j});
            if (sweeps[j].receiverKind==ReceiverKind::omniOrir) views.orir.entries.push_back({i,j});
        }
    }
    return views;
}

struct AcousticFlags
{
    bool deltaToaMismatch {}, itdMismatch {};
    bool remeasure() const { return deltaToaMismatch || itdMismatch; }
};
// Caller supplies loopback-referenced arrival times in seconds. Positive
// right-minus-left means earlier arrival at the left ear. No routing writes.
inline AcousticFlags crossCheck(const Sweep& s,const Sweep& reference,
    std::optional<double> loopbackDeltaSec,std::optional<double> rightMinusLeftSec,
    double toleranceSec=.0005)
{
    AcousticFlags flags;
    if (!s.stats.sampleCount || s.speaker.isLfe) return flags;
    const auto ray=headRay(s);
    if (loopbackDeltaSec && reference.stats.sampleCount && !reference.speaker.isLfe)
    {
        const auto distance=[](Point p){return std::hypot(p[0],p[1],p[2]);};
        const auto expected=(distance(ray)-distance(headRay(reference)))/34300.;
        flags.deltaToaMismatch=std::abs(*loopbackDeltaSec-expected)>toleranceSec;
    }
    if (rightMinusLeftSec && s.receiverKind==ReceiverKind::earPairBrir)
        flags.itdMismatch=std::abs(ray[1])>1 && std::abs(*rightMinusLeftSec)>1.e-5
            && std::signbit(ray[1])!=std::signbit(*rightMinusLeftSec);
    return flags;
}
}
