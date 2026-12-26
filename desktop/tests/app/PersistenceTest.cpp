// SPDX-License-Identifier: AGPL-3.0-only
#include "AppTest.h"
#include "Audio/Engine/AudioEngine.h"
#include "HeadTracking/HeadTrackingService.h"
#include "Mimo/MimoAuthoring.h"
#include "Persistence/HeadphonePresetLibrary.h"
#include "Persistence/ProjectFilePublication.h"
#include "Persistence/RoutingStateSerializer.h"
#include "Persistence/SystemPresetSerializer.h"
#include "Persistence/SparcProjectSerializer.h"
#include "Ui/Project/ProjectController.h"
#include "Ui/Project/ProjectComponent.h"
#include "Ui/Project/ProjectState.h"
#include "Ui/Routing/RoutingComponent.h"
#include "Ui/Settings/MicrophoneCalibrationPreferencesComponent.h"
#include "Ui/Spatial/SpatialSession.h"
#include "Ui/Xtc/MainComponent.h"
#include <array>
#include <map>
#include <memory>
#include <functional>
#include <utility>
#if JUCE_MAC
 #include <CoreFoundation/CFRunLoop.h>
#elif JUCE_WINDOWS
 #ifndef NOMINMAX
  #define NOMINMAX
 #endif
 #ifndef WIN32_LEAN_AND_MEAN
  #define WIN32_LEAN_AND_MEAN
 #endif
 #include <windows.h>
#endif

namespace xtc
{
struct MicrophoneCalibrationLoadTestAccess
{
    static void start(MicrophoneCalibrationPreferencesComponent& panel,const juce::File& file)
    { panel.loadFile(file); }
    static bool done(const MicrophoneCalibrationPreferencesComponent& panel)
    { return !panel.loading&&panel.loadButton.isEnabled(); }
};

struct ProjectShutdownChecks
{
    static void expireSettleOnNextTick(ProjectController& controller) { controller.settleTimeoutMs=0; }
};

// Same definition as XtcPageTest.cpp, the other user of this ProjectComponent friend.
struct ProjectPromptTestAccess
{
    static void choose(ProjectComponent& page,int answer)
    {
        page.unsavedPromptOverride=[answer](auto complete){complete(answer);};
    }
    static void answer(ProjectComponent& page,int& asked,const int& choice)
    {
        page.unsavedPromptOverride=[&asked,&choice](auto complete){++asked;complete(choice);};
    }
};
}

namespace
{
using namespace sparc::test;
using namespace xtc;
using namespace xtc::persistence;

using Entries=std::map<juce::String,juce::MemoryBlock>;
Entries readEntries(const juce::File& file)
{
    juce::ZipFile archive(file);
    Entries entries;
    for(int i=0;i<archive.getNumEntries();++i)
    {
        std::unique_ptr<juce::InputStream> stream(archive.createStreamForEntry(i));
        check(stream!=nullptr,"archive entry");
        stream->readIntoMemoryBlock(entries[archive.getEntry(i)->filename]);
    }
    return entries;
}

juce::var json(const juce::MemoryBlock& data)
{
    return juce::JSON::parse(juce::String::fromUTF8(static_cast<const char*>(data.getData()),(int)data.getSize()));
}

juce::MemoryBlock encode(const juce::var& value)
{
    const auto text=juce::JSON::toString(value,true);
    return {text.toRawUTF8(),text.getNumBytesAsUTF8()};
}

void writeEntries(const juce::File& file,Entries& entries,juce::var manifest)
{
    for(auto& row:*manifest["entries"].getArray())
    {
        const auto& bytes=entries.at(row["path"].toString());
        row.getDynamicObject()->setProperty("size",(juce::int64)bytes.getSize());
        row.getDynamicObject()->setProperty("sha256",juce::SHA256(bytes).toHexString());
    }
    entries["manifest.json"]=encode(manifest);
    juce::ZipFile::Builder builder;
    for(const auto& [name,data]:entries)
        builder.addEntry(new juce::MemoryInputStream(data,false),0,name,juce::Time::getCurrentTime());
    auto stream=file.createOutputStream();
    check(stream&&builder.writeToStream(*stream,nullptr),"build archive fixture");
}

void save(const juce::File& file,const SystemPresetSnapshot& state,bool replace=false)
{
    juce::String error;
    if(!SystemPresetSerializer::save(file,state,error,replace))throw Failure(error.toStdString());
}
SystemPresetSnapshot load(const juce::File& file)
{
    SystemPresetSnapshot state;juce::String error;
    if(!SystemPresetSerializer::load(file,file.getSiblingFile("assets"),state,error,SystemPresetSerializer::AssetLifetime::staged))
        throw Failure(error.toStdString());
    return state;
}

SystemPresetSnapshot routed(int count)
{
    SystemPresetSnapshot p;p.name="shaker";p.routing.inputChannels.resize(2);p.routing.outputChannels.resize((size_t)count);
    auto& tr=p.routing.outputChannels.back();tr.role=OutputRole::tr;tr.speakerPosition="TR";
    tr.dsp.trSlope={true,80,-6,12,-120};tr.dsp.trDeviceGainDb=-7;
    p.playbackOutputs.emplace();p.playbackOutputs->layout=p.routing;
    auto& bank=p.playbackOutputs->active();bank.configured=true;bank.includeTr=true;bank.routing=p.routing;
    return p;
}

void legacy()
{
    ScopedFolder dir;
    const auto current=dir.path.getChildFile("current.sparcproject");
    save(current,routed(2));
    auto data=readEntries(current);
    auto root=json(data.at("system.json"));
    const auto unmark=[](juce::var route)
    {
        for(auto key:{"inputs","outputs"})
            for(auto& c:*route[key].getArray())
                c["dsp"]["trSlope"].getDynamicObject()->removeProperty("responseLawVersion");
    };
    unmark(root["routing"]);
    unmark(root["playbackOutputs"]["layout"]);
    for(auto& b:*root["playbackOutputs"]["banks"].getArray())unmark(b["routing"]);
    data["system.json"]=encode(root);
    auto file=dir.path.getChildFile(juce::String::fromUTF8("예전 프로젝트 é.sparcproject"));
    writeEntries(file,data,json(data.at("manifest.json")));
    for(int i=0;i<3;++i)
    {
        auto p=load(file);
        check(p.playbackOutputs.has_value(),"lost output banks");
        checkNear(p.routing.outputChannels.at(1).dsp.trDeviceGainDb,-25.24,1e-8,"migrated root");
        checkNear(p.playbackOutputs->active().routing.outputChannels.at(1).dsp.trDeviceGainDb,-25.24,1e-8,"migrated bank");
        if(i!=2){file=dir.path.getChildFile(juce::String(i)+".sparcproject");save(file,p);}
    }
    checkNear(load(current).routing.outputChannels.at(1).dsp.trDeviceGainDb,-7,1e-8,"current level re-migrated");
}

measurements::MeasurementPath samplePath(int output)
{
    measurements::MeasurementPath p;
    p.key.target={measurements::MeasurementTargetDomain::hardwareOutput,output};
    p.key.receiver=measurements::MeasurementReceiverRole::omnidirectionalMicrophone;
    p.stableLabel="speaker "+juce::String(output);p.sampleRate=48000;
    p.playbackOutputChannel=p.routingOutputIndex=output;p.physicalMicChannel=1;
    p.capturedOutputChannelCount=2;p.capturedOutputRoles={OutputRole::speaker,OutputRole::speaker};
    p.validatedDirectPeakSample=12;p.impulseSamples.assign(128,0.f);p.impulseSamples[12]=.5f;
    p.capturedTopologyIdentifier="DAC";p.measurementPositionId="P2";p.analysisRevision=7;
    p.captureCondition="worn";p.headphoneIdentifier="H";p.capturedUtc="2026-12-01";
    p.responseCalibrationIdentity="ref";p.selectedForExport=false;p.visible=false;
    p.acousticTiming.snrDb=53;p.acousticTiming.message="test";
    p.verificationOutputChannels={0,1};p.verificationLimited=true;
    p.verificationAppliedRevision=17;p.verificationNote="check";
    return p;
}

void sweep()
{
    ScopedFolder dir;juce::String error;
    auto file=dir.path.getChildFile("mixed.sparcproject");
    SystemPresetSnapshot p;
    auto a=samplePath(0),b=samplePath(1);
    for(const auto& path:{a,b})
        check(p.roomCorrection.measurements.replaceTarget(path.key.target,{path},error),"legacy capture");
    save(file,p);
    auto prior=load(file);
    check(!prior.roomCorrection.measurements.findPath(a.key)->sweepRangeHz,"invented old range");
    b.sweepRangeHz=std::array{13.5,21500.};b.impulseSamples[12]=.75f;
    check(prior.roomCorrection.measurements.replaceTarget(b.key.target,{b},error),"partial remeasurement");
    save(file,prior,true);
    auto mixed=load(file);
    const auto* old=mixed.roomCorrection.measurements.findPath(a.key);
    const auto* fresh=mixed.roomCorrection.measurements.findPath(b.key);
    check(old&&!old->sweepRangeHz&&old->impulseSamples==a.impulseSamples,"untouched measurement changed");
    check(fresh&&fresh->sweepRangeHz==b.sweepRangeHz,"partial remeasurement lost its sweep range");
    check(fresh->impulseSamples==b.impulseSamples&&fresh->analysisRevision==7&&fresh->verificationNote=="check"
          &&fresh->acousticTiming.snrDb==53&&!fresh->visible&&!fresh->selectedForExport,"measurement changed");
}

void invalidBand()
{
    ScopedFolder dir;juce::String error;
    auto p=samplePath(0);p.sweepRangeHz=std::array{10.,24001.};
    SystemPresetSnapshot state;
    check(state.roomCorrection.measurements.replaceTarget(p.key.target,{p},error),"fixture");
    check(!SystemPresetSerializer::save(dir.path.getChildFile("bad.sparcproject"),state,error),"above-Nyquist range silently dropped");
}

void wide()
{
    ScopedFolder dir;
    const auto file=dir.path.getChildFile("interface.sparcproject");
    save(file,routed(64));
    const auto p=load(file);
    check(p.playbackOutputs&&p.playbackOutputs->layout.outputChannels.size()==64,"lost physical output rows");
    checkNear(p.playbackOutputs->active().routing.outputChannels.at(63).dsp.trDeviceGainDb,-7,0,"last output");
}

void cleanup()
{
    ScopedFolder dir;
    auto source=dir.path.getChildFile("source.csv");check(source.replaceWithText("20,0\n20000,1"),"curve");
    spatial::SpatialPostEqSettings eq;eq.headphone.impulseFile=source.getFullPathName();
    auto library=dir.path.getChildFile("library");juce::String error;
    check(headphone_presets::save(library,"original",eq,error),"save original");
    eq.headphone.targetCurveFile=dir.path.getChildFile("missing.csv").getFullPathName();
    check(!headphone_presets::save(library,"partial",eq,error),"accepted missing file");
    check(library.getChildFile("Assets").getNumberOfChildFiles(juce::File::findDirectories)==1,"unpublished asset directory retained");
    check(headphone_presets::load(library.getChildFile("original.sparcheadphone"),eq,error),"previous preset damaged");
}

void metadata()
{
    ScopedFolder dir;
    const auto file=dir.path.getChildFile("normal.sparcproject");
    save(file,routed(2));
    auto data=readEntries(file);
    auto manifest=json(data.at("manifest.json"));
    juce::var nested(1);
    for(int n=0;n<70;++n){juce::Array<juce::var> level;level.add(nested);nested=level;}
    manifest.getDynamicObject()->setProperty("note",nested);
    const auto altered=dir.path.getChildFile("over-limit.sparcproject");
    writeEntries(altered,data,manifest);
    SystemPresetSnapshot snapshot;snapshot.name="original";juce::String error;
    check(!SystemPresetSerializer::load(altered,dir.path.getChildFile("assets"),snapshot,error),"accepted over-depth manifest");
    check(snapshot.name=="original","failed load changed document");
}

void blockedClose()
{
    ScopedFolder dir;
    juce::ApplicationProperties props;juce::PropertiesFile::Options options;
    options.folderName=dir.path.getFullPathName();options.applicationName="test";options.filenameSuffix="settings";
    options.osxLibrarySubFolder="Application Support";options.doNotSave=true;props.setStorageParameters(options);
    AppStateStore store(props,dir.path);store.beginProjectSession();
    auto audio=std::make_unique<AudioEngine>();
    head_tracking::HeadTrackingService tracking;
    auto routing=std::make_unique<RoutingComponent>(store,*audio);
    auto session=std::make_unique<SpatialSession>(store,*audio);
    auto process=std::make_unique<MainComponent>(store,*audio,tracking,false);
    auto workspace=std::make_shared<measurements::RoomCorrectionWorkspace>();
    ProjectComponent page(dir.path);ProjectPromptTestAccess::choose(page,1);
    ProjectController controller(store,*audio,*routing,*process,*session,workspace,page);
    workspace->setMeasurementInputIdentity("new input");
    check(audio->getMeasurementSession().beginMeasurementWorkflow(&page),"measurement busy fixture");
    auto intent=std::make_shared<bool>(false);std::weak_ptr<bool> held=intent;
    controller.requestClose([intent]{*intent=true;});
    audio->getMeasurementSession().endMeasurementWorkflow(&page);
    check(!*intent&&page.isModified()&&!controller.isBusy(),"blocked save changed document or closed");
    intent.reset();
    check(held.expired(),"blocked chooser retained close action for next save");
}

void wording()
{
    ScopedFolder dir;ProjectComponent page(dir.path);
    for(auto* child:page.getChildren())if(auto* label=dynamic_cast<juce::Label*>(child))
        check(!label->getText().contains(juce::String::fromUTF8("파일 탐색기")),"platform-specific file manager in project instructions");
}

void workspaceFields()
{
    using namespace xtc::measurements;
    ScopedFolder dir;
    auto p=samplePath(1);p.sampleRate=44100;p.sweepRangeHz=std::array{22.,22050.};
    SystemPresetSnapshot state;auto& room=state.roomCorrection;juce::String error;
    check(room.measurements.replaceTarget(p.key.target,{p},error),"workspace path");
    room.measurementPositionId="seat";room.measurementInputIdentity="mic";
    room.revision=42;room.measurementContextRevision=12;room.plotRevision=34;
    room.stagedWorkflow=juce::JSON::parse(R"({"stage":"[ { ] }","count":3})");
    room.targetCurveInitialised=true;
    room.targetCurve={-4.,-.75,{true,110.,3.,.8},{{500.,-1.25},{3000.,1.}}};
    auto& cal=room.microphoneCalibration;
    cal.applyFrequencyResponse=cal.applySpl=true;cal.calibratorFrequencyHz=500;
    cal.physicalCalibratorOffsetDb=114;cal.physicalCalibratorReferenceSpl=94;cal.physicalCalibratorMeasuredDbfs=-20;
    cal.calibratedInputDeviceName=juce::String::fromUTF8("측정 마이크");cal.calibratedPhysicalInputChannel=1;
    auto& profile=cal.profile.emplace();
    profile.sourceName="mic.txt";profile.sourceFormat="REW";profile.serialNumber="S2";profile.analogGainDb=8;
    profile.points={{50.,1.,5.},{17000.,-2.,-30.}};profile.phaseAvailable=profile.phaseComplete=true;
    profile.convention=MicrophoneCalibrationCurveConvention::correctionToAdd;
    profile.sensitivityDbfsAt94DbSpl=-20;profile.sensitivityKind=MicrophoneSensitivityKind::rewSensitivityDbfsAt94;
    auto& entry=room.designs.emplace_back();entry.key=p.key;entry.stableId=measurementPathStableId(p.key);
    entry.included=false;entry.restrictedRoleAuthorised=true;
    entry.settings={2048,FractionalOctaveSmoothingMode::octave12,31.,16000.,4.,16.,CrossoverType::highPass,
                    95.,6,CorrectionConditioningMode::stable,8.,false};
    state.appliedRoomCorrection=room;state.verificationRoomCorrection=room;
    const auto file=dir.path.getChildFile("fields.sparcproject");
    save(file,state);
    const auto loaded=load(file);
    check(loaded.appliedRoomCorrection&&loaded.verificationRoomCorrection,"missing workspaces");
    for(auto* w:{&loaded.roomCorrection,&*loaded.appliedRoomCorrection,&*loaded.verificationRoomCorrection})
    {
        check(w->microphoneCalibration==cal&&w->targetCurve==room.targetCurve&&w->targetCurveInitialised,"calibration or target");
        check(w->revision==42&&w->plotRevision==34&&w->measurementContextRevision==12&&w->measurementPositionId=="seat"
              &&w->measurementInputIdentity=="mic"&&juce::JSON::toString(w->stagedWorkflow)==juce::JSON::toString(room.stagedWorkflow),"workspace");
        const auto& design=w->designs.at(0);
        check(design.settings==entry.settings&&design.key==entry.key&&!design.included&&!design.restrictedRoleAuthorised,"design or session approval");
        const auto* path=w->measurements.findPath(p.key);
        check(path&&path->sweepRangeHz==p.sweepRangeHz&&path->sampleRate==44100&&path->impulseSamples==p.impulseSamples
              &&path->stableLabel==p.stableLabel&&path->capturedOutputRoles==p.capturedOutputRoles&&path->physicalMicChannel==1
              &&path->capturedTopologyIdentifier=="DAC"&&path->responseCalibrationIdentity=="ref"&&path->captureCondition=="worn"
              &&path->measurementPositionId=="P2"&&path->capturedUtc==p.capturedUtc&&path->headphoneIdentifier=="H"
              &&path->verificationOutputChannels==p.verificationOutputChannels&&path->verificationAppliedRevision==17
              &&path->verificationLimited&&path->validatedDirectPeakSample==12,"measurement fields");
    }
}

void incompleteRange()
{
    ScopedFolder dir;
    measurements::RoomCorrectionWorkspace::Snapshot room;
    auto p=samplePath(0);p.sweepRangeHz=std::array{10.,20000.};juce::String error;
    check(room.measurements.replaceTarget(p.key.target,{p},error),"measurement");
    const auto file=dir.path.getChildFile("full.sparcproj");
    check(SparcProjectSerializer::saveRoomCorrectionWorkspace(file,room,error),"workspace");
    auto entries=readEntries(file);
    auto workspace=json(entries.at("workspace.json"));
    workspace["paths"][0].getDynamicObject()->removeProperty("sweepEndHz");
    entries["workspace.json"]=encode(workspace);
    auto incomplete=dir.path.getChildFile("incomplete.sparcproj");
    writeEntries(incomplete,entries,json(entries.at("manifest.json")));
    room.revision=88;
    check(!SparcProjectSerializer::loadRoomCorrectionWorkspace(incomplete,room,error)&&room.revision==88,"incomplete range committed");
}

void timingConsistency()
{
    ScopedFolder dir;juce::String error;
    measurements::RoomCorrectionWorkspace::Snapshot room;
    auto path=samplePath(0);
    path.acousticTiming.status=measurements::AcousticTimingStatus::valid;
    path.acousticTiming.referenceOutputIndex=1;
    path.acousticTiming.confidence=.95;
    path.acousticTiming.relativeDelaySamples=48;
    path.acousticTiming.relativeDelayMs=1;
    check(room.measurements.replaceTarget(path.key.target,{path},error),"timing fixture");
    const auto file=dir.path.getChildFile("timing.sparcproj");
    check(SparcProjectSerializer::saveRoomCorrectionWorkspace(file,room,error),error.toStdString());
    auto entries=readEntries(file);
    auto document=json(entries.at("workspace.json"));
    for(const auto offset:{-.5,.5,-.51,.51})
    {
        document["paths"][0]["timing"].getDynamicObject()->setProperty("relativeDelaySamples",48.+offset);
        entries["workspace.json"]=encode(document);
        const auto changed=dir.path.getNonexistentChildFile("rounded",".sparcproj");
        writeEntries(changed,entries,json(entries.at("manifest.json")));
        room.revision=91;
        const bool ok=SparcProjectSerializer::loadRoomCorrectionWorkspace(changed,room,error);
        check(ok==(std::abs(offset)<=.5),"relative timing tolerance: "+error.toStdString());
        if(!ok)check(room.revision==91&&error.contains("delay"),"inconsistent timing changed the workspace");
    }
}

// Any file that is gone stops the save. The user has to learn which one.
void missingFiles()
{
    ScopedFolder dir;juce::String error;
    const auto target=dir.path.getChildFile("saved.sparcproject"),gone=dir.path.getChildFile("room gone.wav");
    const auto refused=[&](const SystemPresetSnapshot& state,const char* what)
    {
        check(!SystemPresetSerializer::save(target,state,error),what);
        check(error.contains("room gone.wav"),what);
        check(!target.exists(),what);
    };
    auto fir=routed(2);
    auto& convolution=fir.playbackOutputs->active().routing.outputChannels[0].convolution;
    convolution.mode=InputConvolutionMode::customFile;convolution.filePath=gone.getFullPathName();
    refused(fir,"output filter");
    fir=routed(2);
    fir.routing.outputChannels[0].convolution.mode=InputConvolutionMode::customFile;
    fir.routing.outputChannels[0].convolution.filePath=gone.getFullPathName();
    refused(fir,"live output filter");
    auto matrix=routed(2);auto& bank=matrix.playbackOutputs->active();
    bank.mimoFile=gone.getFullPathName();bank.mimoSha256=juce::SHA256().toHexString();bank.mimoOutputIds={"FL"};
    refused(matrix,"matrix");

    // Unassigning the matrix is the way out, although the designer still
    // remembers the same generated file.
    bank.mimoFile.clear();bank.mimoSha256.clear();bank.mimoOutputIds.clear();
    bank.mimoRecipe=mimo::emptyRecipe(false);
    auto* recipe=bank.mimoRecipe.getDynamicObject();
    recipe->setProperty("candidate_file",gone.getFullPathName());recipe->setProperty("review_file",gone.getFullPathName());
    recipe->setProperty("candidate_key","key");
    save(target,matrix);
    const auto stored=load(target).playbackOutputs->active().mimoRecipe;
    check(stored.isObject()&&!stored.hasProperty("candidate_file")&&!stored.hasProperty("candidate_key"),"a vanished design is still offered");
    check(bank.mimoRecipe.hasProperty("candidate_file"),"saving changed the open project");
    // A design that exists is kept.
    const auto kept=dir.path.getChildFile("kept.sparcmimo");check(kept.replaceWithText("design"),"write");
    recipe->setProperty("candidate_file",kept.getFullPathName());recipe->setProperty("review_file",kept.getFullPathName());
    save(target,matrix,true);
    check(load(target).playbackOutputs->active().mimoRecipe["candidate_file"].toString().isNotEmpty(),"an existing design was dropped");
}

void rejectedArchive()
{
    ScopedFolder dir;juce::String error;
    auto file=dir.path.getChildFile("saved.sparcproject");
    const auto state=routed(2);save(file,state);
    const auto digest=juce::SHA256(file).toHexString();
    auto invalid=state;invalid.routing.outputChannels[0].convolution.mode=InputConvolutionMode::customFile;
    check(!SystemPresetSerializer::save(file,invalid,error,true),"missing FIR accepted");
    checkText(juce::SHA256(file).toHexString(),digest,"failed overwrite");
    auto entries=readEntries(file);auto manifest=json(entries.at("manifest.json"));
    manifest.getDynamicObject()->setProperty("version",4);
    auto future=dir.path.getChildFile("future.sparcproject");
    writeEntries(future,entries,manifest);
    SystemPresetSnapshot old;old.name="previous";
    check(!SystemPresetSerializer::load(future,dir.path,old,error)&&old.name=="previous","future version committed");
    juce::MemoryBlock bytes;check(file.loadFileAsData(bytes),"read test fixture");
    const auto cut=dir.path.getChildFile("short.sparcproject");
    check(cut.replaceWithData(bytes.getData(),bytes.getSize()/2),"truncate fixture");
    check(!SystemPresetSerializer::load(cut,dir.path,old,error)&&old.name=="previous","truncated document committed");
}

void revisions()
{
    ProjectState state;state.markEdited();auto prior=state.captureSave();
    state.markEdited();
    check(state.saveSucceeded(prior,"first")&&state.dirty(),"edit during save lost");
    check(!state.saveSucceeded(prior,"duplicate")&&state.path()=="first","duplicate completion");
    auto stale=state.captureSave();state.newUntitled();
    check(!state.saveSucceeded(stale,"old")&&state.untitled()&&!state.dirty(),"old completion replaced new document");
}

#if JUCE_MAC
void racingFile()
{
    const auto folder=juce::File::getSpecialLocation(juce::File::tempDirectory).getNonexistentChildFile(juce::String::fromUTF8("경쟁 저장"),{});
    check(folder.createDirectory().wasOk(),"scratch folder");
    const auto candidate=folder.getChildFile("candidate.tmp"),target=folder.getChildFile(juce::String::fromUTF8("프로젝트.sparcproject"));
    check(candidate.replaceWithText("new")&&target.replaceWithText("other writer"),"two files");
    check(!project_file_publication::linkNew(candidate,target),"fallback replaced a racing destination");
    check(!project_file_publication::moveNew(candidate,target),"publication replaced a file that appeared in between");
    check(target.loadFileAsString()=="other writer"&&candidate.loadFileAsString()=="new","a refused publication changed a file");
    check(target.deleteFile()&&project_file_publication::moveNew(candidate,target)&&target.loadFileAsString()=="new"
        &&!candidate.exists(),"ordinary publication");
    folder.deleteRecursively();
}
#endif

// Outputs without hardware. The type is registered before the engine starts, so
// JUCE never creates its own driver types.
struct FakeOutput { juce::String name; bool present=true,busy=false; int channels=2; };
class FakeOutputDevice final : public juce::AudioIODevice
{
public:
    explicit FakeOutputDevice(FakeOutput& e) : juce::AudioIODevice(e.name,"Fake"),endpoint(e) {}
    ~FakeOutputDevice() override { close(); }
    juce::StringArray getOutputChannelNames() override
    { juce::StringArray names;for(int i=0;i<endpoint.channels;++i)names.add("Out "+juce::String(i+1));return names; }
    juce::StringArray getInputChannelNames() override { return {}; }
    juce::Array<double> getAvailableSampleRates() override { return {48000.}; }
    juce::Array<int> getAvailableBufferSizes() override { return {512}; }
    int getDefaultBufferSize() override { return 512; }
    juce::String open(const juce::BigInteger&,const juce::BigInteger& wanted,double,int) override
    {
        close();
        if(endpoint.busy)return "device in use";
        active=wanted;active.setRange(endpoint.channels,1024,false);opened=true;return {};
    }
    void close() override { stop();opened=false; }
    bool isOpen() override { return opened; }
    void start(juce::AudioIODeviceCallback* c) override { if(opened&&c){c->audioDeviceAboutToStart(this);callback=c;} }
    void stop() override { if(auto* c=std::exchange(callback,nullptr))c->audioDeviceStopped(); }
    bool isPlaying() override { return callback!=nullptr; }
    juce::String getLastError() override { return {}; }
    int getCurrentBufferSizeSamples() override { return 512; }
    double getCurrentSampleRate() override { return 48000.; }
    int getCurrentBitDepth() override { return 24; }
    juce::BigInteger getActiveOutputChannels() const override { return active; }
    juce::BigInteger getActiveInputChannels() const override { return {}; }
    int getOutputLatencyInSamples() override { return 0; }
    int getInputLatencyInSamples() override { return 0; }
private:
    FakeOutput& endpoint;juce::BigInteger active;bool opened=false;juce::AudioIODeviceCallback* callback=nullptr;
};
class FakeOutputType final : public juce::AudioIODeviceType
{
public:
    explicit FakeOutputType(std::array<FakeOutput,2>& list) : juce::AudioIODeviceType("Fake"),endpoints(list) {}
    void scanForDevices() override {}
    juce::StringArray getDeviceNames(bool input) const override
    { juce::StringArray names;if(!input)for(const auto& e:endpoints)if(e.present)names.add(e.name);return names; }
    int getDefaultDeviceIndex(bool) const override { return 0; }
    int getIndexOfDevice(juce::AudioIODevice* d,bool input) const override { return d?getDeviceNames(input).indexOf(d->getName()):-1; }
    bool hasSeparateInputsAndOutputs() const override { return true; }
    juce::AudioIODevice* createDevice(const juce::String& output,const juce::String&) override
    { for(auto& e:endpoints)if(e.present&&e.name==output)return new FakeOutputDevice(e);return nullptr; }
    void changed() { callDeviceChangeListeners(); }
private:
    std::array<FakeOutput,2>& endpoints;
};

// The project page of a running app. "AirPods" is the system default.
struct ProjectApp
{
    explicit ProjectApp(const juce::String& settings={},bool defaultPresent=true,int defaultChannels=2)
    {
        endpoints[0].present=defaultPresent;endpoints[0].channels=defaultChannels;
        juce::PropertiesFile::Options options;
        options.folderName=dir.path.getFullPathName();options.applicationName="test";options.filenameSuffix="settings";
        options.osxLibrarySubFolder="Application Support";options.doNotSave=true;props.setStorageParameters(options);
        store=std::make_unique<AppStateStore>(props,dir.path);store->beginProjectSession();
        auto added=std::make_unique<FakeOutputType>(endpoints);type=added.get();
        engine=std::make_unique<AudioEngine>();engine->getDeviceManager().addAudioDeviceType(std::move(added));
        juce::String error;engine->initialise(error,settings,{},0);
        check(engine->getDeviceManager().getAvailableDeviceTypes().size()==1,"only the fake driver may exist");
        routing=std::make_unique<RoutingComponent>(*store,*engine);
        session=std::make_unique<SpatialSession>(*store,*engine);
        process=std::make_unique<MainComponent>(*store,*engine,tracking,false);
        page=std::make_unique<ProjectComponent>(dir.path);ProjectPromptTestAccess::answer(*page,asked,answer);
        controller=std::make_unique<ProjectController>(*store,*engine,*routing,*process,*session,workspace,*page);
        if(device().isNotEmpty())check(until([&]{return engine->isRoutingRestoreReady();}),"start");
    }
    // Runs messages and the audio callback. The limit only bounds a failure.
    bool until(const std::function<bool()>& done,double limitMs=20000)
    {
        const auto end=juce::Time::getMillisecondCounterHiRes()+limitMs;
        while(!done())
        {
            if(juce::Time::getMillisecondCounterHiRes()>end)return false;
           #if JUCE_MAC
            CFRunLoopRunInMode(kCFRunLoopDefaultMode,.002,true);
           #elif JUCE_WINDOWS
            MSG message;
            while(PeekMessage(&message,nullptr,0,0,PM_REMOVE)){TranslateMessage(&message);DispatchMessage(&message);}
            juce::Thread::sleep(1);
           #else
            juce::Thread::sleep(1);
           #endif
            play();
        }
        return true;
    }
    void play()
    {
        if(!advanceAudio)return;
        auto* d=engine->getDeviceManager().getCurrentAudioDevice();
        if(!d||!d->isPlaying())return;
        const juce::ScopedLock lock(engine->getDeviceManager().getAudioCallbackLock());
        const int channels=d->getActiveOutputChannels().countNumberOfSetBits();
        juce::AudioBuffer<float> out(std::max(1,channels),512);out.clear();
        engine->audioDeviceIOCallbackWithContext(nullptr,0,out.getArrayOfWritePointers(),channels,512,{});
    }
    void spend(double ms) { until([]{return false;},ms); }
    void idle(const char* what) { check(until([&]{return !controller->isBusy();}),std::string(what)+": "+page->getStatus().toStdString()); }
    juce::String device() const
    { const auto* d=engine->getDeviceManager().getCurrentAudioDevice();return d?d->getName():juce::String(); }
    juce::File saved(const char* name)
    {
        const auto file=dir.path.getChildFile(name);
        controller->saveProjectFile(file,file.existsAsFile());idle("save");
        check(file.existsAsFile(),"not saved: "+page->getStatus().toStdString());
        return file;
    }
    void opened(const juce::File& file,const char* what)
    {
        controller->openProjectFile(file);idle(what);
        check(page->getStatus().contains(juce::String::fromUTF8("프로젝트 열기 완료")),std::string(what)+": "+page->getStatus().toStdString());
    }
    // Neither the live engine nor the stored settings may name a device.
    void unchosen(const char* what)
    {
        spend(700); // Lets the device notifications save, and the document poll run once.
        checkText(engine->serialiseDeviceState(),{},std::string(what)+", live choice");
        checkText(store->loadAudioDeviceStateXml(),{},std::string(what)+", settings");
    }
    ScopedFolder dir;
    std::array<FakeOutput,2> endpoints{FakeOutput{"AirPods"},FakeOutput{"Speakers"}};
    juce::ApplicationProperties props;
    std::unique_ptr<AppStateStore> store;
    std::unique_ptr<AudioEngine> engine;
    FakeOutputType* type=nullptr;
    head_tracking::HeadTrackingService tracking;
    std::unique_ptr<RoutingComponent> routing;
    std::unique_ptr<SpatialSession> session;
    std::unique_ptr<MainComponent> process;
    std::shared_ptr<measurements::RoomCorrectionWorkspace> workspace=std::make_shared<measurements::RoomCorrectionWorkspace>();
    bool advanceAudio=true;
    int asked=0,answer=0; // Of the question about unsaved changes. 0 cancels, 2 discards.
    std::unique_ptr<ProjectComponent> page;
    std::unique_ptr<ProjectController> controller;
};

void queuedSaveRace()
{
    ProjectApp app;
    const auto target=app.dir.path.getChildFile("new.sparcproject");
    bool blocked=true;
    app.controller->capturePlaybackOutputs=[&](auto&,juce::String&,bool& busy)
    {busy=blocked;return !busy;};
    app.controller->saveProjectFile(target);
    check(app.controller->isBusy()&&!target.exists(),"save was not queued");
    check(target.replaceWithText("external writer"),"competing create");
    blocked=false;
    app.idle("queued create");
    checkText(target.loadFileAsString(),"external writer","queued save replaced another writer");
    check(app.store->recentProjectFile()!=target,"failed create bound the competing file");
    app.controller->saveProjectFile(target,true);
    app.idle("confirmed overwrite");
    check(load(target).name=="new","confirmed replacement failed");
}

void chooserSaveRace()
{
    ProjectApp app;
    juce::ScopedMessageBox prompt;
    for(const auto* name:{"new.sparcproject","new.sparccorrection"})
    {
        const auto target=app.dir.path.getChildFile(name);
        std::optional<SaveTargetDecision> decision;
        const auto callback=[&]{confirmChosenSaveTarget(prompt,target,[&](auto result){decision=result;});};
        callback();
        check(decision==SaveTargetDecision::create,"new path received replacement permission");
        // A competing writer publishes after the user picked a new name,
        // but before the asynchronous chooser result reaches the controller.
        check(target.replaceWithText("external writer"),"competing writer");
        for(const bool approve:{false,true})
        {
            decision.reset();
            callback();
            check(!decision,"existing path inferred approval from the chooser");
            check(app.until([]{return juce::Component::getCurrentlyModalComponent()!=nullptr;},2000),"no overwrite confirmation");
            auto* dialog=dynamic_cast<juce::AlertWindow*>(juce::Component::getCurrentlyModalComponent());
            check(dialog&&dialog->getDescription().contains(target.getFullPathName()),"wrong overwrite target");
            dialog->triggerButtonClick(juce::String::fromUTF8(approve?"덮어쓰기":"취소"));
            check(app.until([&]{return decision.has_value();},2000),"overwrite dialog did not complete");
            check(decision==(approve?SaveTargetDecision::replace:SaveTargetDecision::cancel),"wrong overwrite intent");
            checkText(target.loadFileAsString(),"external writer","chooser changed the file before publication");
        }
    }
}

void narrowerDevice()
{
    ProjectApp app({},true,7);
    const auto target=app.dir.path.getChildFile("narrow.sparcproject");
    check(app.engine->getActiveOutputChannelCount()==7,"seven-channel device");
    // Simulate the retained graph's bindings replacing the live ones during capture.
    app.controller->capturePlaybackOutputs=[](auto& snapshot,juce::String&,bool&)
    {snapshot.routing.outputChannels.resize(8);return true;};
    app.controller->saveProjectFile(target);app.idle("narrow output");
    check(!target.exists()&&app.page->getStatus().contains(juce::String::fromUTF8("채널 수")),"saved an unloadable project");
    app.controller->capturePlaybackOutputs={};
    app.opened(app.saved("narrow.sparcproject"),"matching channel count");
}

void partialProjectRollback()
{
    for(bool failRollback:{false,true})
    {
        ProjectApp app;
        const auto first=app.saved("A.sparcproject"),second=app.dir.path.getChildFile("B.sparcproject");
        auto document=load(first);
        const auto initialGain=document.routing.atmosGainDb;
        document.routing.atmosGainDb=-6;
        save(second,document);
        const auto original=juce::SHA256(first).toHexString(),incoming=juce::SHA256(second).toHexString();

        // Reject only the captured rollback routing, never the file on disk.
        if(failRollback)app.controller->capturePlaybackOutputs=[](auto& prior,juce::String&,bool&)
        {prior.routing.atmosGainDb=13;return true;};
        bool changed=false;
        app.session->onConfigurationChanged=[&]
        {
            // Invalidate B's workspace revision after its routing is live.
            if(!changed&&juce::exactlyEqual(app.engine->getRoutingState().atmosGainDb,-6.0))
            {
                changed=true;
                app.workspace->setMeasurementInputIdentity("changed during installation");
            }
        };
        app.controller->openProjectFile(second);app.idle("partial open");
        app.session->onConfigurationChanged={};
        app.controller->capturePlaybackOutputs={};
        check(changed&&!app.engine->isSystemPresetTransactionActive(),"did not finish partial installation");
        if(!failRollback)
        {
            checkNear(app.engine->getRoutingState().atmosGainDb,initialGain,0,"A routing after rollback");
            check(!app.page->isModified()&&app.page->getSummary().startsWith("A |"),"successful rollback detached A");
            continue;
        }
        checkNear(app.engine->getRoutingState().atmosGainDb,-6,0,"B routing after rollback failure");
        check(app.page->isModified()&&app.page->getSummary().startsWith(juce::String::fromUTF8("제목 없는 프로젝트 |")),
              "failed rollback retained a save target: "+app.page->getSummary().toStdString());
        bool closed=false;
        app.controller->requestClose([&]{closed=true;});
        check(!closed&&app.asked==1,"closing skipped the unsaved recovery prompt");
        const auto recovery=app.saved("recovery.sparcproject");
        app.workspace->setMeasurementInputIdentity("recovered");
        app.page->onSave();app.idle("save recovered project");
        checkText(load(recovery).roomCorrection.measurementInputIdentity,"recovered","ordinary save target");
        checkText(juce::SHA256(first).toHexString(),original,"recovery overwrote A");
        checkText(juce::SHA256(second).toHexString(),incoming,"recovery overwrote B");
    }
}

void installedEdit()
{
    ProjectApp app;
    const auto second=app.saved("B.sparcproject");
    auto document=load(second);
    check(document.spatial&&!document.spatial->enabled,"expected disabled playback");
    document.spatialDraft=document.spatial;
    document.spatialDraft->enabled=true;
    document.spatialDraft->spatialGainTrimDb=-4.5;
    document.resumeSpatialPreparation=false;
    save(second,document,true);
    const auto first=app.saved("A.sparcproject");
    const auto original=juce::SHA256(first).toHexString();
    // The main window synchronises the playback destination on unlock. This
    // can stage a provisional renderer configuration before the draft loads.
    app.controller->onProjectLoadingChanged=[&app](bool loading)
    {
        if(loading)return;
        auto provisional=app.session->configuration();
        provisional.spatialGainTrimDb=-1;
        app.session->stageRendererDraft(provisional);
    };
    app.controller->openProjectFile(second);
    check(app.until([&]{return app.page->getStatus().contains(juce::String::fromUTF8("프로젝트 적용 완료"));}),"install B");
    auto calibration=app.workspace->microphoneCalibration();
    calibration.calibratorFrequencyHz=500;
    juce::String error;
    check(app.workspace->setMicrophoneCalibration(calibration,error),error.toStdString());
    app.idle("edit during warmup");
    check(app.page->isModified()&&app.page->getSummary().startsWith("B |"),"the edited project still points to A");
    checkNear(app.session->configuration().spatialGainTrimDb,-4.5,0,"B lost its unapplied renderer settings");
    app.page->onSave();app.idle("save B");
    checkText(juce::SHA256(first).toHexString(),original,"saving B overwrote A");
    const auto saved=load(second);
    checkNear(saved.roomCorrection.microphoneCalibration.calibratorFrequencyHz,500,0,"B lost the microphone edit");
    check(saved.spatial&&!saved.spatial->enabled&&saved.spatialDraft&&saved.spatialDraft->enabled
        &&!saved.resumeSpatialPreparation,"B lost or applied the saved draft");
    checkNear(saved.spatialDraft->spatialGainTrimDb,-4.5,0,"saving B dropped the renderer draft");
}

void calibrationAcrossProjects()
{
    ProjectApp app;
    MicrophoneCalibrationPreferencesComponent panel(*app.store,app.workspace);
    const auto file=app.dir.path.getChildFile("A.txt");
    check(file.replaceWithText("\"Sens Factor =-1.378dB\"\n20 -1.25\n1000 0.0\n"),"write calibration");
    const auto finished=[&]{return MicrophoneCalibrationLoadTestAccess::done(panel);};
    MicrophoneCalibrationLoadTestAccess::start(panel,file);
    // Install the new project before the message thread can deliver the result,
    // even when the background read has already finished.
    auto second=app.workspace->snapshot();
    second.microphoneCalibration.calibratorFrequencyHz=500;
    juce::String error;
    check(app.workspace->replaceSnapshotIfUnchanged(second,app.workspace->changeRevision(),error),error.toStdString());
    const auto installed=app.workspace->changeRevision();
    check(app.until(finished),"stale load left preferences disabled");
    check(app.workspace->changeRevision()==installed&&app.workspace->microphoneCalibration()==second.microphoneCalibration,
          "A's calibration changed B");

    MicrophoneCalibrationLoadTestAccess::start(panel,file);
    app.workspace->setMeasurementInputIdentity("same-project input edit");
    check(app.until(finished),"same-project load did not finish");
    checkNear(app.workspace->microphoneCalibration().effectiveFrequencyCorrectionDbAt(20),1.25,1e-9,
              "an unrelated edit in B cancelled its calibration");
}

void stalledOpen()
{
    for(bool cancel:{false,true})
    {
        ProjectApp app;
        const auto file=app.saved("stalled.sparcproject");
        if(!cancel)ProjectShutdownChecks::expireSettleOnNextTick(*app.controller);
        app.controller->openProjectFile(file);
        check(app.until([&]{return app.page->getStatus().contains(juce::String::fromUTF8("프로젝트 적용 완료"));}),"install before stall");
        app.advanceAudio=false;
        check(app.page->cancellationAvailable(),"installed open has no way out");
        if(cancel)app.page->cancelOperation();
        bool closed=false;
        app.controller->requestClose([&]{closed=true;});
        check(app.until([&]{return closed;},3000),"close stuck after audio stopped: "+app.page->getStatus().toStdString());
        check(!app.controller->isBusy()&&!app.engine->isSystemPresetTransactionActive(),"stalled install stayed active");
        check(app.page->getStatus().contains(juce::String::fromUTF8(cancel?"취소":"초과")),"unexpected recovery status");
    }
}

juce::String chosen(const char* name)
{
    return "<DEVICESETUP deviceType=\"Fake\" audioOutputDeviceName=\""+juce::String(name)+"\" audioInputDeviceName=\"\" "
        "audioDeviceRate=\"48000.0\" audioDeviceBufferSize=\"512\" audioDeviceInChans=\"0\" audioDeviceOutChans=\"11\"/>";
}
// What the first macOS release wrote while it played on the unchosen default.
const juce::String unrecorded="<DEVICESETUP audioInputDeviceName=\"\" audioOutputDeviceName=\"\" audioDeviceInChans=\"0\" audioDeviceOutChans=\"0\"/>";

juce::String storedPrimary(const juce::File& file)
{
    return json(readEntries(file).at("system.json"))["metadata"]["audioDevices"]["primary"].toString();
}

void devicelessProject()
{
    ScopedFolder dir;
    const auto file=dir.path.getChildFile("source.sparcproject"),slotted=dir.path.getChildFile("slotted.sparcproject");
    {
        ProjectApp app;check(app.saved("p.sparcproject").copyFileTo(file),"copy");
        app.engine->addAuxOutputDevice();
        check(app.saved("p.sparcproject").copyFileTo(slotted),"copy with an empty additional output");
    }
    const auto variant=[&](const char* name,const juce::String& primary,bool slot)
    {
        auto entries=readEntries(slot?slotted:file);auto root=json(entries.at("system.json"));
        auto devices=root["metadata"]["audioDevices"];check(devices.isObject(),"device record");
        devices.getDynamicObject()->setProperty("primary",primary);
        entries["system.json"]=encode(root);
        const auto result=dir.path.getChildFile(name);
        writeEntries(result,entries,json(entries.at("manifest.json")));
        return result;
    };
    const auto old=variant("old.sparcproject",unrecorded,false);
    {
        ProjectApp app;
        app.opened(old,"old project on the default device");
        checkText(app.device(),"AirPods","device kept");
        app.unchosen("old project");
        check(!app.page->isModified(),"an opened project is already modified: "+app.page->getStatus().toStdString());
        check(storedPrimary(app.saved("again.sparcproject")).contains("AirPods"),"saving again records the device");
        // An additional output reopens every device. That is not a choice either.
        app.opened(variant("slot.sparcproject",unrecorded,true),"old project with an additional output");
        checkText(app.device(),"AirPods","device kept with an additional output");
        check(app.engine->getAuxOutputDeviceCount()==1,"additional output slot");
        app.unchosen("additional output");
    }
    {
        ProjectApp app(chosen("AirPods"));
        app.opened(variant("legacy-name.sparcproject","<DEVICESETUP deviceType=\"Fake\" audioDeviceName=\"\"/>",false),"old project on a chosen device");
        check(app.engine->serialiseDeviceState().contains("AirPods"),"choice kept");
    }
    {
        // The file still knows its speaker layout, so it does not start on another
        // output. The user can cancel, or pick that output and open it.
        ProjectApp app(chosen("Speakers"));
        const auto refused=[&]{return app.page->getStatus().contains(juce::String::fromUTF8("미적용"));};
        app.controller->openProjectFile(old);
        check(app.until(refused),"another output: "+app.page->getStatus().toStdString());
        checkText(app.device(),"Speakers","device kept while waiting");
        app.page->cancelOperation();app.idle("cancel");
        checkText(app.device(),"Speakers","device kept after cancelling");
        app.controller->openProjectFile(old);
        check(app.until(refused),"second attempt: "+app.page->getStatus().toStdString());
        auto setup=app.engine->getDeviceManager().getAudioDeviceSetup();setup.outputDeviceName="AirPods";
        check(app.engine->getDeviceManager().setAudioDeviceSetup(setup,true).isEmpty(),"pick the output");
        app.idle("after the pick");
        app.answer=2; // The pick itself changed the document that was open before.
        app.opened(old,"after the pick");
        // A file that names a device opens it.
        ProjectApp other(chosen("Speakers"));
        other.opened(file,"project with a device");
        checkText(other.device(),"AirPods","recorded device");
    }
}

void defaultLost()
{
    ScopedFolder dir;
    const auto file=dir.path.getChildFile("lost.sparcproject");
    {
        ProjectApp app;
        const auto first=app.saved("p.sparcproject");
        const auto primary=storedPrimary(first);
        app.endpoints[0].present=false;app.type->changed();
        check(app.until([&]{return app.device().isEmpty()&&app.engine->getDeviceRecoveryStatus().contains("AirPods");}),"the lost device is named");
        app.spend(700);
        check(!app.page->isModified(),"losing the default changed the project: "+app.page->getStatus().toStdString());
        check(app.saved("p.sparcproject").copyFileTo(file),"copy");
        checkText(storedPrimary(file),primary,"device in a project saved while it is missing");
        bool closed=false;app.controller->requestClose([&]{closed=true;});
        check(closed&&app.asked==0,"quitting asks about a change nobody made");
    }
    ProjectApp next;
    next.opened(file,"next start");
    checkText(next.device(),"AirPods","device after the next start");
    check(!next.page->isModified(),"the reopened project is modified");
}

// Cancelling or failing to open a project returns to the previous state, which
// had no chosen device.
void abandonedOpen()
{
    ScopedFolder dir;
    const auto file=dir.path.getChildFile("speakers.sparcproject");
    { ProjectApp other(chosen("Speakers"));check(other.saved("p.sparcproject").copyFileTo(file),"copy"); }
    ProjectApp app;
    app.controller->openProjectFile(file);
    check(app.until([&]{return app.device()=="Speakers";}),"project device");
    app.page->cancelOperation();app.idle("cancel");
    checkText(app.device(),"AirPods","device after a cancelled open");
    app.unchosen("cancelled open");
    app.endpoints[1].busy=true;
    app.controller->openProjectFile(file);app.idle("failed open");
    check(app.page->getStatus().contains("device in use"),"reason of the failure: "+app.page->getStatus().toStdString());
    checkText(app.device(),"AirPods","device after a failed open");
    app.unchosen("failed open");
    check(!app.page->isModified(),"a failed open modified the project: "+app.page->getStatus().toStdString());
    check(app.controller!=nullptr&&!app.engine->isSystemPresetTransactionActive(),"the output stays muted");
    // Cancelling at the end of the fade, before the timer sees it, must not restore twice.
    app.controller->openProjectFile(file);
    const auto restoring=[&]{return app.page->getStatus().contains(juce::String::fromUTF8("장치를 복원하는 중"))&&app.page->cancellationAvailable();};
    check(app.until([&]{return restoring()||!app.controller->isBusy();})&&restoring(),"the way back waits for the fade");
    for(int i=0;i<1000&&!app.engine->isSystemPresetMuteSettled();++i)app.play();
    check(app.engine->isSystemPresetMuteSettled(),"the output fades");
    app.page->cancelOperation();app.idle("cancel on the way back");
    app.unchosen("cancel on the way back");
    check(!app.page->isModified()&&app.page->getStatus().contains(juce::String::fromUTF8("이전 프로젝트와 장치를 복원했습니다")),
          "cancel on the way back: "+app.page->getStatus().toStdString());
    // A real choice survives the same way back.
    app.endpoints[1].busy=false;
    const auto onDefault=app.saved("d.sparcproject");
    ProjectApp picked(chosen("Speakers"));
    picked.endpoints[0].busy=true;
    picked.controller->openProjectFile(onDefault);picked.idle("failed open with a choice");
    checkText(picked.device(),"Speakers","chosen device after a failed open");
    check(picked.engine->serialiseDeviceState().contains("Speakers"),"the choice is lost");
    check(!picked.page->isModified(),"a failed open modified the project: "+picked.page->getStatus().toStdString());
}

// The same way back while the previous device is missing: the app waits for it again.
void abandonedWhileWaiting()
{
    ScopedFolder dir;
    const auto file=dir.path.getChildFile("speakers.sparcproject");
    { ProjectApp other(chosen("Speakers"));check(other.saved("p.sparcproject").copyFileTo(file),"copy"); }
    for(const bool choice:{false,true})
    {
        const std::string what=choice?"chosen device":"default device";
        ProjectApp app(choice?chosen("AirPods"):juce::String());
        const auto settings=app.engine->serialiseDeviceState();
        app.endpoints[0].present=false;app.type->changed();
        check(app.until([&]{return app.device().isEmpty()&&app.engine->getDeviceRecoveryStatus().contains("AirPods");}),"the lost device is named");
        const auto devices=juce::JSON::toString(app.engine->captureAudioDeviceConfiguration());
        app.controller->openProjectFile(file);
        check(app.until([&]{return app.device()=="Speakers";}),what+": project device, "+app.page->getStatus().toStdString());
        app.page->cancelOperation();app.idle("cancel");
        checkText(app.engine->serialiseDeviceState(),settings,what+": choice");
        checkText(juce::JSON::toString(app.engine->captureAudioDeviceConfiguration()),devices,what+": project device");
        checkText(app.device(),{},what+": nothing else opens");
        app.endpoints[0].present=true;app.type->changed();app.engine->requestDeviceRecovery();
        check(app.until([&]{return app.device()=="AirPods";}),what+" does not come back");
        check(!app.page->isModified(),what+": the project is modified: "+app.page->getStatus().toStdString());
    }
}

// The same with six outputs, while the other project's device has two.
void abandonedOnWideDevice()
{
    ScopedFolder dir;
    const auto file=dir.path.getChildFile("speakers.sparcproject");
    { ProjectApp other(chosen("Speakers"));check(other.saved("p.sparcproject").copyFileTo(file),"copy"); }
    enum class Way { lostBefore,lostWhileOpening,backBeforeCancel,busyOnReturn,disconnected };
    for(const auto way:{Way::lostBefore,Way::lostWhileOpening,Way::backBeforeCancel,Way::busyOnReturn,Way::disconnected})
    for(const bool choice:{false,true})
    {
        const auto what="way "+std::to_string((int)way)+(choice?", chosen device":", default device");
        ProjectApp app(choice?chosen("AirPods").replace("\"11\"","\"111111\""):juce::String(),true,6);
        auto wanted=app.engine->getRoutingState();
        check(wanted.outputChannels.size()==6,what+": six outputs");
        for(size_t i=0;i<6;++i)
        {
            wanted.outputChannels[i].dsp.gainDb=-1.0-(double)i;
            wanted.outputChannels[i].source=OutputSourceSelect::programBusLeft;
        }
        juce::String error;check(app.engine->setRoutingState(wanted,error),what+": "+error.toStdString());
        app.spend(700);
        const auto lose=[&]{app.endpoints[0].present=false;app.type->changed();};
        if(way==Way::disconnected)check(app.engine->resetAudioDeviceConfiguration(error),what+": disconnect");
        const auto route=[](const juce::File& f){return juce::JSON::toString(json(readEntries(f).at("system.json"))["routing"]);};
        const auto stored=route(app.saved("own.sparcproject"));
        const auto live=[&]{return serialiseRoutingState(app.engine->getRoutingState());};
        const auto settings=app.engine->serialiseDeviceState(),routing=live();
        const auto devices=juce::JSON::toString(app.engine->captureAudioDeviceConfiguration());
        const auto same=[&](const char* when)
        {
            app.spend(700); // The document poll runs once.
            const auto at=what+", "+when;
            check(app.page->getStatus().contains(juce::String::fromUTF8("이전 프로젝트와 장치를 복원했습니다")),at+": "+app.page->getStatus().toStdString());
            checkText(live(),routing,at+": routing");
            checkText(app.engine->serialiseDeviceState(),settings,at+": choice");
            checkText(juce::JSON::toString(app.engine->captureAudioDeviceConfiguration()),devices,at+": project device");
            check(!app.page->isModified(),at+": the project is modified");
        };
        const auto cancelled=[&]
        {
            app.controller->openProjectFile(file);
            check(app.until([&]{return app.device()=="Speakers";}),what+": project device, "+app.page->getStatus().toStdString());
            if(way==Way::lostWhileOpening)lose();
            if(way==Way::backBeforeCancel)app.endpoints[0].present=true;
            if(way==Way::busyOnReturn)app.endpoints[0].busy=true;
            app.page->cancelOperation();app.idle("cancel");
            checkText(app.device(),way==Way::backBeforeCancel?"AirPods":"",what+": device after cancelling");
        };
        if(way==Way::lostBefore||way==Way::backBeforeCancel)
        {
            lose();
            check(app.until([&]{return app.device().isEmpty()&&app.engine->getDeviceRecoveryStatus().contains("AirPods");}),what+": lost");
            app.spend(700); // An open refuses to start in the moment in which the outputs change.
        }
        cancelled();same("after cancelling");
        checkText(route(app.saved("meanwhile.sparcproject")),stored,what+": file saved meanwhile");
        if(way==Way::disconnected)continue;
        cancelled(); // Again, from the state that the first way back left.
        app.endpoints[0].present=true;app.endpoints[0].busy=false;app.type->changed();app.engine->requestDeviceRecovery();
        check(app.until([&]{return app.device()=="AirPods"&&app.engine->isRoutingRestoreReady();}),what+" does not come back");
        same("after the device returned");
        checkText(route(app.saved("own.sparcproject")),stored,what+": file saved after the return");
        // A project that does open takes its own two outputs.
        app.opened(file,"finish the open");
        check(app.engine->getRoutingState().outputChannels.size()==2,what+": outputs of the opened project");
    }
}

static Suite suite("persistence",{
    {"timing-consistency",timingConsistency},{"queued-save-race",queuedSaveRace},{"chooser-save-race",chooserSaveRace},{"narrower-device",narrowerDevice},
    {"partial-project-rollback",partialProjectRollback},{"installed-edit",installedEdit},
    {"calibration-across-projects",calibrationAcrossProjects},{"stalled-open",stalledOpen},
    {"workspace-fields",workspaceFields},{"incomplete-range",incompleteRange},{"rejected-archive",rejectedArchive},{"missing-files",missingFiles},{"revisions",revisions},
    {"legacy",legacy},{"sweep",sweep},{"invalid-band",invalidBand},{"wide",wide},
#if JUCE_MAC
    {"racing-file",racingFile},
#endif
    {"cleanup",cleanup},{"metadata",metadata},{"wording",wording},{"blocked-close",blockedClose},
    {"deviceless-project",devicelessProject},{"default-lost",defaultLost},{"abandoned-open",abandonedOpen},{"abandoned-while-waiting",abandonedWhileWaiting},
    {"abandoned-on-wide-device",abandonedOnWideDevice}
});
}

