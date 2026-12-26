// SPDX-License-Identifier: AGPL-3.0-only
#include "AppTest.h"
#include "Persistence/SystemPresetSerializer.h"
#include "Ui/Spatial/SpatialImpulseImportComponent.h"
#include <algorithm>
#include <memory>
#include <utility>

namespace xtc
{
struct SpatialImpulseImportUiTestAccess
{
    static spatial::ImpulseBatchOptions pick(SpatialImpulseImportComponent& panel,const juce::File& file)
    {
        panel.commitPickedFile(panel.brirFile,file);
        return panel.snapshot();
    }
    static spatial::ImpulseBatchOptions pickOmni(SpatialImpulseImportComponent& panel,const juce::File& file)
    {
        panel.commitPickedFile(panel.omniFile,file);
        return panel.snapshot();
    }
    static juce::String details(const SpatialImpulseImportComponent& panel,const spatial::ImpulseBatchResult& result)
    {return panel.compactReviewText(result);}
};
}

namespace
{
using namespace sparc::test;
using namespace xtc;
using namespace xtc::spatial;
using Access=SpatialImpulseImportUiTestAccess;

void wav(const juce::File& file,int channels,int size=512,int rate=48000,int offset=0)
{
    juce::WavAudioFormat format;
    std::unique_ptr<juce::OutputStream> stream(file.createOutputStream());
    auto writer=format.createWriterFor(stream,juce::AudioFormatWriterOptions{}.withSampleRate(rate)
        .withChannelLayout(juce::AudioChannelSet::discreteChannels(channels)).withBitsPerSample(32)
        .withSampleFormat(juce::AudioFormatWriterOptions::SampleFormat::floatingPoint));
    check(writer!=nullptr,"create WAV");
    juce::AudioBuffer<float> data(channels,size);data.clear();
    for(int i=0;i<channels;++i)data.setSample(i,64+offset+i,(i+1)*.01f);
    check(writer->writeFromAudioSampleBuffer(data,0,size),"write WAV");
}

void manifest(const juce::File& file,const SpatialLayout& layout,int samples=512)
{
    juce::Array<juce::var> rows;
    for(const auto& d:layout.channels)for(const auto* ear:{"leftEar","rightEar"})
    {
        juce::var row(new juce::DynamicObject);
        row.getDynamicObject()->setProperty("directionId",juce::String(d.id));
        row.getDynamicObject()->setProperty("receiver",ear);
        row.getDynamicObject()->setProperty("wavChannel",rows.size()+1);
        row.getDynamicObject()->setProperty("isLfe",d.isLfe);
        row.getDynamicObject()->setProperty("physicalOutput",rows.size()/2+1);
        rows.add(row);
    }
    auto root=juce::JSON::parse(R"({"format":"SPARC-layout-response-v1","purpose":"room-response","sampleRate":48000})");
    root.getDynamicObject()->setProperty("channels",rows);
    root.getDynamicObject()->setProperty("wavFile",file.getFileName());
    root.getDynamicObject()->setProperty("wavChannels",rows.size());
    root.getDynamicObject()->setProperty("wavSamples",samples);
    check(file.getSiblingFile("layout-response.json").replaceWithText(juce::JSON::toString(root)),"write channel table");
}

SpatialConfiguration attach(const ImpulseBatchResult& batch,SpatialConfiguration c={})
{
    juce::String error;
    if(!applyImpulseBatch(c,batch,error))throw Failure(error.toStdString());
    return c;
}

void mapping()
{
    ScopedFolder folder;
    SpatialImpulseImportComponent panel(LayoutKind::surround51,2,{},true);
    panel.setCompactPresentation(true);
    for(int n=0;n<=25;++n)
    {
        const int index=(n+1)%26;
        auto layout=makeLayout((LayoutKind)index);
        std::erase_if(layout.channels,[](const auto& d){return d.isLfe;});
        const auto file=folder.path.getChildFile(juce::String(index)+".wav");
        wav(file,2*(int)layout.channels.size());manifest(file,layout);
        const auto review=reviewImpulseBatch(Access::pick(panel,file));
        const auto installed=attach(review);
        check(installed.virtualBrirs.size()==layout.channels.size(),"missing directions");
        for(size_t i=0;i<layout.channels.size();++i)
        {
            const auto& a=installed.virtualBrirs[i];
            check(a.channelId==layout.channels[i].id&&a.leftChannel==2*(int)i&&a.rightChannel==2*(int)i+1,
                  "wrong ear order for "+layout.id);
        }
        check(Access::details(panel,review).contains("layout-response.json"),"missing order source");
    }
}

void staleMap()
{
    ScopedFolder folder;
    SpatialImpulseImportComponent panel(LayoutKind::surround51,2,{},true);
    panel.setCompactPresentation(true);
    const auto file=folder.path.getChildFile("set.wav");
    auto layout=makeLayout(LayoutKind::surround51);
    std::erase_if(layout.channels,[](const auto& d){return d.isLfe;});
    wav(file,10);manifest(file,layout,513);
    check(!reviewImpulseBatch(Access::pick(panel,file)),"stale same-name metadata accepted without warning");
}

ImpulseBatchResult poses(const juce::File& folder)
{
    ImpulseBatchResult result;
    for(int yaw:{-10,0,20})
    {
        const auto file=folder.getChildFile(juce::String(yaw)+".wav");wav(file,4,512,48000,10+yaw);
        MeasuredYawPose pose;pose.yawDegrees=pose.targetYawDegrees=yaw;
        for(int i=0;i<2;++i)
        {
            BrirAssignment a;a.channelId=i?"FR":"FL";a.stereoFile=file.getFullPathName();
            a.leftChannel=i*2;a.rightChannel=i*2+1;a.stereoSha256=juce::SHA256(file).toHexString();
            a.hasMeasuredDirection=true;a.azimuthDegrees=i?-30:30;
            pose.assignments.push_back(a);
        }
        if(yaw==0)result.assignments=pose.assignments;
        result.measuredYawPoses.push_back(pose);
    }
    return result;
}

void replaceBrir()
{
    BrirAssignment a;a.channelId="FL";a.stereoFile="old.wav";a.hasMeasuredDirection=true;
    a.azimuthDegrees=45;a.elevationDegrees=8;a.distanceMetres=3.3;a.omniFile="old-orir.wav";a.omniChannel=5;
    ImpulseBatchResult old;old.assignments={a};
    BrirAssignment b;b.channelId="FL";b.stereoFile="new.wav";b.distanceMetres=2;
    ImpulseBatchResult next;next.assignments={b};
    const auto fresh=attach(next),replaced=attach(next,attach(old));
    const auto& x=replaced.virtualBrirs.front();
    check(!x.hasMeasuredDirection&&x.azimuthDegrees==0&&x.elevationDegrees==0&&x.distanceMetres==fresh.virtualBrirs[0].distanceMetres,
          "new BRIR inherited geometry");
    check(x.omniFile.isEmpty()&&x.omniChannel==0,"old ORIR retained");
    check(replaced.brirPreparation.alignDirectSound,"ordinary BRIR disabled alignment");
}

void yawAlignment()
{
    ScopedFolder folder;
    for(const bool preference:{true,false})
    {
        SpatialConfiguration c;c.brirPreparation.alignDirectSound=preference;
        c=attach(poses(folder.path),c);
        check(!effectiveBrirPreparation(c).alignDirectSound,"yaw set still uses mirror alignment");
        BrirAssignment b;b.channelId="FL";b.stereoFile="new.wav";
        ImpulseBatchResult single;single.assignments={b};
        c=attach(single,c);
        check(c.measuredYawPoses.empty()&&effectiveBrirPreparation(c).alignDirectSound==preference,"single take lost the alignment preference");
    }
}

void playbackLength()
{
    ScopedFolder folder;
    const auto named=[&](const char* fl,int left,int right)
    {
        const auto dir=folder.path.getChildFile(fl);check(dir.createDirectory().wasOk(),"response folder");
        wav(dir.getChildFile("FL.wav"),2,left);wav(dir.getChildFile("FR.wav"),2,right);
        for(auto id:{"FL_omni.wav","FR_omni.wav"})wav(dir.getChildFile(id),1,200000);
        ImpulseBatchOptions o;o.source=ImpulseBatchSource::namedFolder;o.folder=dir;o.channelOrder="FL, FR";
        const auto r=reviewImpulseBatch(o);check(bool(r),r.error.toStdString());return r;
    };
    const struct{const char* name;int left,right,before,after;} cases[]{
        {"brief",512,600,8192,8192},{"exact",8192,512,8192,8192},{"over",512,8193,8192,16384},
        {"mixed",40000,512,8192,65536},{"room",96000,96000,8192,131072},{"older",96000,512,32768,131072},
        {"keep",512,512,32768,32768},{"full",262144,512,8192,131072},{"default",512,512,131072,131072}};
    for(const auto& x:cases)
    {
        SpatialConfiguration c;c.brirPlaybackTaps=x.before;
        c=attach(named(x.name,x.left,x.right),c);
        checkNear(c.brirPlaybackTaps,x.after,0,std::string("playback length after ")+x.name);
    }
    // Neither an ORIR update, a rejected batch nor opening a project is a new BRIR.
    SpatialConfiguration c;c=attach(named("base",96000,96000),c);c.brirPlaybackTaps=8192;
    auto update=named("omni",96000,96000);for(auto& a:update.assignments)a.stereoFile.clear();
    c=attach(update,c);checkNear(c.brirPlaybackTaps,8192,0,"playback length after an ORIR update");
    auto bad=named("bad",96000,96000);bad.assignments.back().leftChannel=bad.assignments.back().rightChannel;
    juce::String error;check(!applyImpulseBatch(c,bad,error),"invalid mapping accepted");
    checkNear(c.brirPlaybackTaps,8192,0,"playback length after a rejected batch");
    SpatialConfiguration opened;check(deserialise(serialise(c),opened,error),error.toStdString());
    checkNear(opened.brirPlaybackTaps,8192,0,"playback length of an opened project");
}

void projectYaw()
{
    ScopedFolder folder;
    persistence::SystemPresetSnapshot project;project.name="yaw";
    project.routing.inputChannels.resize(2);project.routing.outputChannels.resize(2);
    project.spatial=attach(poses(folder.path));
    const auto turned=folder.path.getChildFile("20.wav");check(turned.deleteFile(),"replace take");wav(turned,4,20000,48000,30);
    for(auto& a:project.spatial->measuredYawPoses.back().assignments)a.stereoSha256=juce::SHA256(turned).toHexString();
    const auto file=folder.path.getChildFile("yaw.sparcproject");
    juce::String error;
    if(!persistence::SystemPresetSerializer::save(file,project,error))throw Failure(error.toStdString());
    const auto review=SpatialImpulseImportComponent::reviewProjectResponses(file,folder.path.getChildFile("assets"));
    SpatialConfiguration before;before.brirPlaybackTaps=8192;
    const auto installed=attach(review,before);
    checkNear(installed.brirPlaybackTaps,32768,0,"longest turned take is cut");
    check(installed.measuredYawPoses.size()==3,"project lost head-turn responses");
    check(review.report.contains(juce::String::fromUTF8("재생 길이 416.7 ms")),"review has no playback length: "+review.report.toStdString());
    check(!effectiveBrirPreparation(installed).alignDirectSound&&installed.brirPreparation.alignDirectSound&&review.report.contains(juce::String::fromUTF8("3개 자세")),
          "project yaw policy or review missing");
    for(const auto& pose:installed.measuredYawPoses)
    {
        const auto& a=pose.assignments.front();
        checkText(juce::SHA256(juce::File(a.stereoFile)).toHexString(),a.stereoSha256,"extracted take");
    }
}

// The review names the length that will play, before anything is attached.
void yawFolder()
{
    ScopedFolder folder;const auto text=[](const char* s){return juce::String::fromUTF8(s);};
    for(const int yaw:{-20,0,30})
    {
        const auto dir=folder.path.getChildFile("take"+juce::String(yaw));check(dir.createDirectory().wasOk(),"take folder");
        const auto file=dir.getChildFile("set.wav");wav(file,4,24000,48000,yaw+20);
        auto layout=makeLayout(LayoutKind::stereo);std::erase_if(layout.channels,[](const auto& d){return d.isLfe;});
        manifest(file,layout,24000);
        const auto table=file.getSiblingFile("layout-response.json");auto root=juce::JSON::parse(table);auto* o=root.getDynamicObject();
        for(auto& row:*root["channels"].getArray())
        {
            auto* r=row.getDynamicObject();const bool left=row["receiver"].toString()=="leftEar";const double az=row["directionId"].toString()=="FL"?30:-30;
            r->setProperty("physicalMicrophoneInput",left?1:2);r->setProperty("physicalMicChannel",left?0:1);r->setProperty("measurementTrimDb",0);
            r->setProperty("roomAzimuthDegrees",az);r->setProperty("roomElevationDegrees",0);r->setProperty("roomDistanceMetres",2);
            r->setProperty("azimuthDegrees",az-yaw);r->setProperty("elevationDegrees",0);r->setProperty("distanceMetres",2);
        }
        const auto pose=juce::JSON::parse(R"({"pitchDegrees":0,"rollDegrees":0,"targetXCm":0,"targetZCm":0,"xCm":0,"yCm":0,"zCm":0,"source":"webcam"})");
        pose.getDynamicObject()->setProperty("yawDegrees",yaw);pose.getDynamicObject()->setProperty("targetYawDegrees",yaw);
        o->setProperty("measurementPose",pose);o->setProperty("transport","Direct mapped interface PCM playback");o->setProperty("sampleFormat","float32");
        o->setProperty("layoutId","stereo");o->setProperty("timingReferenceDirection","FL");
        for(const auto* key:{"commonReferenceOriginSample","responsePreSamples"})o->setProperty(key,64);
        o->setProperty("responseSamples",24000);
        for(const auto* key:{"sweepLevelDb","sweepDurationSeconds","sweepStartHz","sweepEndHz","lfeSweepStartHz","lfeSweepEndHz"})o->setProperty(key,20);
        check(table.replaceWithText(juce::JSON::toString(root)),"pose table");
    }
    ImpulseBatchOptions options;options.source=ImpulseBatchSource::measuredYawFolder;options.folder=folder.path;
    const auto review=reviewImpulseBatch(options);check(bool(review),review.error.toStdString());
    check(review.report.startsWith(text("재생 길이 500.0 ms\n")),"Review: "+review.report.toStdString());
    checkNear(attach(review).brirPlaybackTaps,131072,0,"limit after a short set");
    // Large sets are described from their numbers alone.
    const auto said=[](int directions,int count,int samples)
    {
        ImpulseBatchResult r;r.assignments.resize((size_t)directions);r.measuredYawPoses.resize((size_t)count);r.brirSamples=samples;
        return impulse_batch_detail::headTurnReview(r);
    };
    checkText(said(15,13,48000),text("재생 길이 682.7 ms · 자세 13개와 방향 15개가 메모리 한도를 넘어 1000.0 ms에서 줄임"),"Shortened set");
    checkText(said(24,13,96000),text("13개 자세 × 24개 방향은 재생 길이를 682.7 ms로 줄여도 메모리 한도(192 MiB)를 넘습니다. 자세를 9개 이하로 줄여 다시 연결하세요."),"Set that cannot play");
    check(said(24,9,96000).startsWith(text("재생 길이 682.7 ms"))&&said(24,10,96000).contains(text("이하로")),"The advised number of takes is not the largest: "+said(24,9,96000).toStdString());
    checkText(said(15,0,48000),{},"Single take");
}

void messages()
{
    ScopedFolder folder;
    SpatialImpulseImportComponent panel(LayoutKind::surround51,2,{},true);panel.setCompactPresentation(true);
    for(int rate:{44100,48000})
    {
        const auto file=folder.path.getChildFile(juce::String(rate)+".wav");
        wav(file,rate==44100?10:12,512,rate);
        const auto review=reviewImpulseBatch(Access::pick(panel,file));
        const auto text=Access::details(panel,review);
        check(!review&&!text.contains(juce::String::fromUTF8("스윕 가져오기")),"advice points at hidden sweep importer");
        check(rate==44100?text.contains("48 kHz")&&text.contains("44100")
                         :text.contains("SUB")&&text.contains(juce::String::fromUTF8("녹음 WAV 가져오기...")),"missing remedy");
    }
}

void trimmed()
{
    ScopedFolder folder;
    ImpulseBatchOptions q;q.brirFile=folder.path.getChildFile("long.wav");q.channelOrder="FL, FR";
    q.managedAssetDirectory=folder.path.getChildFile("copies");
    wav(q.brirFile,4,262177);
    const auto original=juce::SHA256(q.brirFile).toHexString();
    juce::String path;
    for(int i=0;i<3;++i)
    {
        const auto r=reviewImpulseBatch(q);
        check(r&&r.report.contains("33 samples removed"),"trim review");
        if(!i)path=r.assignments[0].stereoFile;
        check(path==r.assignments[0].stereoFile,"another trimmed copy on repeated review");
    }
    check(q.managedAssetDirectory.getNumberOfChildFiles(juce::File::findFiles,"*.wav")==1,"extra managed WAV");
    checkText(juce::SHA256(q.brirFile).toHexString(),original,"source changed");
}

juce::File curve(const juce::File& folder,const char* name,const juce::String& data)
{
    const auto file=folder.getChildFile(name);check(file.replaceWithText(data),"write curve");return file;
}

SpatialPostEqDesign design(const juce::File& measurement,const juce::File& target={},const juce::File& transfer={})
{
    SpatialPostEqSettings s;s.enabled=s.headphone.enabled=true;s.headphone.maximumBands=2;
    s.headphone.impulseFile=measurement.getFullPathName();
    s.headphone.targetCurveFile=target.getFullPathName();s.headphone.transferCurveFile=transfer.getFullPathName();
    return designSpatialPostEq(s,true);
}

const char* mono="20 1\n300 6\n3000 -3\n20000 2\n";
const char* phase="20 1 -80\n300 6 110\n3000 -3 -4\n20000 2 30\n";
void rew()
{
    ScopedFolder folder;
    const auto a=design(curve(folder.path,"mono.txt",mono));
    const auto b=design(curve(folder.path,"rew.txt",juce::String("* REW\n* Freq(Hz) SPL(dB) Phase(degrees)\n")+phase));
    check(a&&b,"REW SPL not loaded");
    check(a.measuredDb==b.measuredDb&&a.predictedDb==b.predictedDb,"REW phase changed right ear or correction");
}
void unlabelled()
{
    ScopedFolder folder;
    const auto result=design(curve(folder.path,"unknown.csv",phase));
    check(!result&&result.error.contains("rightDb"),"ambiguous third column treated as right ear");
}
void frd()
{
    ScopedFolder folder;
    const auto input=curve(folder.path,"mono.txt",mono),file=curve(folder.path,"target.frd",phase);
    const auto a=design(input,input),b=design(input,file);
    check(a&&b,"three-column FRD target rejected");
    check(a.targetDb==b.targetDb&&a.predictedDb==b.predictedDb,"FRD phase changed target");
    const auto c=design(input,{},input),d=design(input,{},file);
    check(c&&d&&c.predictedDb==d.predictedDb,"FRD transfer differs");
}

StereoBrir pulse(const char* id,double azimuth,int lead)
{
    StereoBrir s;s.direction.id=id;s.direction.azimuthDegrees=azimuth;
    for(int i=0;i<2;++i)
    {
        const bool far=i?azimuth>0:azimuth<0;
        auto& ear=s.ears[(size_t)i];ear.resize(1600+(size_t)lead);
        const auto start=(size_t)lead+(far?13:0);
        const float shape[]{.35f,1.f,-.25f,.12f,-.06f,.03f};
        for(size_t n=0;n<6;++n)ear[start+n]=shape[n]*(far?.6f:1.f);
        ear[start+177]=-.1f;
    }
    return s;
}

void shortLead()
{
    const auto render=[](int lead)
    {
        auto r=prepareBrirSource({pulse("FL",30,lead),pulse("FR",-30,lead)});
        if(!r)throw Failure("lead "+std::to_string(lead)+" "+r.error.toStdString());
        return r;
    };
    const auto reference=render(64);
    for(int lead:{0,1,16,31,32,41,63})
    {
        const auto r=render(lead);
        for(size_t j=0;j<2;++j)for(size_t e=0;e<2;++e)
        {
            const auto& x=r.responses[j].ears[e];const auto& y=reference.responses[j].ears[e];
            check(x.size()+64-lead==y.size(),"guard leaked into output");
            double peakError=0;
            for(size_t n=0;n<x.size();++n)peakError=std::max(peakError,std::abs(double(x[n])-y[n+64-lead]));
            checkNear(peakError,0,2e-6,"aligned waveform");
            checkNear(r.channels[j].alignedCorrespondingPeaks[e]+64-lead,
                      reference.channels[j].alignedCorrespondingPeaks[e],.001,"same lobe");
        }
    }
}

void prefilled()
{
    ScopedFolder folder;
    SpatialImpulseImportComponent panel(LayoutKind::stereo,2,{},true);
    panel.setCompactPresentation(true);
    const auto file=folder.path.getChildFile("new.wav");
    wav(file,4);
    panel.setSourceFiles(folder.path.getChildFile("old.wav").getFullPathName(),
                         folder.path.getChildFile("old-omni.wav").getFullPathName());
    const auto review=reviewImpulseBatch(Access::pick(panel,file));
    check(review&&review.assignments.front().omniFile.isEmpty(),"prefilled ORIR treated as newly selected");
}

void earWarning()
{
    ScopedFolder folder;
    SpatialImpulseImportComponent panel(LayoutKind::stereo,2,{},true);
    panel.setCompactPresentation(true);
    const auto file=folder.path.getChildFile("reversed.wav");
    juce::WavAudioFormat format;
    std::unique_ptr<juce::OutputStream> stream(file.createOutputStream());
    auto writer=format.createWriterFor(stream,juce::AudioFormatWriterOptions{}.withSampleRate(48000)
        .withNumChannels(2).withBitsPerSample(32));
    juce::AudioBuffer<float> data(2,2048);data.clear();
    data.setSample(0,153,.25f);data.setSample(1,140,.75f);
    check(writer&&writer->writeFromAudioSampleBuffer(data,0,2048),"write swapped WAV");writer.reset();
    for(const auto* id:{"FL","FR","FC"})
    {
        ImpulseBatchOptions q;q.brirFile=file;q.channelOrder=id;
        const auto r=reviewImpulseBatch(q);
        check(bool(r),"timing warning blocked import");
        const auto text=Access::details(panel,r);
        check(text.contains(juce::String::fromUTF8("도착 시간"))==(juce::String(id)!="FR"),"wrong ear timing warning for "+std::string(id));
    }
}

void defaultOrder()
{
    ScopedFolder folder;
    SpatialImpulseImportComponent panel(LayoutKind::surround51,2,{},true);panel.setCompactPresentation(true);
    const auto file=folder.path.getChildFile("dirac.wav");
    wav(file,10);
    for(int i=0;i<2;++i)
    {
        if(i)manifest(folder.path.getChildFile("other.wav"),makeLayout(LayoutKind::stereo));
        const auto r=reviewImpulseBatch(Access::pick(panel,file));
        check(r&&r.assignments[1].channelId=="FC"&&r.assignments[1].leftChannel==2,"Dirac mapping lost");
        const auto text=Access::details(panel,r);
        check(text.contains("Dirac")&&text.contains("L3/R4"),"compact review does not identify Dirac order");
    }
}

void partialUpdates()
{
    BrirAssignment a;a.channelId="FL";a.stereoFile="keep.wav";a.omniFile="a.wav";
    a.hasMeasuredDirection=true;a.azimuthDegrees=42;a.elevationDegrees=9;a.distanceMetres=3.1;
    BrirAssignment other=a;other.channelId="FR";other.azimuthDegrees=-25;
    ImpulseBatchResult batch;batch.assignments={a,other};
    auto c=attach(batch);
    BrirAssignment omni;omni.channelId="FL";omni.omniFile="b.wav";omni.omniChannel=1;
    batch.assignments={omni};
    c=attach(batch,c);
    const auto x=c.virtualBrirs[0];
    check(x.stereoFile==a.stereoFile&&x.omniFile=="b.wav"&&x.omniChannel==1&&x.azimuthDegrees==42
          &&x.elevationDegrees==9&&x.distanceMetres==3.1,"ORIR update altered measured BRIR");
    batch.assignments.front().hasMeasuredDirection=true;
    juce::String error;
    check(!applyImpulseBatch(c,batch,error)&&c.virtualBrirs.front().omniFile=="b.wav","conflicting geometry committed");
    a.stereoFile="new.wav";a.omniFile="new-o.wav";a.azimuthDegrees=35;batch.assignments={a};
    c=attach(batch,c);
    check(c.virtualBrirs.front().azimuthDegrees==35&&c.virtualBrirs.front().omniFile=="new-o.wav"
          &&c.virtualBrirs.back().stereoFile=="keep.wav"&&c.virtualBrirs.back().omniFile=="a.wav"
          &&c.brirPreparation.alignDirectSound,"replacement altered another direction or ordinary alignment");
}

void curveControls()
{
    ScopedFolder folder;
    const auto stereo=design(curve(folder.path,"lr.csv","frequencyHz,leftDb,rightDb\n20,5,8\n350,1,4\n20000,-1,2\n"));
    check(stereo&&!stereo.measuredDb[1].empty(),"explicit stereo file rejected");
    for(size_t i=0;i<stereo.measuredDb[1].size();++i)
        checkNear(stereo.measuredDb[2][i]-stereo.measuredDb[1][i],3,1e-6,"ear level difference");
    const auto file=curve(folder.path,"two.txt",mono);
    check(!design(file,curve(folder.path,"bad.frd","20 1 NaN\n50 5 -5\n")),"nonfinite phase accepted");
    check(!design(file,curve(folder.path,"other.txt",phase)),"unknown third target column accepted");
    check(!design(curve(folder.path,"mixed.csv","* Freq(Hz) SPL(dB) Phase(degrees)\n20 2 4\n300 1\n")),"mixed width REW");
    check(!design(curve(folder.path,"ambiguous.txt",juce::String("* phase in notes\n")+phase)),"arbitrary comment became header");
}

void subSlots()
{
    ScopedFolder folder;
    SpatialImpulseImportComponent panel(LayoutKind::surround51,2,{},true);panel.setCompactPresentation(true);
    auto layout=makeLayout(LayoutKind::surround51);
    for(auto& d:layout.channels)if(d.isLfe)d.id="SUB1";
    const auto file=folder.path.getChildFile("sub.wav");wav(file,12);manifest(file,layout);
    const auto result=reviewImpulseBatch(Access::pick(panel,file));
    check(result&&result.assignments.size()==5,"SUB mapped as speaker");
    for(const auto& a:result.assignments)
    {
        const auto index=findChannel(layout,a.channelId);
        check(index>=0&&a.leftChannel==2*index&&a.rightChannel==2*index+1,"SUB shifted ear channels");
    }
    wav(folder.path.getChildFile("unrelated.wav"),4);
    check(!reviewImpulseBatch(Access::pick(panel,folder.path.getChildFile("unrelated.wav"))),"short map accepted");
    check(file.getSiblingFile("layout-response.json").replaceWithText("{"),"damage test manifest");
    check(!reviewImpulseBatch(Access::pick(panel,file)),"unreadable manifest ignored");
}

void alignmentControls()
{
    const auto normal=prepareBrirSource({pulse("FL",30,1300)});
    check(normal&&normal.responses.size()==1,"normal long-prefix BRIR rejected");
    checkNear(normal.alignmentTiming[0].targetItdSamples,13,.001,"unpaired timing changed");
    for(int lead:{0,23,64,201})
    {
        auto s=pulse("FC",0,lead);
        for(auto& ear:s.ears){std::fill(ear.begin(),ear.end(),0.f);ear[(size_t)lead]=.75f;}
        const auto r=prepareBrirSource({s});
        check(bool(r),"central spike at "+std::to_string(lead)+" "+r.error.toStdString());
        checkNear(r.channels.front().alignedCorrespondingPeaks[0],lead+512,.001,"central anchor");
        BrirSourcePreparationSettings settings;settings.alignDirectSound=false;
        const auto raw=prepareBrirSource({s},settings);
        check(raw&&raw.responses.front().ears==s.ears,"alignment off changed samples");
        if(lead==0)
        {
            std::fill(s.ears[0].begin(),s.ears[0].end(),0.f);
            check(!prepareBrirSource({s}),"silent ear accepted");
        }
    }
}

void replacedTrim()
{
    ScopedFolder folder;
    ImpulseBatchOptions q;q.brirFile=folder.path.getChildFile("long.wav");q.channelOrder="FR";
    q.managedAssetDirectory=folder.path.getChildFile("copies");
    wav(q.brirFile,2,262145);
    const auto r=reviewImpulseBatch(q);check(bool(r),"initial trim");
    const juce::File original(r.assignments[0].stereoFile);
    const auto digest=juce::SHA256(original).toHexString();
    check(q.brirFile.deleteFile(),"remove old fixture");
    wav(q.brirFile,2,262145,48000,10);
    const auto changed=reviewImpulseBatch(q);
    check(changed&&changed.assignments[0].stereoFile!=original.getFullPathName(),"changed samples reused previous copy");
    checkText(juce::SHA256(original).toHexString(),digest,"previous copy mutated");
    juce::AudioFormatManager formats;formats.registerBasicFormats();
    const auto kept=loadStereoBrir({"FR"},juce::File(changed.assignments[0].stereoFile),formats);
    check(kept&&kept.sourceSamples==262144&&kept.response.ears[1][75]==.02f,"trim shifted retained pulse");
    check(!reviewImpulseBatch(q,[]{return true;}),"cancelled import is attachable");
}

void projectBadTake()
{
    ScopedFolder folder;
    auto batch=poses(folder.path);
    batch.measuredYawPoses.back().assignments[1].rightChannel=4;
    persistence::SystemPresetSnapshot project;project.name="bad-take";project.spatial=attach(batch);
    project.routing.inputChannels.resize(2);project.routing.outputChannels.resize(2);
    const auto file=folder.path.getChildFile("bad.sparcproject");
    juce::String error;
    if(!persistence::SystemPresetSerializer::save(file,project,error))throw Failure(error.toStdString());
    const auto review=SpatialImpulseImportComponent::reviewProjectResponses(file,folder.path.getChildFile("assets"));
    check(!review&&review.assignments.empty()&&review.measuredYawPoses.empty()
          &&review.error.contains(juce::String::fromUTF8("채널")),"invalid non-neutral take imported");
}

void reusePanel()
{
    ScopedFolder folder;
    SpatialImpulseImportComponent panel(LayoutKind::stereo,2,{},true);
    panel.setCompactPresentation(true);
    const auto first=folder.path.getChildFile("old.wav"),second=folder.path.getChildFile("new.wav");
    const auto omni=folder.path.getChildFile("old-o.wav");
    wav(first,4);wav(second,4);wav(omni,2);
    Access::pick(panel,first);
    const auto pair=reviewImpulseBatch(Access::pickOmni(panel,omni));
    check(pair&&pair.assignments.front().omniFile.isNotEmpty(),"explicitly selected ORIR lost");
    panel.showAttachSuccess(2);
    const auto next=reviewImpulseBatch(Access::pick(panel,second));
    check(next&&next.assignments.front().omniFile.isEmpty(),"previously attached ORIR reused in open panel");
    panel.setSourceFiles(first.getFullPathName(),omni.getFullPathName());
    const auto only=reviewImpulseBatch(Access::pickOmni(panel,omni));
    check(only&&only.assignments.front().stereoFile.isEmpty(),"ORIR-only pick replaced BRIR");
}

static Suite suite("bririmport",{
    {"partial-updates",partialUpdates},{"curve-controls",curveControls},{"sub-slots",subSlots},
    {"alignment-controls",alignmentControls},{"changed-trim",replacedTrim},{"project-bad-take",projectBadTake},
    {"reuse-panel",reusePanel},{"prefilled",prefilled},{"ear-warning",earWarning},{"default-order",defaultOrder},
    {"mapping",mapping},{"stale-map",staleMap},{"replace",replaceBrir},{"rew",rew},{"unlabelled",unlabelled},
    {"yaw-alignment",yawAlignment},{"yaw-folder",yawFolder},{"short-lead",shortLead},{"messages",messages},{"frd",frd},
    {"trimmed",trimmed},{"project-yaw",projectYaw},{"playback-length",playbackLength}
});
}
