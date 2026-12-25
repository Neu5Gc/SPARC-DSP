#pragma once
#include "SweepResponseManifest.h"
#include "SphericalHrtfBank.h"
#include <juce_cryptography/juce_cryptography.h>
#include <algorithm>
#include <functional>
#include <map>
#include <set>

namespace xtc::spatial
{
namespace measured_yaw_import
{
inline bool number(const juce::var& v)
{
    return (v.isDouble()||v.isInt()||v.isInt64()) && std::isfinite(double(v));
}
inline bool index(const juce::var& v,int low,int high)
{
    return (v.isInt()||v.isInt64()) && double(v)>=low && double(v)<=high;
}

// The hardware map is shared by all takes, even when each WAV packs
// its channels differently. SUB channels are checked but never rendered.
struct Capture
{
    struct Output
    {
        int physical;
        double trim;
        bool operator==(const Output&) const = default;
    };
    std::map<std::string,Output> outputs;
    int left=0,right=0;
    bool operator==(const Capture&) const = default;

    bool read(const juce::var& manifest)
    {
        const auto* rows=manifest["channels"].getArray();
        if(!rows || rows->size()<4 || rows->size()>64)return false;
        std::set<int> used;
        std::set<std::pair<std::string,bool>> ears;
        for(const auto& row:*rows)
        {
            const auto id=row["directionId"].toString().toStdString();
            const bool isLeft=row["receiver"].toString()=="leftEar";
            if((!isLeft&&row["receiver"].toString()!="rightEar") || !ears.emplace(id,isLeft).second
                || !index(row["physicalOutput"],1,128) || !index(row["physicalMicrophoneInput"],1,256)
                || !index(row["physicalMicChannel"],0,255) || !index(row["wavChannel"],1,rows->size())
                || !number(row["measurementTrimDb"]))return false;
            const int input=int(row["physicalMicrophoneInput"]);
            int& mic=isLeft?left:right;
            if((mic!=0&&mic!=input) || int(row["physicalMicChannel"])!=input-1)return false;
            mic=input;
            const Output out{int(row["physicalOutput"]),double(row["measurementTrimDb"])};
            const auto [it,added]=outputs.emplace(id,out);
            if(added ? !used.insert(out.physical).second : it->second!=out)return false;
        }
        return ears.size()==2*outputs.size() && left!=right && outputs.count("FL") && outputs.count("FR");
    }
};

inline bool poseValid(const juce::var& p)
{
    for(const auto* field:{"yawDegrees","targetYawDegrees","pitchDegrees","rollDegrees"})
        if(!number(p[field]))return false;
    const auto source=p["source"].toString();
    return (source=="webcam"||source=="OpenTrack")
        && std::abs(double(p["pitchDegrees"]))<=5 && std::abs(double(p["rollDegrees"]))<=5
        && std::abs(double(p["yawDegrees"]))<=180 && std::abs(double(p["targetYawDegrees"]))<=180
        && std::abs(double(p["yawDegrees"])-double(p["targetYawDegrees"]))<=2.0001;
}

inline bool sameCapture(const juce::var& ref,const juce::var& m)
{
    if(m.hasProperty("microphoneFR")!=ref.hasProperty("microphoneFR"))return false;
    if(m.hasProperty("microphoneFR")&&(!m["microphoneFR"].isString()||m["microphoneFR"].toString().trim().isEmpty()
       ||m["microphoneFR"].toString()!=ref["microphoneFR"].toString()))return false;
    for(const auto* key:{"layoutId","timingReferenceDirection"})
        if(!m[key].isString()||ref[key].toString()!=m[key].toString())return false;
    for(const auto* key:{"wavSamples","commonReferenceOriginSample","sweepLevelDb","sweepDurationSeconds",
                        "sweepStartHz","sweepEndHz","lfeSweepStartHz","lfeSweepEndHz"})
        if(!number(m[key])||double(ref[key])!=double(m[key]))return false;
    return ref["measurementPose"]["source"].toString()==m["measurementPose"]["source"].toString();
}

inline bool matchesPose(const juce::var& manifest,const juce::var& pose)
{
    const auto inverse=ListenerRotation::fromDegrees(pose["yawDegrees"],pose["pitchDegrees"],pose["rollDegrees"]).inverse();
    const auto* rows=manifest["channels"].getArray();
    if(!rows)return false;
    for(const auto& row:*rows)
    {
        if((bool)row["isLfe"])continue;
        for(const auto* key:{"azimuthDegrees","elevationDegrees","distanceMetres",
                             "roomAzimuthDegrees","roomElevationDegrees","roomDistanceMetres"})
            if(!number(row[key]))return false;
        auto v=ListenerRotation::fromDegrees(row["roomAzimuthDegrees"],row["roomElevationDegrees"],0)
            .apply({double(row["roomDistanceMetres"]),0,0});
        v[0]-=double(pose["zCm"])*.01;v[1]+=double(pose["xCm"])*.01;v[2]-=double(pose["yCm"])*.01;
        v=inverse.apply(v);
        const double radius=std::hypot(v[0],v[1]);
        if(std::abs(std::hypot(radius,v[2])-double(row["distanceMetres"]))>.001
            ||std::abs(juce::radiansToDegrees(std::atan2(v[2],radius))-double(row["elevationDegrees"]))>.001
            ||(radius>1.e-6&&std::abs(std::remainder(juce::radiansToDegrees(std::atan2(v[1],v[0]))-double(row["azimuthDegrees"]),360.))>.001))
            return false;
    }
    return true;
}
}

// Worker-only. Inspect immediate children, never recurse through an arbitrary
// library. Publish only a complete, validated set. No original or cache writes.
inline bool reviewMeasuredYawFolder(const juce::File& folder,std::vector<MeasuredYawPose>& poses,
    std::vector<BrirAssignment>& neutral,juce::String& report,juce::String& error,
    const std::function<bool(const juce::File&,int,juce::String&)>& validate,
    const std::function<bool()>& cancelled)
{
    using namespace measured_yaw_import;
    std::vector<MeasuredYawPose> pending;
    std::set<juce::String> digests;
    juce::var reference;
    Capture referenceWiring;
    juce::String current;
    const auto fail=[&](const char* why){error=current+juce::String::fromUTF8(why);return false;};
    if(!folder.isDirectory())return fail("각도별 측정 폴더가 들어 있는 상위 폴더를 선택하세요.");
    for(const auto& child:juce::RangedDirectoryIterator(folder,false,"*",juce::File::findDirectories))
    {
        if(cancelled && cancelled())return false;
        const auto dir=child.getFile();
        const auto file=dir.getChildFile("layout-response.json");
        current=dir.getFileName()+juce::String::fromUTF8(" · ");
        if(dir.isSymbolicLink())return fail("링크 대신 실제 측정 폴더를 선택하세요.");
        if(!file.existsAsFile())
        {
            if(dir.getFileName().startsWith("SPARC-responses-") || dir.getNumberOfChildFiles(juce::File::findFiles,"*.wav")>0)
                return fail("측정 WAV와 layout-response.json을 함께 보관하세요.");
            continue;
        }
        if(pending.size()>=13)return fail("한 번에 최대 13개 자세를 연결할 수 있습니다.");
        if(file.isSymbolicLink()||file.getSize()>1024*1024)
            return fail("측정 원본 폴더와 배치 표를 확인하세요.");
        const auto manifest=juce::JSON::parse(file);
        const auto name=manifest["wavFile"].toString();
        if(name.containsAnyOf("/\\:")||!name.endsWithIgnoreCase(".wav")||name.length()>255)
            return fail("배치 표에는 같은 폴더의 WAV 파일 이름만 사용할 수 있습니다.");
        const auto wav=dir.getChildFile(name);
        const auto pose=manifest["measurementPose"];
        if(!poseValid(pose) || manifest["transport"].toString()!="Direct mapped interface PCM playback")
            return fail("직접 출력으로 측정한 제자리 회전 BRIR과 목표 각도(±2°)를 확인하세요.");
        if(!index(manifest["wavSamples"],64,262144)||!index(manifest["wavChannels"],4,64)
           ||!index(manifest["commonReferenceOriginSample"],0,int(manifest["wavSamples"])-1)
           ||!number(manifest["responsePreSamples"])||double(manifest["responsePreSamples"])!=double(manifest["commonReferenceOriginSample"])
           ||!number(manifest["responseSamples"])||double(manifest["responseSamples"])!=double(manifest["wavSamples"])
           ||!number(manifest["sampleRate"])||double(manifest["sampleRate"])!=48000
           ||manifest["sampleFormat"].toString()!="float32"||!wav.existsAsFile()||wav.isSymbolicLink()
           ||wav.getSize()>65ll*1024*1024)
            return fail("48 kHz float32 원본 WAV가 필요합니다. 64~262144샘플까지 지원합니다.");
        Capture wiring;
        if(!wiring.read(manifest))
            return fail("FL·FR과 좌우 마이크, 물리 출력, 측정 레벨을 확인하세요.");
        if(pending.empty()){reference=manifest;referenceWiring=wiring;}
        if(!sameCapture(reference,manifest) || wiring!=referenceWiring)
            return fail("배치, 마이크·보정 프로필, 물리 출력, 레벨, 스윕 또는 시간 기준이 다른 측정입니다.");
        SweepResponseMap room;
        if(!readSweepResponseMap(wav,true,room,error,true)){error=current+error;return false;}
        if(!matchesPose(manifest,pose))return fail("기록한 자세와 머리 기준 스피커 방향이 일치하지 않습니다.");
        if(!room.centrePose)return fail("좌우·앞뒤 목표가 모두 0 cm인 제자리 측정만 선택하세요.");
        juce::WavAudioFormat format;
        auto input=wav.createInputStream();
        std::unique_ptr<juce::AudioFormatReader> reader(input?format.createReaderFor(input.release(),true):nullptr);
        if(!reader || !reader->usesFloatingPointData || reader->bitsPerSample!=32)
            return fail("원본 float32 WAV가 필요합니다.");
        reader.reset();
        const auto sha=juce::SHA256(wav).toHexString();
        if(!digests.insert(sha).second)return fail("다른 각도와 같은 WAV가 중복되었습니다.");
        if(!validate(wav,int(manifest["wavChannels"]),error)){error=current+error;return false;}
        if(cancelled && cancelled())return false;
        if(juce::SHA256(wav).toHexString()!=sha || file.getSize()>1024*1024
           || juce::JSON::toString(juce::JSON::parse(file))!=juce::JSON::toString(manifest))
            return fail("검토 중 파일이 변경되었습니다. 다시 검토하세요.");

        MeasuredYawPose take;
        take.yawDegrees=double(pose["yawDegrees"]);take.targetYawDegrees=double(pose["targetYawDegrees"]);
        for(const auto& d:room.directions)
        {
            BrirAssignment a;
            a.channelId=d.id;a.stereoFile=wav.getFullPathName();a.stereoSha256=sha;
            a.leftChannel=d.left;a.rightChannel=d.right;a.hasMeasuredDirection=true;
            a.azimuthDegrees=d.azimuth;a.elevationDegrees=d.elevation;a.distanceMetres=d.distance;
            take.assignments.push_back(std::move(a));
        }
        pending.push_back(std::move(take));
    }
    current.clear();
    if(pending.size()<2)return fail("정면 0°와 회전 측정을 포함해 2~13개 하위 폴더를 선택하세요.");
    std::sort(pending.begin(),pending.end(),[](const auto& a,const auto& b){return a.yawDegrees<b.yawDegrees;});
    const auto zero=std::find_if(pending.begin(),pending.end(),[](const auto& p){return p.targetYawDegrees==0;});
    if(zero==pending.end())return fail("목표 각도 0°의 정면 측정이 필요합니다.");
    juce::StringArray lines;
    lines.add(juce::String::fromUTF8("헤드폰 가상공간·가상 XTC 추적 · 왼쪽 회전은 +, 오른쪽은 −"));
    lines.add(juce::String::fromUTF8("연결하면 기존 가상 BRIR·ORIR 전체를 정면 측정으로 교체하고 각도별 응답을 함께 연결합니다. 직접음 정렬을 끄고 SUB는 제외합니다."));
    for(size_t i=0;i<pending.size();++i)
    {
        const auto& take=pending[i];
        const auto& prev=pending[i?i-1:pending.size()-1];
        const double wrap=i?0:360;
        if(take.yawDegrees+wrap-prev.yawDegrees<1 || take.targetYawDegrees+wrap-prev.targetYawDegrees<1)
            return fail("각도 중복 또는 회전 순서 불일치입니다. 실측·목표 각도는 각각 1° 이상 떨어져야 합니다.");
        juce::StringArray channels;
        for(const auto& a:take.assignments)
        {
            const auto ref=std::find_if(zero->assignments.begin(),zero->assignments.end(),
                                        [&](const auto& b){return b.channelId==a.channelId;});
            if(ref==zero->assignments.end()||std::abs(ref->azimuthDegrees-a.azimuthDegrees)>.001
               ||std::abs(ref->elevationDegrees-a.elevationDegrees)>.001||std::abs(ref->distanceMetres-a.distanceMetres)>.001)
                return fail("정면 측정과 방 기준 스피커 위치가 다릅니다.");
            channels.add(juce::String(a.channelId)+" "+juce::String(a.leftChannel+1)+"/"+juce::String(a.rightChannel+1));
        }
        lines.add(juce::String::fromUTF8("목표 ")+juce::String(take.targetYawDegrees,1)+juce::String::fromUTF8("° · 실측 ")
                  +juce::String(take.yawDegrees,2)+juce::String::fromUTF8("° · ")
                  +juce::File(take.assignments.front().stereoFile).getParentDirectory().getFileName());
        lines.add(juce::String::fromUTF8("왼귀/오른귀 채널 · ")+channels.joinIntoString(", "));
    }
    if(cancelled&&cancelled())return false;
    report=lines.joinIntoString("\n");
    neutral=zero->assignments;
    poses=std::move(pending);
    error.clear();
    return true;
}
}
