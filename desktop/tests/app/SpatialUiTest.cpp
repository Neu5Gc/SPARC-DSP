// SPDX-License-Identifier: AGPL-3.0-only
#include "AppTest.h"
#include "Ui/Spatial/SpatialRendererComponent.h"
#include "Ui/Spatial/SpatializerComponent.h"
#include "Ui/Spatial/SpatialSession.h"
#include "Ui/Spatial/SceneInputEditor.h"
#include "Ui/Spatial/SpatialPostEqComponent.h"
#include "Ui/Spatial/SpatialMessageText.h"
#include "Ui/Spatial/SpatialPreparationAnalysisComponent.h"
#include "Ui/Spatial/SpatialImpulseImportComponent.h"
#include "Spatialization/SpatialImpulseImport.h"
#include "Ui/Spatial/ListeningControls.h"
#include "Ui/Spatial/ListeningShortcuts.h"
#include "Ui/Spatial/RendererPackageRequest.h"
#include "Ui/Spatial/RendererRoutingSync.h"
#include "Audio/Engine/AudioEngine.h"
#include "Persistence/AppStateStore.h"
#include "Persistence/SystemPresetSerializer.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <limits>
#include <memory>
#include <utility>
#include <vector>

#if JUCE_MAC
 #include <CoreFoundation/CFRunLoop.h>
#elif JUCE_WINDOWS
 #ifndef NOMINMAX
  #define NOMINMAX
 #endif
 #include <windows.h>
#endif

using namespace sparc::test;
namespace xtc
{
struct SpatialPostEqUiTestAccess{static juce::Label& status(SpatialPostEqComponent& e){return e.status;}};
}
namespace xtc::spatial
{
struct UnifiedSceneTestAccess
{
    static auto& scene(SpatialRendererComponent& r){return *r.sceneEditor;}
    static void bass(SceneInputEditor& e){e.bass[0].setValue(111,juce::sendNotificationSync);}
    static void add(SceneInputEditor& e){e.add.onClick();}
    static void selectNode(SceneInputEditor& e,int i)
    {
        auto p=e.canvas.nodes.at((size_t)i);
        e.canvas.mouseDown({juce::Desktop::getInstance().getMainMouseSource(),p,juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier),
            0,0,0,0,0,&e.canvas,&e.canvas,juce::Time::getCurrentTime(),p,juce::Time::getCurrentTime(),1,false});
        check(e.selected==i,"Mouse selected "+std::to_string(e.selected)+" instead of "+std::to_string(i));
    }
    static void drag(SpatialRendererComponent& r)
    {
        auto& e=scene(r);
        e.values[0].setValue(90,juce::sendNotificationSync);
        selectNode(e,1);e.canvas.dragTo(e.canvas.centre+juce::Point<float>(e.canvas.radius,0));
        r.refreshFromConfiguration();
        check(e.dragging,"Second drag interrupted");
        checkNear(e.draft().sources[1].pose.azimuth,-90,.0001,"Right azimuth");
        auto p=e.canvas.centre+juce::Point<float>(e.canvas.radius,e.canvas.radius);
        e.canvas.dragTo(p);
        e.canvas.mouseUp({juce::Desktop::getInstance().getMainMouseSource(),p,{},0,0,0,0,0,&e.canvas,&e.canvas,
                          juce::Time::getCurrentTime(),p,juce::Time::getCurrentTime(),1,true});
        checkNear(r.configuration.scene.sources.at(1).pose.azimuth,-135,.0001,"Released azimuth");
    }
    static void reject(SpatialRendererComponent& r)
    {
        r.readPreparationStatus=[]{return juce::String("old RMS");};
        r.validateBrirPreparation=[](const auto&,juce::String& error){error="New preparation needed";return false;};
        bool staged=false;r.onBrirPreparationDraft=[&](const auto&){staged=true;};
        r.requestApply();
        check(staged&&r.getStatusText()=="New preparation needed","Ordinary draft failure hidden: "+r.getStatusText().toStdString());
    }
    static void candidate(SpatialRendererComponent& r)
    {
        auto next=r.configuration;next.continuousBrir=false;
        r.modelledField.getToggleStateValue()=true;
        bool staged=false;
        r.validateBrirPreparation=[](const auto&,juce::String&){return false;};
        r.onBrirPreparationDraft=[&](const auto&){staged=true;};
        r.validatePlaybackConfiguration=[](const auto&,juce::String& error){error="output unavailable";return false;};
        bool marked=false;r.onApplyPreset=[&](const auto& c){marked=RendererPackageRequest::covers(c);r.configuration=c;r.refreshFromConfiguration();};
        check(!r.submitPlaybackConfiguration(next,nullptr,true)&&!staged&&r.configuration.continuousBrir,"Rejected package leaked into draft");
        r.validatePlaybackConfiguration={};
        check(r.submitPlaybackConfiguration(next,nullptr,true)&&!r.modelledField.getToggleState(),"Package model switch stale");
        check(marked&&!RendererPackageRequest::covers(next),"Package not marked for the session");
        r.submitPlaybackConfiguration(next,nullptr,true);r.validateBrirPreparation={};
        r.submitPlaybackConfiguration(next);check(!marked,"Ordinary edit marked as a package");
    }
    static void button(SpatialRendererComponent& r)
    {
        r.readBrirSourceArmed=[]{return true;};r.resized();
        check(r.applyButton.isVisible()&&!r.applyButton.getBounds().isEmpty(),"No explicit Apply");
    }
    static void importer(SpatialRendererComponent& r)
    {
        r.setWorkspaceSurface(SpatialRendererComponent::WorkspaceSurface::headphoneBrirPreparation);
        juce::Component::SafePointer<juce::Component> former(r.responseImporter.get());
        check(former!=nullptr,"Open importer");
        r.setEnabled(false);r.setEnabled(true);
        check(former==nullptr,"Previous project importer retained");
        check(r.prepareBrirButton.getButtonText().contains(juce::String::fromUTF8("준비")),"Preparation is labelled apply");
    }
    static bool request(SpatialRendererComponent& r,juce::String& error){return r.requestApply(error);}
    static juce::String details(SpatialRendererComponent& r){return r.details.getText();}
    static void highDecay(SpatialRendererComponent& r){r.parameters[7].setValue(.2,juce::dontSendNotification);r.parameters[8].setValue(.9,juce::dontSendNotification);}
    static void early(SpatialRendererComponent& r,double db){r.parameters[1].setValue(db,juce::dontSendNotification);}
    static void xtc(SpatialRendererComponent& r){r.speakerXtc.setToggleState(true,juce::dontSendNotification);}
};
}
namespace
{
using namespace xtc;
using namespace xtc::spatial;
using Access=UnifiedSceneTestAccess;
SpatialConfiguration config()
{
    SpatialConfiguration c;c.enabled=c.projectWorkflow=c.rawBrirPlayback=c.roleManagedOutputs=c.fixedRmsGain=true;
    c.rendererMode=RendererMode::spatial;c.upmixMode=UpmixMode::routingOnly;c.inputCount=8;
    c.sharedModel=c.speakerXtcEnabled=false;c.destination=RenderDestination::headphones;
    c.virtualLayout=c.listeningLayout=LayoutKind::stereo;c.field.enabled=true;c.field.mode=0;
    c.matrix={{0,"FL",1},{1,"FR",1}};return c;
}
struct Layout
{
    SpatialConfiguration c=config();
    SpatialRendererComponent r{c};
    Layout(){r.usesHardwareInput=[]{return true;};r.setWorkbenchMode(true);r.setSize(1400,960);r.refreshFromConfiguration();}
};
juce::Button& button(juce::Component& c,const char* id)
{
    auto* b=dynamic_cast<juce::Button*>(c.findChildWithID(id));
    if(!b)throw Failure(id);
    return *b;
}
void pcm()
{
    Layout l;l.r.usesHardwareInput=[]{return false;};
    l.r.readWindowsInput=[](auto& s){s.virtualAvrInput=false;};
    l.r.refreshFromConfiguration();
    check(Access::scene(l.r).isSceneEditable(),"Loopback PCM locked");
    l.r.readWindowsInput=[](auto& s){s.virtualAvrInput=true;};
    l.r.refreshFromConfiguration();
    check(!Access::scene(l.r).isSceneEditable(),"Receiver must stay locked");
}
void retainedSupport()
{
    Layout l;l.c.brirPlaybackTaps=131072;l.c.field.taps=32768;l.c.field.mode=0;
    l.c.virtualBrirs.push_back({"FL","/test/FL.wav"});l.r.refreshFromConfiguration();
    int taps=0;l.r.onApplyPreset=[&](const auto& c){taps=c.brirPlaybackTaps;};
    l.r.requestApply();
    checkNear(taps,131072,0,"Prepared measured length after untouched layout apply");
    l.c.brirPlaybackTaps=8192;l.r.refreshFromConfiguration();l.r.requestApply();
    checkNear(taps,8192,0,"Short measured limit remains short");
}
void bass()
{
    Layout l;Access::bass(Access::scene(l.r));
    ui::RendererRoutingSync sync;sync.synchronise(l.c,{},2);
    juce::String why;
    check(l.c.scene.crossoverHz==111&&validateScene(l.c.scene,2,why)&&l.c.scene.sources.empty(),"Bass froze implicit layout");
}
juce::Component* find(juce::Component&,const char*);
void decay()
{
    auto c=config();c.headphoneRoom.useSpeakerGenerator=true;c.headphoneRoom.mode=1;
    c.stereoListening=c.stereoXtc=true;c.field.enabled=false;
    SpatializerComponent editor(c);auto popup=editor.createHeadphoneRoomEditor();
    // Same order as prepareProcessedBrirSource: alignment and bass, decay, then one of the two MIMO stages.
    const auto order=dynamic_cast<juce::Label*>(find(*popup,"spatial.etc.explanation"))->getText();int last=-1;
    for(const char* stage:{"직접음 정렬","저역 교체","감쇠","MIMO"})
    {
        const int at=order.indexOf(juce::String::fromUTF8(stage));
        check(at>last,std::string("Decay explanation, place of ")+stage+": "+order.toStdString());last=at;
    }
    check(!order.contains(juce::String::fromUTF8("소스 보정")),"Ambiguous stage name: "+order.toStdString());
    for(const bool replaced:{false,true})
    {
        juce::String raw;appendDecayOrderReport({},replaced,raw);const auto shown=spatialReportText(raw);
        check(!shown.contains(juce::String::fromUTF8("소스 EQ"))&&shown.contains(juce::String::fromUTF8("처리 순서"))&&!shown.contains("->"),"Report names a retired stage: "+shown.toStdString());
    }
    button(*popup,"spatial.etc.accept").onClick();
    checkNear(c.headphoneRoom.mode,1,0,"Retain virtual XTC");
    c.stereoListening=c.stereoXtc=false;c.field.enabled=true;
    auto field=editor.createHeadphoneRoomEditor();
    button(*field,"spatial.etc.accept").onClick();
    checkNear(c.headphoneRoom.mode,1,0,"Retain multichannel XTC");
}
void yaw()
{
    auto c=config();c.measuredYawPoses.resize(2);
    SpatializerComponent editor(c);auto popup=editor.createBrirPreparationEditor();
    auto& align=button(*popup,"spatial.preparation.align");
    check(!align.isEnabled()&&!align.getToggleState()&&c.brirPreparation.alignDirectSound,"Yaw alignment still selectable");
    button(*popup,"spatial.preparation.bass").setToggleState(true,juce::sendNotificationSync);
    button(*popup,"spatial.preparation.accept").onClick();
    check(c.brirPreparation.bassEnabled&&c.brirPreparation.alignDirectSound,"Another preparation edit dropped the stored alignment preference");
    c.brirPreparation.bassEnabled=false;c.measuredYawPoses.clear();auto single=editor.createBrirPreparationEditor();
    auto& enabled=button(*single,"spatial.preparation.align");
    check(enabled.isEnabled()&&enabled.getToggleState(),"Single-take alignment preference lost");
}
juce::Component* find(juce::Component& c,const char* id)
{
    if(c.getComponentID()==id)return &c;
    for(auto* child:c.getChildren())if(auto* found=find(*child,id))return found;
    return nullptr;
}
void eq()
{
    SpatialPostEqComponent e({},true,{});
    const auto button=[&](const char* id){return dynamic_cast<juce::Button*>(find(e,id));};
    auto* b=button("postEq.impulse");check(b&&b->getTooltip().contains("REW")&&b->getTooltip().contains("frequencyHz,leftDb,rightDb"),"Missing REW policy");
    auto* frontal=button("postEq.frontalImport");
    check(frontal&&frontal->isVisible(),"External frontal pair can no longer be imported");
    auto* target=button("postEq.target");check(target&&target->getTooltip().contains("FRD"),"FRD guidance");
}
void room()
{
    Layout l;auto* view=find(l.r,"renderer.responseDirections.readOnly");
    check(view!=nullptr,"Room view");view->setSize(640,480);
    juce::Image before;
    const auto changed=[&]
    {
        auto now=view->createComponentSnapshot(view->getLocalBounds());int count=0;
        if(before.isValid())for(int y=0;y<now.getHeight();++y)for(int x=0;x<now.getWidth();++x)count+=before.getPixelAt(x,y)!=now.getPixelAt(x,y);
        before=now;return count;
    };
    changed();l.r.refreshFromConfiguration();view->setSize(640,480);
    checkNear(changed(),0,0,"Unchanged layout");
    l.c.scene.sources=pcmScene(8,false);l.c.scene.sources.front().pose.azimuth=90;
    l.r.refreshFromConfiguration();view->setSize(640,480);
    check(changed()>0,"Moved FL is not drawn");
    l.c.scene.sources.clear();l.c.inputCount=2;l.r.refreshFromConfiguration();view->setSize(640,480);
    check(changed()>0,"Input count is not drawn");
}
void dormantGain()
{
    for(const bool fixed:{true,false})
    {
        Layout l;l.c.fixedRmsGain=fixed;l.c.spatialGainTrimDb=2.25;l.r.refreshFromConfiguration();
        SpatialConfiguration sent;l.r.onApplyPreset=[&](const auto& c){sent=c;};
        l.r.requestApply();
        check(sent.fixedRmsGain,"Fixed RMS policy");
        checkNear(sent.spatialGainTrimDb,fixed?2.25:0,0,fixed?"Opened project trim":"Trim of the older policy");
    }
}
// Sliders round to their steps. Applying a page nobody touched must not alter a stored value.
void untouchedValues()
{
    for(int variant=0;variant<5;++variant)
    {
        Layout l;auto& f=l.c.field;
        if(variant==1){f.directDb=-1.3;f.earlyDb=-7.04;f.lateDb=-12.6;f.latePredelayMs=17.3;f.rtLowSeconds=.61;f.lateWidth=.9;}
        if(variant==2){f.room=perceptualRoomPreset(2);f.room.size=1.07;f.room.audience=.33;f.room.absorption[1][2]=.29;f.room.wallSplayDegrees=33.7;}
        if(variant==3){l.c.rendererMode=RendererMode::direct;l.c.stereoListening=true;l.c.destination=RenderDestination::speakers;f.enabled=false;}
        if(variant==4){f.earlyLowpassHz=8000;f.earlyAllpass=.4;}
        const std::string what="Variant "+std::to_string(variant)+": ";
        l.r.refreshFromConfiguration();
        SpatialConfiguration sent;int count=0;l.r.onApplyPreset=[&](const auto& c){sent=c;++count;};
        const auto text=[](const SpatialConfiguration& c){return juce::JSON::toString(serialise(c)["perceptualField"],true).toStdString();};
        l.r.requestApply();check(count==1,what+"not applied");
        check(text(sent)==text(l.c),what+"the field changed by itself:\n"+text(l.c)+"\n"+text(sent));
        Access::early(l.r,-5.5);l.r.requestApply();
        check(count==2,what+"edit not applied");checkNear(sent.field.earlyDb,-5.5,1e-9,what+"moved slider");
        checkNear(sent.field.lateDb,l.c.field.lateDb,0,what+"its neighbour");
        checkNear(sent.field.earlyLowpassHz,f.earlyLowpassHz,0,what+"stored early low-pass");
        checkNear(sent.field.earlyAllpass,f.earlyAllpass,0,what+"stored early all-pass");
    }
}
void shortcut()
{
   #if !JUCE_WINDOWS
    ListeningControls controls;controls.read=[]{ListeningSelection s;s.windowsStatus="Windows";return s;};controls.refresh();
    for(auto* child:controls.getChildren())
    {
        auto* label=dynamic_cast<juce::Label*>(child);auto* button=dynamic_cast<juce::Button*>(child);
        const auto text=label?label->getText():button?button->getButtonText():juce::String();
        check(!child->isVisible()||!text.contains("Windows"),"Visible Windows control");
    }
   #endif
    ui::ListeningShortcuts s;s.refresh({},true);
    check(!button(s,"listening.quick.0").getTooltip().contains("Windows"),"Windows-only hint");
}
void latency()
{
    ScopedFolder dir;auto c=config();c.brirPreparation.alignDirectSound=false;c.filterLatency.mode=0;
    auto file=dir.path.getChildFile("pair.wav");
    std::unique_ptr<juce::OutputStream> stream=file.createOutputStream();
    juce::WavAudioFormat format;
    auto writer=format.createWriterFor(stream,juce::AudioFormatWriterOptions{}.withSampleRate(48000).withNumChannels(2).withBitsPerSample(32));
    juce::AudioBuffer<float> b(2,4096);b.clear();b.setSample(0,480,.75f);b.setSample(1,492,.5f);
    check(writer&&writer->writeFromAudioSampleBuffer(b,0,4096),"Write pair");writer.reset();
    for(auto id:{"FL","FR"})c.virtualBrirs.push_back({id,file.getFullPathName()});
    auto data=analyseSpatialPreparation(c);check(bool(data),data.error.toStdString());
    checkNear(data.sourcePreparationDelayMs,10,1e-6,"Prepared origin in ms");
    c.filterLatency.mode=2;data=analyseSpatialPreparation(c);
    check(bool(data)&&data.suggestedBrirTrimSamples==240,"Automatic prefix");
    checkNear(data.sourcePreparationDelayMs,5,1e-6,"Trimmed origin in ms");
}
struct Session
{
    ScopedFolder folder;juce::ApplicationProperties props;
    std::unique_ptr<AudioEngine> engine=std::make_unique<AudioEngine>();
    std::unique_ptr<AppStateStore> store;
    std::unique_ptr<SpatialSession> session;
    Session()
    {
        juce::PropertiesFile::Options opts;opts.applicationName="spatial-ui";opts.filenameSuffix="settings";
        opts.osxLibrarySubFolder="Application Support";opts.doNotSave=true;props.setStorageParameters(opts);
        store=std::make_unique<AppStateStore>(props,folder.path);store->beginProjectSession();
        session=std::make_unique<SpatialSession>(*store,*engine);
    }
};
void resetScene()
{
    Layout l;auto& e=Access::scene(l.r);
    button(e,"scene.remove").onClick();
    check(l.c.scene.sources.size()==7,"Explicit deletion");
    button(e,"scene.reset").onClick();
    check(l.c.scene.sources.empty()&&e.draft().sources.front().id=="FL","Restore default BED");
}
void completion()
{
    Session test;int calls=0;
    test.session->prepareProjectGraph({},config(),[&](bool,juce::String){++calls;});
    test.session->cancelProjectPreparation();
    checkNear(calls,1,0,"Project completion count");
}
void apply(SpatialSession& session,const SpatialConfiguration& next)
{const RendererPackageRequest scope(next);session.editRendererControls(next);}
void package()
{
    Session test;auto& draft=test.session->configuration();draft=config();draft.continuousBrir=true;
    RendererPreset preset;preset.taps=8192;
    for(auto id:{"FL","FR"})
    {
        BrirAssignment a;a.channelId=id;a.stereoFile=test.folder.path.getChildFile("missing.wav").getFullPathName();
        a.stereoSha256=juce::String::repeatedString("0",64);preset.responses.push_back(a);
    }
    SpatialConfiguration next;juce::String error;
    check(configureRendererPreset(draft,preset,RendererInput::existing,"",false,next,error),error.toStdString());
    const auto old=juce::JSON::toString(serialise(draft));
    apply(*test.session,next);
    check(old==juce::JSON::toString(serialise(draft))&&!test.engine->getSpatialGraph(),"Rejected package changed draft");
    draft.virtualBrirs=next.virtualBrirs;
    const auto sameFiles=juce::JSON::toString(serialise(draft));
    apply(*test.session,next);
    check(sameFiles==juce::JSON::toString(serialise(draft)),"Reapplying package changed draft on rejection");
    // The same settings without a package request are an ordinary edit of the draft.
    test.session->editRendererControls(next);
    check(!draft.continuousBrir&&!test.session->getPreparationStatus().detail.contains(juce::String::fromUTF8("프리셋")),"Model switch taken for a package");
}
// An endpoint without hardware, registered before the engine starts so that JUCE never
// creates its own driver types.
struct Endpoint final:juce::AudioIODevice
{
    Endpoint():AudioIODevice("Pair","SpatialFake"){current=this;}
    ~Endpoint() override{close();if(current==this)current=nullptr;}
    juce::StringArray getOutputChannelNames() override{return {"1","2"};}
    juce::StringArray getInputChannelNames() override{return {"1","2"};}
    juce::Array<double> getAvailableSampleRates() override{return {48000.0};}
    juce::Array<int> getAvailableBufferSizes() override{return {512};}
    int getDefaultBufferSize() override{return 512;}
    juce::String open(const juce::BigInteger& in,const juce::BigInteger& out,double,int) override
    {ins=in;outs=out;ins.setRange(2,512,false);outs.setRange(2,512,false);opened=true;return {};}
    void close() override{stop();opened=false;}
    bool isOpen() override{return opened;}
    void start(juce::AudioIODeviceCallback* next) override{if(next)next->audioDeviceAboutToStart(this);callback=next;}
    void stop() override{if(auto* old=std::exchange(callback,nullptr))old->audioDeviceStopped();}
    bool isPlaying() override{return callback!=nullptr;}
    juce::String getLastError() override{return {};}
    int getCurrentBufferSizeSamples() override{return 512;}
    double getCurrentSampleRate() override{return 48000.0;}
    int getCurrentBitDepth() override{return 32;}
    juce::BigInteger getActiveOutputChannels() const override{return outs;}
    juce::BigInteger getActiveInputChannels() const override{return ins;}
    int getOutputLatencyInSamples() override{return 0;}
    int getInputLatencyInSamples() override{return 0;}
    inline static Endpoint* current=nullptr;
    bool opened=false;juce::BigInteger ins,outs;juce::AudioIODeviceCallback* callback=nullptr;
};
struct Endpoints final:juce::AudioIODeviceType
{
    Endpoints():AudioIODeviceType("SpatialFake"){}
    void scanForDevices() override{}
    juce::StringArray getDeviceNames(bool) const override{return {"Pair"};}
    int getDefaultDeviceIndex(bool) const override{return 0;}
    int getIndexOfDevice(juce::AudioIODevice* d,bool) const override{return d?0:-1;}
    bool hasSeparateInputsAndOutputs() const override{return false;}
    juce::AudioIODevice* createDevice(const juce::String&,const juce::String&) override{return new Endpoint;}
};
struct Playback
{
    std::array<std::vector<float>,2> in,out{std::vector<float>(512),std::vector<float>(512)};
    Session test;SpatialSession& session=*test.session;SpatialConfiguration& draft=session.configuration();
    Playback()
    {
        auto& engine=*test.engine;juce::String error;
        engine.getDeviceManager().addAudioDeviceType(std::make_unique<Endpoints>());
        check(engine.initialise(error,{},{},0),"Engine: "+error.toStdString());
        check(Endpoint::current!=nullptr,"The test endpoint did not open");
        wait([&]{return engine.isRoutingRestoreReady()&&engine.getRoutingState().outputChannels.size()==2;},"Routing");
        auto routing=engine.getRoutingState();
        for(int i=0;i<2;++i)
        {
            auto& o=routing.outputChannels[(size_t)i];o.role=OutputRole::headphone;o.speakerPosition=i?"HPR":"HPL";
            o.source=i?OutputSourceSelect::programBusRight:OutputSourceSelect::programBusLeft;
        }
        check(engine.setRoutingState(routing,error),"Headphones: "+error.toStdString());
        draft=config();draft.inputCount=2;
    }
    void block(float level=0)
    {
        in[0].assign(512,0.f);in[1]=in[0];in[0][0]=level;
        const float* ins[2]{in[0].data(),in[1].data()};float* outs[2]{out[0].data(),out[1].data()};
        if(auto* d=Endpoint::current;d&&d->callback)d->callback->audioDeviceIOCallbackWithContext(ins,2,outs,2,512,{});
    }
    void step()
    {
        block();
       #if JUCE_MAC
        CFRunLoopRunInMode(kCFRunLoopDefaultMode,.002,true);
       #elif JUCE_WINDOWS
        MSG message;while(PeekMessage(&message,nullptr,0,0,PM_REMOVE)){TranslateMessage(&message);DispatchMessage(&message);}
        juce::Thread::sleep(1);
       #endif
    }
    template <typename Done> void wait(Done done,const std::string& what)
    {
        const auto end=juce::Time::getMillisecondCounterHiRes()+60000;
        while(!done()){check(juce::Time::getMillisecondCounterHiRes()<end,what+": "+session.getPreparationStatus().detail.toStdString());step();}
    }
    void settle(const std::string& what)
    {wait([&]{return !session.getPreparationStatus().preparing&&!test.engine->isSpatialModeTransitionActive();},what);}
    std::vector<float> impulse()
    {
        for(int i=0;i<40;++i)step();
        std::vector<float> result;
        for(int i=0;i<20;++i){block(i==0?.25f:0.f);for(const auto& c:out)result.insert(result.end(),c.begin(),c.end());}
        return result;
    }
    juce::File pair(const char* name,int delay)
    {
        const auto file=test.folder.path.getChildFile(name);std::unique_ptr<juce::OutputStream> stream=file.createOutputStream();
        juce::WavAudioFormat format;auto writer=format.createWriterFor(stream,juce::AudioFormatWriterOptions{}.withSampleRate(48000).withNumChannels(2).withBitsPerSample(32));
        juce::AudioBuffer<float> b(2,4096);b.clear();b.setSample(0,delay,.75f);b.setSample(1,delay+12,.5f);
        check(writer&&writer->writeFromAudioSampleBuffer(b,0,4096),"Write pair");return file;
    }
    SpatialConfiguration package(const juce::File& file,const juce::String& hash)
    {
        RendererPreset preset;preset.taps=4096;
        for(auto id:{"FL","FR"}){BrirAssignment a;a.channelId=id;a.stereoFile=file.getFullPathName();a.stereoSha256=hash;preset.responses.push_back(a);}
        SpatialConfiguration next;juce::String error;
        check(configureRendererPreset(draft,preset,RendererInput::existing,"",false,next,error),error.toStdString());
        return next;
    }
    juce::String state(){return juce::JSON::toString(serialise(draft));}
};
void frdMagnitude()
{
    ScopedFolder dir;
    const auto profile=dir.path.getChildFile("flat.csv"),curve=dir.path.getChildFile("target.frd");
    check(profile.replaceWithText("20,0\n20000,0\n"),"Write flat measurement");
    SpatialPostEqSettings s;s.enabled=s.headphone.enabled=true;
    s.headphone.impulseFile=profile.getFullPathName();
    s.headphone.targetCurveFile=curve.getFullPathName();
    const auto design=[&](const char* rows)
    {
        check(curve.replaceWithText(rows),"Write target");
        return designSpatialPostEq(s,true);
    };
    for(const auto* rows:{"20,,90\n20000,,90\n","20, \t ,0\n20000, ,0\n","20,0,\n20000,0,\n"})
        check(!design(rows),"An empty FRD field was collapsed");
    for(const auto* rows:{"20, 0, 90\n20000,0,-90\n","20  \t0 90\n20000 0 -90\n"})
    {
        const auto result=design(rows);
        check(bool(result),result.error.toStdString());
        checkNear(result.targetDb[0].at(0),0,0,"FRD phase became magnitude");
    }
}
void manifestName()
{
    Playback p;ImpulseBatchOptions options;
    options.brirFile=p.pair("take.wav",480);options.preferSweepMetadata=true;options.channelOrder="FL";
    const auto sidecar=options.brirFile.getSiblingFile("layout-response.json");
    const auto review=[&](const juce::String& name)
    {
        const juce::String json=R"({"format":"SPARC-layout-response-v1","purpose":"room-response",
            "wavFile":"take.wav","wavChannels":2,"wavSamples":4096,"sampleRate":48000,"channels":[
            {"directionId":"FL","wavChannel":2,"isLfe":false,"receiver":"leftEar"},
            {"directionId":"FL","wavChannel":1,"isLfe":false,"receiver":"rightEar"}]})";
        check(sidecar.replaceWithText(json.replace("take.wav",name)),"Write channel table");
        return reviewImpulseBatch(options);
    };
    const auto verify=[&](const char* name,int left)
    {
        const auto result=review(name);
        check(result&&result.assignments.size()==1,result.error.toStdString());
        checkNear(result.assignments[0].leftChannel,left,0,name);
        checkNear(result.assignments[0].rightChannel,1-left,0,name);
    };
    verify("take.wav",1);
    verify("other.wav",0);
    // Only take.wav has been created in this private folder. Probe the
    // directory itself before creating a second file with identical dimensions.
    if(options.brirFile.getSiblingFile("TAKE.WAV").existsAsFile())
        verify("TAKE.WAV",1);
    else
    {
        verify("TAKE.WAV",0);
        const auto upper=p.pair("TAKE.WAV",900);
        verify("take.wav",1);
        verify("TAKE.WAV",0);
        options.brirFile=upper;
        verify("TAKE.WAV",1);
        verify("take.wav",0);
        options.useSweepMetadata=true;
        check(!review("take.wav"),"Explicit mapping accepted a distinct case-only sibling");
    }
    options.useSweepMetadata=true;
    check(!review("other.wav"),"Explicit mapping accepted another WAV");
}
void packagePlayback()
{
    Playback p;const auto first=p.pair("first.wav",480),second=p.pair("second.wav",900);
    const auto hash=[](const juce::File& f){return juce::SHA256(f).toHexString();};
    apply(p.session,p.package(first,hash(first)));
    check(p.draft.virtualBrirs.empty(),"Package reached the draft before it was installed");
    p.settle("First package");
    const auto graph=p.test.engine->getAcceptedSpatialState().graph;
    check(graph&&p.draft.virtualBrirs.size()==2&&p.session.getBrirSourcePreparationStatus().ready,"Package not installed");
    const auto draft=p.state();std::vector<float> heard;
    p.wait([&]{heard=p.impulse();return *std::max_element(heard.begin(),heard.end())>.001f;},"Installed package is silent");
    p.wait([&]{const auto again=p.impulse();return std::exchange(heard,again)==again;},"Playback level does not settle");

    apply(p.session,p.package(second,juce::String::repeatedString("0",64)));p.settle("Rejected package");
    check(p.session.getPreparationStatus().detail.contains(juce::String::fromUTF8("기존 재생을 유지합니다")),"Rejection text: "+p.session.getPreparationStatus().detail.toStdString());
    check(p.test.engine->getAcceptedSpatialState().graph==graph&&p.state()==draft&&p.session.getBrirSourcePreparationStatus().ready
        &&!p.session.getPreparationStatus().unappliedSettings,"Rejected package changed playback, draft or source");
    check(p.impulse()==heard,"Rejected package changed the sound");

    // Opening a project while a package or a source is still being prepared.
    apply(p.session,p.package(second,hash(second)));p.session.setProjectLoading(true);
    for(int i=0;i<600;++i)p.step();
    check(p.test.engine->getAcceptedSpatialState().graph==graph&&p.state()==draft,"Package finished after the project switch");
    check(!p.session.getPreparationStatus().unappliedSettings,"Cancelled package reported as an unapplied draft");
    p.session.setProjectLoading(false);p.session.prepareBrirSource();
    const auto revision=p.session.preparedBrirRevision();p.session.setProjectLoading(true);
    for(int i=0;i<600;++i)p.step();
    check(!p.session.getBrirSourcePreparationStatus().ready&&p.session.preparedBrirRevision()==revision,"Source finished after the project switch");
    check(p.impulse()==heard,"Project switch changed the sound early");

    p.session.setProjectLoading(false);p.draft.virtualBrirs.clear();
    apply(p.session,p.package(second,hash(second)));p.settle("Second package");
    check(p.test.engine->getAcceptedSpatialState().graph!=graph&&p.impulse()!=heard,"Valid replacement was not installed");
}
// A saved head-turn project may still store alignment as on.
void yawPlayback()
{
    Playback p;p.draft.filterLatency.mode=0;p.draft.brirPreparation.alignDirectSound=true;
    for(int angle:{0,20})
    {
        const auto file=p.test.folder.path.getChildFile(juce::String(angle)+".wav");
        {
            std::unique_ptr<juce::OutputStream> stream=file.createOutputStream();juce::WavAudioFormat format;
            auto writer=format.createWriterFor(stream,juce::AudioFormatWriterOptions{}.withSampleRate(48000).withNumChannels(4).withBitsPerSample(32));
            juce::AudioBuffer<float> b(4,4096);b.clear();const int at=480+angle;
            b.setSample(0,at,.75f);b.setSample(1,at+12-angle/2,.4f);b.setSample(3,at,.75f);b.setSample(2,at+12+angle/2,.4f);
            check(writer&&writer->writeFromAudioSampleBuffer(b,0,4096),"Write take");
        }
        MeasuredYawPose pose;pose.yawDegrees=pose.targetYawDegrees=angle;
        for(int i=0;i<2;++i)
        {
            BrirAssignment a;a.channelId=i?"FR":"FL";a.stereoFile=file.getFullPathName();a.stereoSha256=juce::SHA256(file).toHexString();
            a.leftChannel=2*i;a.rightChannel=2*i+1;a.hasMeasuredDirection=true;a.azimuthDegrees=i?-30:30;a.distanceMetres=2;pose.assignments.push_back(a);
        }
        if(!angle)p.draft.virtualBrirs=pose.assignments;
        p.draft.measuredYawPoses.push_back(pose);
    }
    const auto source=[&]
    {
        p.session.editedBrirSource();p.session.prepareBrirSource();
        p.wait([&]{return !p.session.getBrirSourcePreparationStatus().preparing;},"Source");
        const auto s=p.session.getBrirSourcePreparationStatus();check(s.ready,"Source: "+s.detail.toStdString());
        const auto next=p.draft;p.session.editRendererControls(next);p.settle("Apply");
        return p.test.engine->getAcceptedSpatialState().graph;
    };
    const auto turned=source();
    check(turned&&turned->design().measuredYaw,"Head-turn project does not play: "+p.session.getPreparationStatus().detail.toStdString());
    check(p.draft.brirPreparation.alignDirectSound&&!turned->design().report.contains("Direct alignment ON"),"Head-turn set aligned");
    // Late reverb plays longer than the takes. Only the installed line can say how long.
    const auto responseLength=[](const juce::String& shown){return shown.fromFirstOccurrenceOf(juce::String::fromUTF8(" · 응답 길이 "),false,false).getDoubleValue();};
    p.draft.field.mode=3;const auto late=source();p.draft.field.mode=0;
    const auto takes=p.session.getBrirSourcePreparationStatus().detail,playing=p.session.getPreparationStatus().detail;
    const auto lateLength=(double)late->design().measuredYaw->bank.responses.front().ears[0].size()/48;
    checkNear(playing.fromFirstOccurrenceOf(juce::String::fromUTF8(" · 재생 길이 "),false,false).getDoubleValue(),lateLength,1,"Installed length with late reverb: "+playing.toStdString());
    check(lateLength>200&&responseLength(takes)<100&&responseLength(takes)>50&&!takes.contains(juce::String::fromUTF8("재생 길이")),"Prepared line with late reverb: "+takes.toStdString());
    // Bass replacement lengthens the takes. The prepared length knows only the front take, within a millisecond.
    p.draft.brirPreparation.bassEnabled=true;const auto bass=source();
    const auto length=[](const juce::String& shown){return shown.fromFirstOccurrenceOf(juce::String::fromUTF8(" · 재생 길이 "),false,false).getDoubleValue();};
    const auto prepared=p.session.getBrirSourcePreparationStatus().detail,installed=p.session.getPreparationStatus().detail;
    const auto played=(double)bass->design().measuredYaw->bank.responses.front().ears[0].size()/48;
    checkNear(length(installed),played,1,"Installed length with bass: "+installed.toStdString());
    checkNear(responseLength(prepared),played,1,"Prepared length with bass: "+prepared.toStdString());
    check(played>1000,"Bass replacement did not lengthen the takes");
    p.draft.brirPreparation.bassEnabled=false;
    p.draft.measuredYawPoses.clear();
    // The review of the same takes from a saved project.
    {
        const auto file=p.test.folder.path.getChildFile("yaw.sparcproject");persistence::SystemPresetSnapshot project;project.name="yaw";juce::String error;
        project.routing.inputChannels.resize(2);project.routing.outputChannels.resize(2);project.spatial=turned->design().configuration;
        check(persistence::SystemPresetSerializer::save(file,project,error),"Save takes: "+error.toStdString());
        for(const bool compact:{false,true})
        {
            SpatialImpulseImportComponent importer(LayoutKind::stereo,2,{},true);importer.setSize(900,900);importer.setCompactPresentation(compact);
            const auto field=[&](const char* id)->juce::TextEditor&{auto* e=dynamic_cast<juce::TextEditor*>(find(importer,id));check(e!=nullptr,id);return *e;};
            auto* kind=dynamic_cast<juce::ComboBox*>(find(importer,"impulseBatchSource"));auto* review=dynamic_cast<juce::Button*>(find(importer,"impulseBatchReview"));
            check(kind&&review,"Import controls");kind->setSelectedId(3,juce::sendNotificationSync);field("impulseBatchBrirFile").setText(file.getFullPathName(),false);
            review->onClick();auto& details=field("impulseBatchDetails");p.wait([&]{return details.getText().isNotEmpty();},"Review");
            const auto shown=details.getText();
            check(shown.contains(juce::String::fromUTF8("\n응답 길이 85.3 ms"))&&!shown.contains(juce::String::fromUTF8("재생 길이")),"Review: "+shown.toStdString());
            check(!details.getTooltip().contains(juce::String::fromUTF8("재생 길이")),"Review tip: "+details.getTooltip().toStdString());
            importer.showAttachError("ORIR-only import needs an existing BRIR for FL.");
            check(details.getText().contains(juce::String::fromUTF8("응답 길이 85.3 ms"))&&!details.getText().contains(juce::String::fromUTF8("재생 길이")),"Review after an error: "+details.getText().toStdString());
        }
    }
    const auto single=source();
    check(single&&single!=turned&&!single->design().measuredYaw&&single->design().report.contains("Direct alignment ON"),"Single take lost its alignment");
}
// A set that is too large for its stored limit is shortened, says so and plays.
template<bool cutPeak> void yawLength()
{
    const auto text=[](const char* s){return juce::String::fromUTF8(s);};
    Playback p;auto& c=p.draft;c.filterLatency.mode=0;c.brirPreparation.bassEnabled=false;c.inputCount=2;
    c.virtualLayout=c.listeningLayout=LayoutKind::surround51;c.brirPlaybackTaps=131072;
    for(int i=-6;i<=6;++i)
    {
        const auto file=p.test.folder.path.getChildFile("turn"+juce::String(i)+".wav");
        {
            std::unique_ptr<juce::OutputStream> stream=file.createOutputStream();juce::WavAudioFormat format;
            auto writer=format.createWriterFor(stream,juce::AudioFormatWriterOptions{}.withSampleRate(48000)
                .withChannelLayout(juce::AudioChannelSet::discreteChannels(10)).withBitsPerSample(32));
            juce::AudioBuffer<float> b(10,140000);b.clear();
            for(int ear=0;ear<10;++ear){b.setSample(ear,480+ear%2,.5f);for(int n=600;n<140000;n+=997)b.setSample(ear,n,.0005f*(float)(i+7));}
            if(i==-6)
            {
                // A stronger late reflection alone must not prevent shortening.
                b.setSample(1,100000,.8f);
                if(cutPeak)
                {
                    // L is the last retained sample, R the first discarded one.
                    // The quiet tail samples preceding R must not pass as a peak.
                    b.setSample(0,480,0);b.setSample(1,481,0);
                    b.setSample(0,65535,.5f);b.setSample(1,65536,.5f);
                }
            }
            check(writer&&writer->writeFromAudioSampleBuffer(b,0,140000),"Write take");
        }
        MeasuredYawPose pose;pose.yawDegrees=pose.targetYawDegrees=10*i;const auto hash=juce::SHA256(file).toHexString();int channel=0;
        for(const auto& d:makeLayout(LayoutKind::surround51).channels)if(!d.isLfe)
        {
            BrirAssignment a;a.channelId=d.id;a.stereoFile=file.getFullPathName();a.stereoSha256=hash;
            a.leftChannel=channel++;a.rightChannel=channel++;a.hasMeasuredDirection=true;a.azimuthDegrees=d.azimuthDegrees;
            a.elevationDegrees=d.elevationDegrees;a.distanceMetres=2;pose.assignments.push_back(a);
        }
        if(i==0)c.virtualBrirs=pose.assignments;
        c.measuredYawPoses.push_back(pose);
    }
    if(cutPeak)
    {
        const auto graph=designSpatialGraph(c,p.test.engine->getRoutingState());
        check(!graph&&graph.error.contains("FL R")&&graph.error.contains(text("직접음")),
              "Head-turn cutoff lost one ear or rejected the retained peak: "+graph.error.toStdString());
        return;
    }
    p.session.editedBrirSource();p.session.prepareBrirSource();
    p.wait([&]{return !p.session.getBrirSourcePreparationStatus().preparing;},"Source");
    auto s=p.session.getBrirSourcePreparationStatus();
    check(s.ready,"Source: "+s.detail.toStdString());
    const auto next=c;p.session.editRendererControls(next);p.settle("Apply");
    const auto graph=p.test.engine->getAcceptedSpatialState().graph;
    const auto detail=p.session.getPreparationStatus().detail;
    check(graph&&graph->design().measuredYaw,"Large head-turn set does not play: "+detail.toStdString());
    check(detail.contains(text("재생 길이 1365.3 ms")),"Applied length: "+detail.toStdString());
    s=p.session.getBrirSourcePreparationStatus();
    check(s.detail.upToFirstOccurrenceOf("\n",false,false).contains(text("응답 길이 1365.3 ms · 자세 13개와 방향 5개가 메모리 한도를 넘어 ")),"Prepared length: "+s.detail.toStdString());
    check(c.brirPlaybackTaps==131072&&!p.session.getPreparationStatus().unappliedSettings,"Stored limit changed");
    // One take of the same measurement keeps its full length and says nothing about it.
    c.measuredYawPoses.clear();p.session.editedBrirSource();p.session.prepareBrirSource();
    p.wait([&]{return !p.session.getBrirSourcePreparationStatus().preparing;},"Single source");
    s=p.session.getBrirSourcePreparationStatus();
    check(s.ready&&!s.detail.contains(text("응답 길이")),"Single take: "+s.detail.toStdString());
}
void sourceAdvice()
{
    const auto text=[](const char* s){return juce::String::fromUTF8(s);};
    const auto failure=[](Playback& p)
    {
        p.session.editedBrirSource();p.session.prepareBrirSource();
        p.wait([&]{return !p.session.getBrirSourcePreparationStatus().preparing;},"Source");
        const auto s=p.session.getBrirSourcePreparationStatus();check(s.failed,"Preparation accepted: "+s.detail.toStdString());
        return s.detail.upToFirstOccurrenceOf("\n",false,false);
    };
    const auto attach=[](Playback& p,const juce::File& file)
    {p.draft.virtualBrirs.clear();for(auto id:{"FL","FR"})p.draft.virtualBrirs.push_back({id,file.getFullPathName()});};
    Playback p;auto& c=p.draft;
    c.filterLatency.mode=0;c.brirPreparation.alignDirectSound=false;c.brirPreparation.bassEnabled=true;
    attach(p,p.pair("tight.wav",0));
    auto said=failure(p);
    check(said.contains(text("저역"))&&!said.contains(text("제거량"))&&!said.contains(text("정렬")),"Advice without a trim: "+said.toStdString());
    c.brirPreparation.bassEnabled=false;c.filterLatency.mode=3;c.filterLatency.manualBrirTrimMs=9.9;
    attach(p,p.pair("late.wav",480));
    said=failure(p);
    check(said.contains(text("제거량")),"Advice for an excessive manual trim: "+said.toStdString());
    // A path is not a reason.
    for(const char* name:{"trim","target","alignment","prefix"})for(const int mode:{0,3})
    {
        c.filterLatency.mode=mode;attach(p,p.test.folder.path.getChildFile(name).getChildFile("gone.wav"));
        said=failure(p);
        check(said.contains(text("48 kHz BRIR 파일")),std::string("Advice for a missing file in ")+name+": "+said.toStdString());
    }
    c.filterLatency.mode=0;c.brirPreparation.bassEnabled=true;c.brirPreparation.bassTargetFile=p.test.folder.path.getChildFile("goal.wav").getFullPathName();
    attach(p,p.pair("good.wav",1480));
    said=failure(p);
    check(said.contains(text("저역 교체 목표 파일")),"Advice for a missing bass target: "+said.toStdString());
    // The decay target has its own file, whatever is wrong with it and whether bass replacement runs or not.
    c.headphoneRoom.decayEnabled=true;attach(p,p.pair("room.wav",1480));
    const auto wave=[&](const char* name,double rate,int channels)
    {
        const auto file=p.test.folder.path.getChildFile(name);std::unique_ptr<juce::OutputStream> stream=file.createOutputStream();
        juce::WavAudioFormat format;auto writer=format.createWriterFor(stream,juce::AudioFormatWriterOptions{}.withSampleRate(rate).withNumChannels(channels).withBitsPerSample(32));
        juce::AudioBuffer<float> b(channels,4096);b.clear();check(writer&&writer->writeFromAudioSampleBuffer(b,0,4096),"Write target");return file;
    };
    const auto sheet=[&](const char* name,const char* rows)
    {const auto file=p.test.folder.path.getChildFile(name);check(file.replaceWithText(rows),"Write CSV");return file;};
    const juce::File targets[]{p.test.folder.path.getChildFile("gone.csv"),p.test.folder.path.getChildFile("BRIR trim").getChildFile("gone.wav"),
        sheet("late.csv","1000,5,0\n1000,50,-20\n"),sheet("empty.csv",""),sheet("words.csv","a,b,c\n"),sheet("twice.csv","500,0,0\n500,0,-3\n"),
        wave("rate.wav",44100,1),wave("wide.wav",48000,4),wave("silent.wav",48000,2),sheet("text.wav","not a wave")};
    for(const bool bass:{false,true})for(const auto& target:targets)
    {
        c.brirPreparation.bassEnabled=bass;c.brirPreparation.bassTargetFile=builtInBassTarget;c.headphoneEtcTargetCsv=target.getFullPathName();
        said=failure(p);
        check(said.contains(text("감쇠 기준"))&&!said.contains(text("귀 채널"))&&!said.contains(text("저역")),
            "Advice for the decay target "+target.getFileName().toStdString()+": "+said.toStdString());
    }
    // A good target does not hide a real problem of the response files.
    c.brirPreparation.bassEnabled=false;c.headphoneEtcTargetCsv=builtInAnechoicTarget;
    attach(p,p.test.folder.path.getChildFile("ETC target").getChildFile("gone.wav"));
    said=failure(p);
    check(said.contains(text("48 kHz BRIR 파일")),"Advice for a missing BRIR with decay on: "+said.toStdString());
    c.headphoneRoom.decayEnabled=false;c.headphoneEtcTargetCsv=targets[0].getFullPathName();
    said=failure(p);
    check(said.contains(text("48 kHz BRIR 파일")),"Advice while decay is off: "+said.toStdString());
    // Neither do the ORIR and the filter of the source MIMO belong to the BRIR files.
    attach(p,p.pair("source.wav",1480));c.correctionMode=3;c.sourceMimoSharedReference=true;
    said=failure(p);
    check(said.contains("ORIR")&&!said.contains(text("귀 채널")),"Advice without an ORIR: "+said.toStdString());
    for(auto& a:c.virtualBrirs)a.omniFile=p.test.folder.path.getChildFile("gone-omni.wav").getFullPathName();
    said=failure(p);
    check(said.contains("ORIR")&&!said.contains(text("귀 채널")),"Advice for a missing ORIR: "+said.toStdString());
    for(auto& a:c.virtualBrirs)a.omniFile=a.stereoFile;
    c.correctionMode=4;c.sourceMimoFile=p.test.folder.path.getChildFile("gone.bin").getFullPathName();c.sourceMimoSha256=juce::String::repeatedString("0",64);
    said=failure(p);
    check(said.contains(text("소스 MIMO"))&&!said.contains(text("귀 채널")),"Advice for a missing MIMO filter: "+said.toStdString());
    c.correctionMode=0;
    c.brirPreparation.bassEnabled=false;c.brirPreparation.alignDirectSound=true;attach(p,p.pair("spike.wav",1480));
    said=failure(p);
    check(said.contains(text("정렬을 끄거나")),"Advice for an alignment failure: "+said.toStdString());
}
void mimoReceipt()
{
    Playback p;const auto file=p.pair("direct.wav",480);
    p.draft=p.package(file,juce::SHA256(file).toHexString());p.draft.brirPreparation.binauralMimo=true;
    p.session.editedBrirSource();p.session.prepareBrirSource();
    p.wait([&]{return !p.session.getBrirSourcePreparationStatus().preparing;},"Source");
    const auto s=p.session.getBrirSourcePreparationStatus();
    check(s.ready&&s.detail.contains(juce::String::fromUTF8("보정할 잔향이 없")),"Direct sound reported as corrected: "+s.detail.toStdString());
}
// Lines made only of English words. Untranslated design notes stay below their heading.
void englishLines(const juce::String& text,const juce::String& where,juce::StringArray& found)
{
    for(const auto& line:juce::StringArray::fromLines(text.upToFirstOccurrenceOf(juce::String::fromUTF8("설계 세부 기록 (원문)"),false,false)))
    {
        if(head_tracking::message_text::hasKorean(line))continue;
        int words=0;
        for(const auto& word:juce::StringArray::fromTokens(line," ",""))
            words+=word.length()>=3&&word.trimCharactersAtEnd(".,;:").containsOnly("abcdefghijklmnopqrstuvwxyz");
        if(words>=2)found.addIfNotAlreadyThere(where+" | "+line.substring(0,120));
    }
}
// English text in a control that is shown.
void englishTexts(juce::Component& c,const juce::String& where,juce::StringArray& found,bool root=true)
{
    if(!root&&!c.isVisible())return;
    const auto look=[&](const juce::String& text){englishLines(text,where+" | "+c.getComponentID(),found);};
    if(auto* tip=dynamic_cast<juce::TooltipClient*>(&c))look(tip->getTooltip());
    if(auto* label=dynamic_cast<juce::Label*>(&c))look(label->getText());
    if(auto* b=dynamic_cast<juce::Button*>(&c))look(b->getButtonText());
    if(auto* box=dynamic_cast<juce::ComboBox*>(&c))for(int i=0;i<box->getNumItems();++i)look(box->getItemText(i));
    if(auto* editor=dynamic_cast<juce::TextEditor*>(&c))look(editor->getText());
    for(auto* child:c.getChildren())englishTexts(*child,where,found,false);
}
// Errors and reports of the core are translated where they are shown.
void messageTexts()
{
    const auto text=[](const char* s){return juce::String::fromUTF8(s);};
    const auto shown=[&](const juce::String& actual,const char* expected,const char* what)
    {check(actual==text(expected),std::string(what)+": "+actual.toStdString());};
    shown(spatialErrorText("Missing BRIR: FL"),"BRIR이 연결되지 않은 방향입니다: FL","Name in an error");
    shown(spatialErrorText("Source response no longer exists: /tmp/{1} FL.wav"),"응답 파일을 찾을 수 없습니다. 파일을 되돌리거나 다시 연결하세요: /tmp/{1} FL.wav","Path in an error");
    shown(spatialErrorText(text("Source response no longer exists: 거실.wav")),"응답 파일을 찾을 수 없습니다. 파일을 되돌리거나 다시 연결하세요: 거실.wav","Korean file name in an error");
    shown(spatialErrorText("FL: unusable ear arrival: No non-silent direct-sound response."),"FL: 귀에 도착한 직접음을 찾지 못했습니다. 소리가 없는 응답입니다.","Nested error");
    shown(spatialErrorText("Invalid ETC CSV row 12. Expected frequencyHz 20..24000, timeMs 0..10000, levelDb -180..0."),"잔향 목표 CSV의 12번째 줄이 올바르지 않습니다. 주파수 20~24000 Hz, 시간 0~10000 ms, 레벨 -180~0 dB를 입력하세요.","Number in an error");
    shown(spatialErrorText("Room 7 broke.","실패"),"실패\n원문: Room 7 broke.","Unknown error");
    shown(spatialErrorText("FL: unusable ear arrival: Room 7 broke.","실패"),"실패\n원문: FL: unusable ear arrival: Room 7 broke.","Partly known error");
    shown(spatialErrorText({}),"","No error");
    shown(spatialFailureText("설치 실패.","Combined spatial convolution storage exceeds 192 MiB."),"설치 실패. 공간 필터 전체가 메모리 한도(192 MiB)를 넘습니다. 길이나 방향 수를 줄이세요.","Failure with its reason");
    shown(spatialFailureText("설치 실패.",{}),"설치 실패.","Failure without a reason");
    // Shown texts pass through more than one of these functions.
    for(const char* raw:{"Missing BRIR: FL","Room 7 broke.","Finish the current Renderer operation."})
    {
        const auto once=spatialErrorText(raw);
        check(spatialErrorText(once)==once&&spatialReportText(once)==once,"Translated twice: "+spatialReportText(once).toStdString());
    }
    shown(spatialReportText("FL L: original direct peak 400 samples / 8.333 ms, onset 398, SNR 180.0 dB."),"FL L: 원본 직접음 최대점 400샘플 / 8.333 ms, 시작점 398샘플, 신호 대 잡음비 180.0 dB","Report numbers");
    shown(spatialReportText("Measured target validity 125.0..20000.0 Hz, with 1/6-octave band-edge ramps. No measured decay goal is inferred outside this range."),"잔향 목표가 유효한 범위: 125.0~20000.0 Hz. 경계는 1/6옥타브에 걸쳐 이어지며 범위 밖의 목표는 추정하지 않습니다.","Report range");
    shown(spatialReportText("Fixed makeup: -3.21 dB (common gain including TR; TR excluded from reference estimate)"),"음량 보정 -3.21 dB","Level status");
    shown(spatialReportText("Custom tap 5 kept.\nSpeaker Virtualization; Stereo XTC is off.\n"),"가상 스피커 재생, 스테레오 XTC는 끔\n\n설계 세부 기록 (원문)\nCustom tap 5 kept.","Unknown report line");
    const auto arranged=spatialReportText("Custom tap 5 kept.\nSpeaker Virtualization; Stereo XTC is off.");
    check(spatialReportText(arranged)==arranged,"Report arranged twice: "+spatialReportText(arranged).toStdString());
    shown(windowsStatusText("8 ch / 48000 Hz / 16 bit; spatial Dolby Home Theater"),"8채널 / 48000 Hz / 16비트 · Windows 공간 음향 Dolby Home Theater","Windows format");
}
// Rejected controls, a failed and an installed preparation, and their reports.
void statusTexts(juce::StringArray& found)
{
    const auto status=[&](Layout& l,const char* where)
    {
        juce::String error;check(!Access::request(l.r,error)&&error.isNotEmpty(),std::string(where)+" was accepted");
        englishLines(error,where,found);englishLines(l.r.getStatusText(),where,found);
        return error;
    };
    {Layout l;l.c.field.mode=3;l.r.refreshFromConfiguration();Access::highDecay(l.r);status(l,"field");}
    {Layout l;l.c.inputCount=1;l.r.refreshFromConfiguration();Access::xtc(l.r);status(l,"virtual xtc");}
    {Layout l;l.r.validatePlaybackConfiguration=[](const auto&,juce::String&){return false;};status(l,"refused");}
    {Layout l;status(l,"no owner");}
    {Layout l;l.r.setEnabled(false);status(l,"locked");juce::String error;l.r.attachResponses({},error);englishLines(error,"locked attach",found);}
    {
        Layout l;l.r.createHeadphoneEditor=[](const juce::File&){return std::unique_ptr<juce::Component>{};};
        l.r.openHeadphoneCorrection();englishLines(l.r.getStatusText(),"correction",found);
        juce::String error;l.r.attachResponses({},error);l.r.setStatus(spatialErrorText(error));englishLines(l.r.getStatusText(),"attach",found);
        l.r.readPreparationStatus=[]{return juce::String("Fixed RMS / input ceiling unavailable: No non-silent routed reference; automatic gain is unavailable.");};
        l.r.setStatus({});l.r.refreshFromConfiguration();englishLines(l.r.getStatusText(),"level",found);
        for(int kind=0;kind<4;++kind)
        {
            l.c.stereoListening=kind<2;l.c.headphoneRoom.mode=kind==0;l.c.virtualBrirs.clear();
            if(kind==2)l.c.virtualBrirs={{"FL","/test/FL.wav"}};
            l.c.destination=kind==3?RenderDestination::speakers:RenderDestination::headphones;
            l.r.refreshFromConfiguration();check(Access::details(l.r).isNotEmpty(),"Playback details");
            englishLines(Access::details(l.r),"details "+juce::String(kind),found);
        }
    }
    Playback p;juce::StringArray said;p.session.onStatus=[&](juce::String s){said.add(s);};
    const auto file=p.pair("first.wav",480);
    apply(p.session,p.package(file,juce::SHA256(file).toHexString()));p.settle("Install");
    englishLines(p.session.getPreparationStatus().detail,"installed",found);
    check(std::any_of(said.begin(),said.end(),[](const auto& line){return line.startsWith(juce::String::fromUTF8("공간 필터를 설치했습니다"));}),"Installed status: "+said.joinIntoString("\n").substring(0,600).toStdString());
    auto wet=p.draft;wet.field.mode=3;p.session.editRendererControls(wet);p.settle("Room");
    // The project controller retries on this English prefix, so it stays as written.
    {auto dry=wet;dry.field.mode=0;p.session.editRendererControls(dry);juce::String wait;SpatialConfiguration config;std::shared_ptr<SpatialGraphDesign> graph;
     check(!p.session.captureProject(config,graph,wait,false)&&wait.startsWith("Wait "),"Project retry reason: "+wait.toStdString());p.settle("Dry");
     p.session.editRendererControls(wet);p.settle("Room again");}
    const auto raw=p.test.engine->getSpatialGraph()->design().report,report=spatialReportText(raw);
    englishLines(report,"report",found);
    const auto heading=juce::String::fromUTF8("설계 세부 기록 (원문)\n");
    const auto lines=juce::StringArray::fromLines(raw);int kept=0;
    check(report.contains(heading),"Report has no original part");
    for(const auto& line:juce::StringArray::fromLines(report.fromFirstOccurrenceOf(heading,false,false)))
    {check(lines.contains(line)||lines.contains(line+" "),"Changed original line: "+line.toStdString());++kept;}
    int total=0;for(const auto& line:lines)total+=line.trim().isNotEmpty();
    check(kept>0&&kept<total,"Report translation: "+std::to_string(kept)+" of "+std::to_string(total)+" lines kept");
    const auto damaged=p.pair("second.wav",900);auto next=p.package(damaged,juce::String::repeatedString("0",64));
    apply(p.session,next);p.settle("Damaged package");
    p.draft.virtualBrirs={{"FL",p.test.folder.path.getChildFile("gone.wav").getFullPathName()}};
    p.session.editedBrirSource();p.session.prepareBrirSource();
    p.wait([&]{return !p.session.getBrirSourcePreparationStatus().preparing;},"Source");
    englishLines(p.session.getBrirSourcePreparationStatus().detail,"source",found);
    p.session.useLegacy();
    for(auto& s:said)englishLines(spatialReportText(s),"session",found);
    for(const auto& s:said)englishLines(s.upToFirstOccurrenceOf("\n",false,false),"session line",found);
    juce::String error;SpatialConfiguration saved;std::shared_ptr<SpatialGraphDesign> exact;
    Session fresh;fresh.session->configuration()=config();fresh.session->configuration().inputCount=2;
    if(!fresh.session->captureProject(saved,exact,error,false)&&!error.startsWith("Wait "))englishLines(error,"save",found);
    const auto analysis=std::make_shared<SpatialPreparationAnalysis>();
    analysis->error="Invalid BRIR import length for Analysis.";analysis->report="Speaker Virtualization; Stereo XTC is off.\n";
    SpatialPreparationAnalysisComponent view;view.setSize(1200,900);view.setData(analysis);englishTexts(view,"analysis",found);
    auto c=config();SpatializerComponent page(c);page.setStatus("Speaker Virtualization; Stereo XTC is off.\nXTC full H*C composition ms: 2.560.",true);
    englishTexts(*page.createFilterLatencyEditor(),"latency result",found);
    SpatialImpulseImportComponent importer(LayoutKind::stereo,2,{},true);importer.setSize(900,900);
    importer.showAttachError("ORIR-only import needs an existing BRIR for FL.");englishTexts(importer,"import",found);
    SpatialPostEqSettings settings;settings.enabled=settings.headphone.enabled=true;settings.headphone.impulseFile=damaged.getSiblingFile("none.wav").getFullPathName();
    for(bool failed:{true,false})
    {
        SpatialPostEqComponent e(settings,true,{});e.setSize(1200,1400);auto* label=&SpatialPostEqUiTestAccess::status(e);
        const auto before=label->getText();p.wait([&]{return label->getText()!=before&&!label->getText().contains(juce::String::fromUTF8("준비 중"));},"EQ preview");
        check(label->getText().contains(juce::String::fromUTF8("실패"))==failed,"EQ preview: "+label->getText().toStdString());
        englishTexts(e,"eq status",found);settings.headphone.impulseFile=file.getFullPathName();
    }
}
void koreanText()
{
    using Surface=SpatialRendererComponent::WorkspaceSurface;
    juce::StringArray found;
    for(int mode=0;mode<5;++mode)for(int variant=0;variant<6;++variant)
    {
        Layout l;l.r.setPlaybackManaged(true);auto& c=l.c;c.field.mode=mode;
        if(variant==1||variant==5){c.virtualBrirs={{"FL","/test/FL.wav"},{"FR","/test/FR.wav"}};c.continuousBrir=true;}
        if(variant==2){c.continuousBrir=c.learnedHrtfEnabled=true;c.learnedHrtfFile="/test/a.sparchrtf";c.learnedHrtfSha256=juce::String::repeatedString("a",64);}
        if(variant==3)c.destination=RenderDestination::speakers;
        if(variant==4){c.stereoListening=c.stereoXtc=c.stereoXtcTracking=true;c.headphoneRoom.mode=1;c.headphoneRoom.useSpeakerGenerator=true;}
        if(variant==5){c.stereoListening=true;c.spatialBypassed=true;}
        for(auto surface:{Surface::speakerVirtualization,Surface::headphoneVirtualXtc,Surface::speakerPhysicalXtc,Surface::headphoneBrirPreparation})
        {
            l.r.setWorkspaceSurface(surface);l.r.refreshFromConfiguration();l.r.resized();
            englishTexts(l.r,"renderer "+juce::String(variant)+"/"+juce::String(mode),found);
        }
    }
    bool shown=false;
    for(int managed=0;managed<2;++managed)for(bool headphones:{false,true})
    {
        SpatialPostEqSettings settings;settings.enabled=settings.headphone.enabled=true;settings.headphone.managedPolicy=managed!=0;
        SpatialPostEqComponent e(settings,headphones,{});e.setSize(1200,1400);
        auto* advanced=dynamic_cast<juce::Button*>(find(e,"postEq.advanced"));check(advanced!=nullptr,"Advanced EQ control");
        auto* source=dynamic_cast<juce::ComboBox*>(find(e,"postEq.responseSource"));check(source!=nullptr,"EQ response source");
        auto* role=dynamic_cast<juce::ComboBox*>(find(e,"postEq.responseRole"));check(role!=nullptr,"EQ response role");
        advanced->setToggleState(true,juce::sendNotificationSync);
        for(int kind=0;kind<role->getNumItems();++kind)for(int s=0;s<source->getNumItems();++s)
        {
            role->setSelectedItemIndex(kind,juce::sendNotificationSync);source->setSelectedItemIndex(s,juce::sendNotificationSync);
            e.resized();englishTexts(e,"eq",found);auto* target=find(e,"postEq.squigTarget");shown=shown||(target&&target->isVisible());
        }
    }
    auto c=config();SpatializerComponent page(c);
    for(const juce::String target:{juce::String(builtInAnechoicTarget),juce::String(),juce::String("/test/a.csv")})
    {c.headphoneEtcTargetCsv=target;auto popup=page.createHeadphoneRoomEditor();englishTexts(*popup,"decay",found);}
    englishTexts(*page.createBrirPreparationEditor(),"preparation",found);
    englishTexts(*page.createFilterLatencyEditor(),"latency",found);
    messageTexts();statusTexts(found);
    check(shown,"Squiglink target control was never shown");
    check(found.isEmpty(),"English text shown: "+found.joinIntoString("\n  ").toStdString());
}
void trackedPublishOverflow()
{
    auto model=std::make_shared<TrackedStereoXtcDesign>();
    model->neutralTransfer.resize(2);
    for(auto& input:model->neutralTransfer)for(auto& ear:input.ears)ear.resize(128);
    model->neutralTransfer[0].ears[0][0]=.25f;
    std::atomic<int> started{0},release{0};
    TrackedStereoXtc player;juce::String error;
    auto work=[&](const ListenerPose& pose,const std::function<bool()>& cancelled)
    {
        TrackedStereoXtcDesign::Snapshot s;s.transfer=model->neutralTransfer;
        const int call=++started;
        while(release.load()<call&&!cancelled())juce::Thread::yield();
        if(pose.position[1]<0)
        {
            // Every tap passes finite validation, but the FFT's DC bin overflows.
            auto& ear=s.transfer[1].ears[1];ear[0]=ear[1]=std::numeric_limits<float>::max();
        }
        else s.transfer[0].ears[0][0]=.75f;
        return s;
    };
    check(player.prepareWithWorker(model,128,error,work),error.toStdString());
    const auto wait=[](auto done)
    {
        const auto deadline=juce::Time::getMillisecondCounterHiRes()+5000;
        while(!done())
        {
            check(juce::Time::getMillisecondCounterHiRes()<deadline,"Tracked worker stuck after FFT overflow");
            juce::Thread::yield();
        }
    };
    const auto render=[&]
    {
        std::array<float,128> x{},l{},r{};x.fill(1);
        const float* in[]{x.data(),nullptr};float* out[]{l.data(),r.data()};
        for(int i=0;i<3;++i)check(player.process(in,out,128),"Tracked playback failed");
        return l.back();
    };
    ListenerPose pose;pose.position[1]=-.02;
    check(player.enqueue(pose),"First pose rejected");
    wait([&]{return started==1;});
    pose.position[1]=.03;
    check(player.enqueue(pose),"Pending pose rejected");
    release=1;
    wait([&]{return started==2;});
    check(player.stats().failures==1&&!player.stats().prepared,"Invalid transfer published");
    checkNear(render(),.25,1e-6,"Overflow replaced the active transfer");
    release=2;
    wait([&]{return player.stats().prepared==1;});
    checkNear(render(),.75,1e-6,"Valid pose after overflow was not heard");
}
const Suite suite{"spatialui",{
    {"package-ui",[]{Layout l;l.c.continuousBrir=true;l.r.refreshFromConfiguration();Access::candidate(l.r);}},
    {"project-once",completion},{"package",package},{"package-playback",packagePlayback},{"mimo-receipt",mimoReceipt},{"yaw-playback",yawPlayback},{"yaw-length",yawLength<false>},{"source-advice",sourceAdvice},
    {"yaw-cut-peak",yawLength<true>},{"tracked-publish-overflow",trackedPublishOverflow},
    {"room",room},{"dormant-gain",dormantGain},{"untouched-values",untouchedValues},{"local-rejection",[]{Layout l;Access::reject(l.r);}},
    {"apply",[]{Layout l;Access::button(l.r);}},{"shortcut",shortcut},{"eq",eq},
    {"frd-magnitude",frdMagnitude},{"manifest-name",manifestName},
    {"reset",resetScene},{"support",retainedSupport},{"system-pcm",pcm},{"bass",bass},{"drag",[]{Layout l;Access::drag(l.r);}},
    {"overlap",[]{Layout l;auto& e=Access::scene(l.r);Access::add(e);Access::selectNode(e,8);}},
    {"importer",[]{Layout l;Access::importer(l.r);}},{"decay",decay},{"yaw",yaw},{"lead",latency},{"korean-text",koreanText}
}};
}
