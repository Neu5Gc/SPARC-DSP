#include "Spatialization/LayoutCoverageMapper.h"
#include "Spatialization/LayoutSweepTake.h"
#include "Spatialization/SweepResponseManifest.h"
#include "../apps/measurement/Ui/BrirPoseGuide.h"
#include <cstdio>

using namespace xtc::spatial;
using namespace xtc::spatial::measurement;
#define REQUIRE(x) do { if (!(x)) { std::fprintf(stderr,"line %d: %s\n",__LINE__,#x); return 1; } } while(false)

static bool closeTo(double a,double b) { return std::abs(a-b)<1.e-7; }

static bool legacyRead(const Take& take)
{
    const auto dir=juce::File::getCurrentWorkingDirectory().getChildFile(juce::Uuid().toString());
    if (!dir.createDirectory()) return false;
    const juce::ScopeGuard cleanup([&]{dir.deleteRecursively();});
    const auto wav=dir.getChildFile("pair.wav");
    std::unique_ptr<juce::OutputStream> stream=wav.createOutputStream();
    juce::WavAudioFormat format;
    auto writer=format.createWriterFor(stream,juce::AudioFormatWriterOptions{}.withSampleRate(48000)
        .withNumChannels(2).withBitsPerSample(32));
    juce::AudioBuffer<float> block(2,256);
    block.clear();
    if (!writer || !writer->writeFromAudioSampleBuffer(block,0,256)) return false;
    writer.reset();
    const auto v1=dir.getChildFile("layout-response.json");
    if (!v1.replaceWithText(R"({"format":"SPARC-layout-response-v1","purpose":"room-response",
        "wavFile":"pair.wav","wavChannels":2,"wavSamples":256,"sampleRate":48000,
        "channels":[{"directionId":"FL","wavChannel":1,"receiver":"leftEar","isLfe":false},
                    {"directionId":"FL","wavChannel":2,"receiver":"rightEar","isLfe":false}]})")) return false;
    SweepResponseMap map;
    juce::String error;
    const auto check=[&]{return readSweepResponseMap(wav,true,map,error) && map.directions.size()==1
        && map.directions[0].id=="FL" && map.directions[0].left==0 && map.directions[0].right==1;};
    if (!check()) return false;
    LayoutSessionManifest session;
    session.appendExport(take);
    if (!session.writeBeside(wav) || session.writeBeside(wav) || !check()) return false;
    const auto file=dir.getChildFile("layout-session-v2.json");
    const auto original=file.loadFileAsString();
    auto second=take;
    second.takeId="another";
    second.sweeps.front().sweepId="another-1";
    session.appendExport(second);
    session.appendExport(second);
    const auto other=dir.getChildFile("another").getChildFile("second.wav");
    if (!other.getParentDirectory().createDirectory() || !wav.copyFileTo(other) || !session.writeBeside(other)) return false;
    const auto saved=juce::JSON::parse(other.getSiblingFile("layout-session-v2.json"));
    return saved["takes"].size()==2 && saved["takes"][0]["bundle"].toString()==dir.getFileName()
        && saved["takes"][1]["wavFile"].toString()=="second.wav" && file.loadFileAsString()==original
        && !readSweepResponseMap(wav,false,map,error);
}

int main()
{
    CoordinateFrames frames;
    frames.camera={{{15,-30,120},ListenerRotation::fromDegrees(42,13,-7)},Calibration::userMeasured};
    frames.head={{2,4,8},ListenerRotation::fromDegrees(-42,3,11)};
    frames.torso={{0,0,-40},ListenerRotation::fromDegrees(-10,0,0)};
    const Point point {12,-3,7};
    for (auto from:{Frame::Camera,Frame::Room,Frame::Head,Frame::Torso})
        for (auto to:{Frame::Camera,Frame::Room,Frame::Head,Frame::Torso})
        {
            const auto back=frames.between(to,from).apply(frames.between(from,to).apply(point));
            for (size_t i=0;i<3;++i) REQUIRE(closeTo(back[i],point[i]));
        }
    REQUIRE(closeTo(frames.between(Frame::Camera,Frame::Room).apply({})[2],120));
    TorsoPose torso{90,TorsoProvenance::measuredExternal,{10,0,0}};
    REQUIRE(closeTo(torso.chairArcCm()[0],-10) && closeTo(torso.chairArcCm()[1],10));
    const auto guide=xtc::measurement_ui::BrirPose::fromWorld(poseOf(frames.head));
    REQUIRE(guide.x==-4 && guide.y==8 && guide.z==2 && guide.world().positionCm==frames.head.positionCm);

    auto tracked=guide;
    tracked.cameraHead=frames.camera.T_room_cam.inverse()*frames.head;
    tracked.x=99;
    tracked.applyCamera({});
    REQUIRE(tracked.x==99);
    tracked.applyCamera(frames.camera);
    REQUIRE(closeTo(tracked.x,guide.x) && closeTo(tracked.z,guide.z) && closeTo(tracked.yaw,guide.yaw));

    const auto stereo=makeLayout(LayoutKind::stereo);
    SpatialLayout targets=stereo;
    targets.channels.push_back({"rearL","",150});
    targets.channels.push_back({"rearR","",-150});
    targets.channels.push_back({"height","",30,45});
    const auto plan=planCoverage(stereo,targets);
    REQUIRE(plan.rotations.size()==2);
    for (int i=0;i<4;++i) REQUIRE(plan.targets[i].state==Coverage::planned);
    REQUIRE(plan.targets.back().state==Coverage::unmeasured);
    REQUIRE(planCoverage({},targets).rotations.empty());
    // A front-facing take covers two but leaves two isolated rays. Two
    // non-neutral turns cover all four without an unnecessary third take.
    auto offset=stereo;
    offset.channels.push_back({"farL","",90});
    offset.channels.push_back({"farR","",-90});
    const auto optimum=planCoverage(stereo,offset);
    REQUIRE(optimum.rotations.size()==2 && closeTo(std::abs(optimum.rotations.front()),60)
        && closeTo(std::abs(optimum.rotations.back()),60));

    xtc::measurements::LayoutSweepSequence sequence;
    sequence.layout=stereo;
    sequence.mapping={{"FL",3},{"FR",6}};
    using Kind=xtc::measurements::LayoutSweepEventKind;
    sequence.events={{Kind::preMarker,-1,2,3,0},{Kind::target,0,0,3,48000},{Kind::target,1,0,6,96000}};
    sequence.eventSignals.resize(3,std::vector<float>(24000));
    const WorldPose p{{},10},q{{4,0,0},16};
    std::vector<Observation> observations={{47999,q,.1},{48000,p,.9},{60000,p,.8},{72000,q,.2},
                                            {96000,p,.8},{97000,{},{}},{108000,q,.6}};
    const auto wrap=statistics({{0,WorldPose{{},179},{}},{1,WorldPose{{},-179},{}}},0,2);
    REQUIRE(closeTo(std::abs(wrap.poseMean.yawDegrees),180) && closeTo(wrap.poseStd.yawDegrees,1));
    Take take;
    take.trackingEnabled=true;
    take.selectCamera(false,frames.camera);
    REQUIRE(!take.calibrationApplied() && take.camera.source==Calibration::recenterAssumed);
    LayoutSessionManifest cameraTest{"basis",{take}};
    auto basis=cameraTest.json()["takes"][0];
    REQUIRE(basis["poseBasis"].toString()=="openTrackRecentered" && !bool(basis["calibrationApplied"]));
    REQUIRE(basis["calibration"].isVoid() && !basis["T_room_cam"].isObject());
    cameraTest.takes.front().selectCamera(true,{});
    basis=cameraTest.json()["takes"][0];
    REQUIRE(basis["poseBasis"].toString()=="webcamRecentered" && !bool(basis["calibrationApplied"]));
    take.selectCamera(true,frames.camera);
    cameraTest.takes.front()=take;
    basis=cameraTest.json()["takes"][0];
    REQUIRE(basis["poseBasis"].toString()=="cameraToRoom" && bool(basis["calibrationApplied"]));
    REQUIRE(basis["calibration"].toString()=="userMeasured" && basis["T_room_cam"].isObject());
    take.torso={10,TorsoProvenance::userDeclared,{}};
    xtc::measurements::populateSweeps(take,sequence,observations,true);
    bool blocked=false;
    try { xtc::measurements::populateSweeps(take,sequence,observations,true); }
    catch (const std::logic_error&) { blocked=true; }
    REQUIRE(blocked && take.sweeps.size()==2);
    const auto& first=take.sweeps[0];
    const auto& last=take.sweeps[1];
    REQUIRE(first.firstWavChannel==1 && last.firstWavChannel==3 && first.physicalSpeakerId=="output-4");
    REQUIRE(first.audioStartSec==1 && first.audioEndSec==1.5 && last.audioStartSec==2);
    REQUIRE(!first.stats.remeasure() && first.stats.sampleCount==2 && first.stats.minLandmarkScore==.8);
    REQUIRE(last.stats.remeasure() && last.stats.trackingDropoutCount==1 && last.stats.minLandmarkScore==.6);
    REQUIRE(last.stats.maxDriftCm==4 && closeTo(last.stats.maxDriftDeg,6));
    REQUIRE(last.stats.poseMean.yawDegrees==13 && last.stats.poseStd.positionCm[0]==2);
    REQUIRE(statistics({},0,10).remeasure());
    const std::vector<Observation> stall{{48000,p,{}},{51000,p,{}},{73000,p,{}}};
    const auto lost=statistics(stall,48000,72000);
    REQUIRE(lost.sampleCount==2 && lost.trackingDropoutCount==1 && lost.remeasure());
    REQUIRE(statistics(stall,52000,60000).trackingDropoutCount==1);
    REQUIRE(statistics({{48000,p,{}},{51000,p,{}}},48000,72000).trackingDropoutCount==1);
    REQUIRE(statistics({{47000,p,{}},{65000,p,{}},{71000,p,{}}},48000,72000).trackingDropoutCount==1);
    const auto start=xtc::measurement_ui::BrirPoseGoal{}.describe(guide);
    const auto single=statistics({{0,q,{}}},0,10);
    using xtc::measurement_ui::legacySweepPose;
    REQUIRE(double(legacySweepPose(start,single)["yawDegrees"])==guide.yaw);
    REQUIRE(double(legacySweepPose(start,lost)["yawDegrees"])==guide.yaw);
    REQUIRE(double(legacySweepPose(start,first.stats)["yawDegrees"])==10);

    auto neck=take;
    neck.turnMode=TurnMode::headOnly;
    neck.takeId="neck";
    auto mixed=take;
    mixed.turnMode=TurnMode::mixed;
    mixed.sweeps[0].receiverKind=ReceiverKind::anechoicHrir;
    mixed.sweeps[1].receiverKind=ReceiverKind::windowedDirectBrir;
    Take omni;
    xtc::measurements::populateSweeps(omni,sequence,{},false);
    LayoutSessionManifest session{"session",{take,neck,mixed,omni}};
    const auto views=physicalViews(session);
    REQUIRE(views.brir.entries.size()==4 && views.orir.entries.size()==2 && views.orir.entries.front().take==3);
    HeadRelativeDirectView bank(TurnMode::wholeBody,0),other(TurnMode::wholeBody,10);
    std::array<float,8> l{0,1},r{0,0,1};
    REQUIRE(bank.append(session,{0,0},l,r,1,3));
    REQUIRE(!bank.append(session,{1,0},l,r,1,3) && !other.append(session,{0,0},l,r,1,3));
    REQUIRE(!bank.append(session,{0,1},l,r,1,3) && !bank.append(session,{3,0},l,r,1,3));
    auto unknown=session;
    unknown.takes[0].torso.provenance=TorsoProvenance::unknown;
    REQUIRE(!bank.append(unknown,{0,0},l,r,1,3));
    REQUIRE(!bank.append(session,{0,0},l,r,0,l.size()));
    REQUIRE(bank.entries().size()==1 && bank.entries()[0].kind==ReceiverKind::windowedDirectBrir);
    REQUIRE(bank.entries()[0].left[0]==1 && bank.entries()[0].right[1]==1);
    REQUIRE(bank.entries()[0].ray[1]>0 && bank.entries()[0].ray[1]<.5*first.speaker.distanceMetres*100);
    HeadRelativeDirectView jitter(TurnMode::wholeBody,.1),outside(TurnMode::wholeBody,.51);
    REQUIRE(jitter.append(session,{0,0},l,r,1,3) && !outside.append(session,{0,0},l,r,1,3));
    REQUIRE(!jitter.append(session,{1,0},l,r,1,3));
    const auto before=juce::JSON::toString(session.json());
    const auto flags=crossCheck(session.takes[0].sweeps[0],last,.01,-.001);
    REQUIRE(flags.deltaToaMismatch && flags.itdMismatch && flags.remeasure());
    REQUIRE(!crossCheck(first,last,{},.0001).remeasure());
    REQUIRE(!crossCheck(first,first,0.,{}).remeasure());
    REQUIRE(crossCheck(first,last,{},-.0001).itdMismatch);
    REQUIRE(!crossCheck(first,last,{},-.0001).deltaToaMismatch);
    REQUIRE(juce::JSON::toString(session.json())==before);
    const auto json=juce::JSON::parse(before);
    REQUIRE(json["format"].toString()=="SPARC-layout-session-v2" && json["takes"].size()==4);
    REQUIRE(json["takes"][1]["turnMode"].toString()=="headOnly");
    REQUIRE(json["takes"][1]["torsoProvenance"].toString()=="userDeclared");
    REQUIRE(json["takes"][2]["sweeps"][0]["receiverKind"].toString()=="anechoicHrir");
    REQUIRE(json["takes"][2]["sweeps"][1]["receiverKind"].toString()=="windowedDirectBrir");
    REQUIRE(json["takes"][3]["sweeps"][0]["receiverKind"].toString()=="omniOrir");
    REQUIRE(!json["takes"][3]["sweeps"][0]["poseMean"].isObject());
    auto pair=take;
    pair.sweeps.resize(1);
    REQUIRE(legacyRead(pair));
    std::puts("4 frames, pivot, coverage, windows, receiver separation, warning-only acoustics, v1/v2 PASS");
    return 0;
}
