#pragma once
#include "MeasurementCoordinateFrames.h"
#include "SpatialLayout.h"
#include <algorithm>

namespace xtc::spatial::measurement
{
// Control-thread observations timestamped by the published capture cursor.
// A missing pose denotes a lost observation, never a neutral listener.
struct Observation
{
    int sample {};
    std::optional<WorldPose> pose;
    std::optional<double> landmarkScore;
};

struct PoseStats
{
    WorldPose poseMean, poseStd;
    double maxDriftCm {}, maxDriftDeg {};
    int trackingDropoutCount {}, sampleCount {};
    std::optional<double> minLandmarkScore;
    bool remeasure() const
    {
        return sampleCount < 2 || trackingDropoutCount || maxDriftCm > 1.5 || maxDriftDeg > 2;
    }
};

inline PoseStats statistics(const std::vector<Observation>& observations, int begin, int end,
                            int maxGapSamples=14400) // 300 ms at 48 kHz
{
    PoseStats s;
    // Observations are ordered by capture cursor. Count each contiguous
    // outage once, including gaps crossing sweep boundaries or the tail.
    int previous=0;
    bool dropout=false;
    const auto gap=[&](int next)
    {
        if (next-previous>maxGapSamples && previous<end && next>begin && !dropout)
        {
            ++s.trackingDropoutCount;
            dropout=true;
        }
    };
    using Values = std::array<double,6>;
    Values origin {}, mean {}, m2 {};
    for (const auto& o : observations)
    {
        if (!o.pose)
        {
            if (o.sample>=begin && o.sample<end && !dropout)
            {
                ++s.trackingDropoutCount;
                dropout=true;
            }
            continue;
        }
        const auto& p = *o.pose;
        Values v {p.positionCm[0],p.positionCm[1],p.positionCm[2],p.yawDegrees,p.pitchDegrees,p.rollDegrees};
        if (!std::all_of(v.begin(),v.end(),[](double x){return std::isfinite(x);}))
        {
            if (o.sample>=begin && o.sample<end && !dropout) ++s.trackingDropoutCount;
            if (o.sample>=begin && o.sample<end) dropout=true;
            continue;
        }
        gap(o.sample);
        if (o.sample>=end) break;
        previous=o.sample;
        dropout=false;
        if (o.sample<begin) continue;
        if (o.landmarkScore && std::isfinite(*o.landmarkScore)
            && (!s.minLandmarkScore || *o.landmarkScore < *s.minLandmarkScore))
            s.minLandmarkScore = o.landmarkScore;
        if (s.sampleCount==0) origin = v;
        ++s.sampleCount;
        // Unwrap around the first valid observation (stationary sweep).
        for (size_t i=0; i<v.size(); ++i)
        {
            if (i>=3) v[i] = origin[i]+std::remainder(v[i]-origin[i],360.);
            const auto delta = v[i]-mean[i];
            mean[i] += delta/s.sampleCount;
            m2[i] += delta*(v[i]-mean[i]);
        }
        s.maxDriftCm = std::max(s.maxDriftCm,std::hypot(v[0]-origin[0],v[1]-origin[1],v[2]-origin[2]));
        const auto relative = ListenerRotation::fromDegrees(origin[3],origin[4],origin[5]).inverse()*p.transform().rotation;
        s.maxDriftDeg = std::max(s.maxDriftDeg,juce::radiansToDegrees(2*std::acos(std::min(1.,std::abs(relative.w)))));
    }
    gap(end);
    if (s.sampleCount)
    {
        for (auto& x : m2) x=std::sqrt(std::max(0.,x/s.sampleCount));
        for (size_t i=3;i<6;++i) mean[i]=std::remainder(mean[i],360.);
        const auto pose=[](const Values& v){return WorldPose{{v[0],v[1],v[2]},v[3],v[4],v[5]};};
        s.poseMean=pose(mean);
        s.poseStd=pose(m2);
    }
    return s;
}

struct Sweep
{
    juce::String sweepId, physicalSpeakerId;
    SpeakerDirection speaker;
    ReceiverKind receiverKind = ReceiverKind::earPairBrir;
    int firstWavChannel = 1; // 1-based, adjacent L/R for ear pairs
    double audioStartSec {}, audioEndSec {};
    PoseStats stats;
    std::optional<double> itdSec;
    bool itdMismatch {};
};

struct Take
{
    juce::String takeId, wavFile, bundle;
    CameraExtrinsics camera;
    TurnMode turnMode = TurnMode::wholeBody;
    TorsoPose torso;
    bool trackingEnabled {}, managedWebcam {};
    void selectCamera(bool hasCameraPose,CameraExtrinsics requested)
    {
        managedWebcam=hasCameraPose;
        camera=managedWebcam && requested.source!=Calibration::recenterAssumed ? requested : CameraExtrinsics{};
    }
    bool calibrationApplied() const
    {
        return trackingEnabled && managedWebcam && camera.source!=Calibration::recenterAssumed;
    }
    std::vector<Sweep> sweeps;
};

inline juce::var poseJson(const WorldPose& p)
{
    juce::var v(new juce::DynamicObject());
    v.getDynamicObject()->setProperty("positionCm",juce::Array<juce::var>{p.positionCm[0],p.positionCm[1],p.positionCm[2]});
    v.getDynamicObject()->setProperty("yawDegrees",p.yawDegrees);
    v.getDynamicObject()->setProperty("pitchDegrees",p.pitchDegrees);
    v.getDynamicObject()->setProperty("rollDegrees",p.rollDegrees);
    return v;
}

struct LayoutSessionManifest
{
    juce::String sessionId;
    std::vector<Take> takes;

    // Each export is a new directory. Previous WAVs and sidecars stay in place.
    // Re-exporting a frozen capture only changes its bundle in the new snapshot.
    void appendExport(const Take& take)
    {
        if (sessionId.isEmpty()) sessionId=juce::Uuid().toString();
        std::erase_if(takes,[&](const auto& t){return t.takeId==take.takeId;});
        takes.push_back(take);
    }

    bool writeBeside(const juce::File& wav)
    {
        if (takes.empty() || !wav.existsAsFile()) return false;
        auto& take=takes.back();
        const auto file=wav.getSiblingFile("layout-session-v2.json");
        if (file.exists() || take.sweeps.empty()) return false;
        take.wavFile=wav.getFileName();
        take.bundle=wav.getParentDirectory().getFileName();
        return file.replaceWithText(juce::JSON::toString(json()));
    }

    juce::var json() const
    {
        constexpr const char* calibration[]{"calibratedFiducial","userMeasured","recenterAssumed"};
        constexpr const char* turns[]{"wholeBody","headOnly","mixed"};
        constexpr const char* provenance[]{"measuredExternal","userDeclared","estimated","unknown"};
        constexpr const char* kinds[]{"earPairBrir","windowedDirectBrir","anechoicHrir","omniOrir"};
        juce::var root(new juce::DynamicObject());
        auto& object=*root.getDynamicObject();
        object.setProperty("format","SPARC-layout-session-v2");
        object.setProperty("sessionId",sessionId);
        object.setProperty("frame","Room cm: front, left, up. Left yaw positive. Playback seconds from sequence start.");
        object.setProperty("poseClock","Capture cursor at tracker poll. Drift from first valid sample. Population std.");
        juce::Array<juce::var> rows;
        for (const auto& t : takes)
        {
            juce::var row(new juce::DynamicObject());
            auto& r=*row.getDynamicObject();
            r.setProperty("takeId",t.takeId);
            r.setProperty("wavFile",t.wavFile);
            r.setProperty("bundle",t.bundle); // sibling directory under the common export parent
            r.setProperty("trackingEnabled",t.trackingEnabled);
            r.setProperty("turnMode",t.trackingEnabled ? juce::var(turns[int(t.turnMode)]) : juce::var());
            r.setProperty("torsoProvenance",provenance[int(t.torso.provenance)]);
            r.setProperty("torsoYawDegrees",t.torso.provenance==TorsoProvenance::unknown ? juce::var() : juce::var(t.torso.yawDegrees));
            const auto& p=t.torso.chairPivotOffsetCm;
            r.setProperty("chairPivotOffsetCm",juce::Array<juce::var>{p[0],p[1],p[2]});
            r.setProperty("poseBasis",!t.trackingEnabled ? "untracked" : !t.managedWebcam ? "openTrackRecentered"
                : t.calibrationApplied() ? "cameraToRoom" : "webcamRecentered");
            r.setProperty("calibrationApplied",t.calibrationApplied());
            r.setProperty("T_room_cam",t.calibrationApplied() ? poseJson(poseOf(t.camera.T_room_cam)) : juce::var());
            r.setProperty("calibration",t.trackingEnabled && t.managedWebcam
                ? juce::var(calibration[int(t.camera.source)]) : juce::var());
            juce::Array<juce::var> events;
            for (const auto& e : t.sweeps)
            {
                juce::var event(new juce::DynamicObject());
                auto& q=*event.getDynamicObject();
                q.setProperty("sweepId",e.sweepId);
                q.setProperty("physicalSpeakerId",e.physicalSpeakerId);
                q.setProperty("directionId",juce::String(e.speaker.id));
                q.setProperty("isLfe",e.speaker.isLfe);
                q.setProperty("roomAzimuthDegrees",e.speaker.azimuthDegrees);
                q.setProperty("roomElevationDegrees",e.speaker.elevationDegrees);
                q.setProperty("roomDistanceMetres",e.speaker.distanceMetres);
                q.setProperty("receiverKind",kinds[int(e.receiverKind)]);
                q.setProperty("firstWavChannel",e.firstWavChannel);
                q.setProperty("audioStartSec",e.audioStartSec);
                q.setProperty("audioEndSec",e.audioEndSec);
                const auto& s=e.stats;
                q.setProperty("poseMean",s.sampleCount ? poseJson(s.poseMean) : juce::var());
                const auto mean=q.getProperty("poseMean");
                q.setProperty("listenerWorldPose",mean);
                if (s.sampleCount && t.torso.provenance!=TorsoProvenance::unknown)
                    q.setProperty("hatoDegrees",std::remainder(s.poseMean.yawDegrees-t.torso.yawDegrees,360.));
                q.setProperty("poseStd",s.sampleCount ? poseJson(s.poseStd) : juce::var());
                q.setProperty("maxDriftCm",s.maxDriftCm);
                q.setProperty("maxDriftDeg",s.maxDriftDeg);
                q.setProperty("trackingDropoutCount",s.trackingDropoutCount);
                q.setProperty("minLandmarkScore",s.minLandmarkScore ? juce::var(*s.minLandmarkScore) : juce::var());
                q.setProperty("sampleCount",s.sampleCount);
                q.setProperty("itdRightMinusLeftSec",e.itdSec ? juce::var(*e.itdSec) : juce::var());
                q.setProperty("itdMismatch",e.itdMismatch);
                q.setProperty("remeasure",e.itdMismatch || (t.trackingEnabled && s.remeasure()));
                events.add(event);
            }
            r.setProperty("sweeps",events);
            rows.add(row);
        }
        object.setProperty("takes",rows);
        return root;
    }
};
}
