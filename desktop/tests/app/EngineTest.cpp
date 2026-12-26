// SPDX-License-Identifier: AGPL-3.0-only
#include "AppTest.h"
#include "Audio/Engine/AudioEngine.h"
#include "Audio/ProjectAudioDevices.h"
#include "Audio/Spatial/FixedRmsCalibration.h"
#include "Persistence/RoutingStateSerializer.h"
#include "Persistence/RoutingPresetSerializer.h"
#include "Persistence/AppStateStore.h"
#include "Routing/RewEqImport.h"
#include "Ui/Settings/AudioDevicePanelComponent.h"
#include <stdexcept>
#include "Routing/TrOutputProcessing.h"
#include <algorithm>
#include <array>
#include <cstring>
#include <functional>
#include <limits>
#include <memory>
#include <thread>
#include <utility>

using namespace sparc::test;
using namespace xtc;

namespace
{
using Buffer = juce::AudioBuffer<float>;

struct Rig
{
    juce::StringArray names{"Bench"};
    int standard=0;               // The system default, as an index into names.
    juce::String openError;       // Not empty: another application holds the device.
    juce::String heldDevice;      // The same for one of the names only.
    juce::Array<double> rates{48000.};
    std::function<void()> onNextOpen, onNextStop;
};

struct Dummy final : juce::AudioIODevice
{
    Dummy(int channels,const juce::String& device,std::shared_ptr<Rig> shared,const juce::String& driver="OnlyDummy")
        : AudioIODevice(device, driver), rig(std::move(shared)), width(channels) {}
    juce::StringArray getOutputChannelNames() override
    {
        juce::StringArray names;
        for(int i=0;i<width;++i) names.add("Out "+juce::String(i));
        return names;
    }
    juce::StringArray getInputChannelNames() override { return {"In1","In2"}; }
    juce::Array<double> getAvailableSampleRates() override { return rig->rates; }
    juce::Array<int> getAvailableBufferSizes() override { return {128,256}; }
    int getDefaultBufferSize() override { return 128; }
    juce::String open(const juce::BigInteger& in,const juce::BigInteger& out,double rate,int b) override
    {
        if(!rig->rates.contains(rate)) return "Unexpected rate";
        if(rig->openError.isNotEmpty()) return rig->openError;
        if(rig->heldDevice.isNotEmpty()&&(rig->heldDevice==getName()||rig->heldDevice==inputName)) return "in use";
        current=rate; block=b;
        input=in&juce::BigInteger(3);
        output=out&juce::BigInteger((1<<width)-1);
        opened=true;
        if(auto action=std::exchange(rig->onNextOpen,{})) action();
        if(onOpen) onOpen();
        return {};
    }
    void close() override { stop(); opened=false; }
    bool isOpen() override { return opened; }
    void start(juce::AudioIODeviceCallback* c) override { cb=c; if(cb) cb->audioDeviceAboutToStart(this); }
    void stop() override
    {
        if(auto* c=std::exchange(cb,nullptr))
        {
            c->audioDeviceStopped();
            if(auto action=std::exchange(rig->onNextStop,{})) action();
        }
    }
    bool isPlaying() override { return cb!=nullptr; }
    juce::String getLastError() override { return {}; }
    int getCurrentBufferSizeSamples() override { return block; }
    double getCurrentSampleRate() override { return current; }
    int getCurrentBitDepth() override { return 32; }
    juce::BigInteger getActiveOutputChannels() const override
    {
        if(onOutputQuery) onOutputQuery();
        return output;
    }
    juce::BigInteger getActiveInputChannels() const override { return input; }
    int getOutputLatencyInSamples() override { return 0; }
    int getInputLatencyInSamples() override { return 0; }
    std::shared_ptr<Rig> rig;
    juce::String inputName;
    int width,block=128;
    double current=rig->rates.getFirst();
    juce::BigInteger input,output;
    bool opened=false;
    juce::AudioIODeviceCallback* cb=nullptr;
    std::function<void()> onOpen;
    std::function<void()> onOutputQuery;
};

struct OnlyDummy final : juce::AudioIODeviceType
{
    OnlyDummy(int w,std::shared_ptr<Rig> shared,const juce::String& driver="OnlyDummy") : AudioIODeviceType(driver),width(w),rig(std::move(shared)) {}
    void scanForDevices() override {}
    juce::StringArray getDeviceNames(bool) const override { return rig->names; }
    int getDefaultDeviceIndex(bool) const override { return rig->standard; }
    int getIndexOfDevice(juce::AudioIODevice* d,bool) const override { return d ? rig->names.indexOf(d->getName()) : -1; }
    void changed() { callDeviceChangeListeners(); }
    bool hasSeparateInputsAndOutputs() const override { return true; }
    juce::AudioIODevice* createDevice(const juce::String& out,const juce::String& in) override
    {
        const auto& device=out.isNotEmpty()?out:in;
        if(!rig->names.contains(device)) return nullptr;
        auto* created=new Dummy(width,device,rig,getTypeName());
        created->inputName=in;
        return created;
    }
    int width;
    std::shared_ptr<Rig> rig;
};

void isolate(juce::AudioDeviceManager& m,int width,std::shared_ptr<Rig> rig=std::make_shared<Rig>())
{
    m.addAudioDeviceType(std::make_unique<OnlyDummy>(width,std::move(rig)));
    const auto& types=m.getAvailableDeviceTypes();
    check(types.size()==1 && types[0]->getTypeName()=="OnlyDummy","Refusing non-dummy device");
}

void tick(AudioEngine& e,Buffer& input,Buffer& output)
{
    const juce::ScopedLock lock(e.getDeviceManager().getAudioCallbackLock());
    e.audioDeviceIOCallbackWithContext(input.getArrayOfReadPointers(),input.getNumChannels(),
        output.getArrayOfWritePointers(),output.getNumChannels(),input.getNumSamples(),{});
}
}

namespace xtc::avr
{
struct VirtualAvrInputTestAccess
{
    static void feed(VirtualAvrInput& v,int channels)
    {
        v.queue.reset();
        std::vector<Frame> frames(5200);
        for(auto& f:frames) { f.pcmChannels=(std::uint8_t)channels; f.pcm[0]=.5f; }
        check(v.queue.push(frames),"Queue AVR frames");
        v.running=true;
    }
};
}

namespace xtc
{
struct AuxOutputDeviceSinkTestAccess
{
    static float readQueued(AuxOutputDeviceSink& sink)
    {
        Buffer out(2,128);
        out.clear();
        sink.renderAtTime(out.getArrayOfWritePointers(),2,128,1000.+256./48.);
        return out.getSample(0,64);
    }
};

struct CoreEngineTestAccess
{
    static void switchToPhysical(AudioEngine& e)
    {
        e.inputSourceMode=(int)ProcessorInputSourceMode::virtualAvr;
        e.setInputSourceMode(ProcessorInputSourceMode::physicalInput);
    }

    static void addSink(AudioEngine& e,bool connected,std::shared_ptr<Rig> rig=std::make_shared<Rig>())
    {
        auto s=std::make_unique<AuxOutputDeviceSink>();
        isolate(s->getDeviceManager(),2,std::move(rig));
        juce::String err;
        check(s->initialise(err,{},connected),"Dummy aux initialisation");
        s->setEnabled(true);
        e.auxOutputSinks.push_back(std::move(s));
    }

    static std::unique_ptr<AudioEngine> start(int width=2,int auxCount=0)
    {
        auto engine=std::make_unique<AudioEngine>();
        auto& e=*engine;
        for(int i=0;i<auxCount;++i) addSink(e,true);
        auto& m=e.getDeviceManager();
        isolate(m,width);
        check(m.initialise(2,width,nullptr,false).isEmpty(),"Dummy primary initialisation");
        e.ensureRoutingStateMatchesCurrentDevice();
        m.addAudioCallback(&e);
        e.deviceRecovery.start();
        e.confirmedPrimaryOutputChannels=width;
        return engine;
    }

    static void matrix(bool split)
    {
        auto engine=start(split?2:4,split);
        auto& e=*engine;
        auto r=e.getRoutingState();
        check(r.outputChannels.size()==4,"Four logical outputs");
        for(int i=0;i<4;i++)
        {
            r.outputChannels[(size_t)i].speakerPosition=juce::String(i+1);
            r.outputChannels[(size_t)i].source=OutputSourceSelect::programBusLeft;
        }
        juce::String err;
        check(e.setRoutingState(r,err),"Install matrix route");
        auto a=std::make_shared<LowbandMimoArtifact>();
        a->backend=LowbandMimoArtifact::Backend::iir;
        a->stageId="identity";
        a->offlineQualified=a->timingQualified=true;
        a->status="offline_validated_pending_physical_acceptance";
        a->inputIds={"1"}; a->outputIds={"1"}; a->primaryOutputs={0};
        a->pathDelaySamples={0}; a->feed={0}; a->direct.resize(1);
        auto m=OutputMimoRuntime::prepare(a,r.outputChannels,128,err);
        check(bool(m),"Prepare identity MIMO");
        Buffer in(2,128),out(split?2:4,128);
        in.clear(); std::fill_n(in.getWritePointer(0),128,.25f);
        e.setPlaybackOutputHeld(true);
        tick(e,in,out);
        check(e.installMatrixCorrection(m,"identity",e.getRoutingRevision(),err),"Publish MIMO");
        e.setPlaybackOutputHeld(false);
        for(int i=0;i<8;i++) tick(e,in,out);
        check(!e.matrixCorrectionStatus().fault && !e.isPlaybackOutputHeld(),"Identity matrix faulted or held");
        // A scheduling gap may re-prime the transport on a loaded test machine.
        checkNear(e.getRealtimeAudioDiagnostics().renderedOutputPeakDb,-12.0412,.001,"Live volume before transport");
        if(!split) checkNear(out.getSample(0,127),.25,1e-6,"Primary output");
        checkNear(e.getRuntimeOutputPeak().peakDb,-12.0412,.001,"Logical peak");
        Buffer fewer(out.getNumChannels()-1,128);
        tick(e,in,fewer);
        check(e.matrixCorrectionStatus().fault && e.isPlaybackOutputHeld(),"Real count mismatch must fault");
        checkNear(fewer.getMagnitude(0,128),0,0,"Mismatched output must be silent");
    }

    static void service(AudioEngine& e) { e.timerCallback(); }
    static void correctRate(AudioEngine& e) { e.cancelPendingUpdate(); e.handleAsyncUpdate(); }

    static void commonBufferReentry()
    {
        auto engine=start();
        auto& manager=engine->getDeviceManager();
        const auto rig=dynamic_cast<Dummy&>(*manager.getCurrentAudioDevice()).rig;
        std::weak_ptr<void> state=engine->primaryState;
        bool entered=false,retained=false;
        rig->onNextOpen=[&]{
            entered=true;
            service(*engine);
            engine.reset();
            retained=!state.expired();
        };
        juce::String error;
        check(!engine->applyCommonOutputDeviceTiming(48000,256,error),"Buffer change continued after shutdown");
        check(entered && retained && state.expired(),"Primary manager must live exactly through open");
    }

    static void resetReentry(bool restore, bool auxiliary)
    {
        auto engine=start();
        auto target=engine->captureAudioDeviceConfiguration();
        target.getDynamicObject()->setProperty("primary",project_audio_devices::setupOrDisconnected({}));
        if(auxiliary) addSink(*engine,true);
        auto& manager=auxiliary?engine->getAuxOutputDeviceManager(0):engine->getDeviceManager();
        const auto rig=dynamic_cast<Dummy&>(*manager.getCurrentAudioDevice()).rig;
        std::weak_ptr<void> state=engine->primaryState;
        std::weak_ptr<AuxOutputDeviceSink> sink;
        if(auxiliary) sink=engine->auxOutputSinks.front();
        bool retained=false, nested=false;
        rig->onNextStop=[&]{
            service(*engine);
            // Reset has stopped the timer. A nested recovery must not restart it.
            if(engine->isTimerRunning()) { nested=true; return; }
            juce::String ignored;
            nested=engine->resetAudioDeviceConfiguration(ignored)
                || engine->restoreAudioDeviceConfiguration(engine->captureAudioDeviceConfiguration(),ignored);
            engine.reset();
            retained=!state.expired() && (!auxiliary || !sink.expired());
        };
        juce::String error;
        const bool ok=restore ? engine->restoreAudioDeviceConfiguration(target,error)
                              : engine->resetAudioDeviceConfiguration(error);
        check(!nested,"Driver stop re-entered device configuration");
        check(!ok && !engine && retained,"Shutdown during reset lost the driver or continued the operation");
        check(state.expired() && sink.expired(),"Device outlived the reset");
    }

    static void captureDuringInstall()
    {
        auto engine=start();
        auto& e=*engine;
        auto& device=dynamic_cast<Dummy&>(*e.getDeviceManager().getCurrentAudioDevice());
        auto& capture=e.loopbackCapture;
        e.inputSourceMode=(int)ProcessorInputSourceMode::wasapiSystemLoopback;
        capture.requested=true;
        capture.sourceChannelCount=6;
        capture.lastKnownSourceChannelCount=6;
        capture.setCaptureRunning(true);
        auto saved=e.getRoutingState();
        saved.inputChannels.resize(6);
        const auto revision=e.getRoutingRevision();
        for(bool restart:{false,true})
        {
            capture.setCaptureRunning(true);
            check(e.isRoutingRestoreReady(),"Capture fixture not ready");
            int queries=0;
            device.onOutputQuery=[&]{
                // Initial snapshot, preflight, then final output validation
                // just after the prepared plan's last input-width check.
                if(++queries!=3) return;
                capture.setCaptureRunning(false);
                if(restart) capture.setCaptureRunning(true);
            };
            juce::String error;
            const bool installed=e.setRoutingState(saved,error);
            device.onOutputQuery={};
            check(queries>=3 && !installed && error.isNotEmpty() && e.getRoutingRevision()==revision,
                  "A stopped or replaced capture published the prepared route");
        }
    }

    static void recoveryReentry(bool shutdown, bool primary)
    {
        auto engine=start(2,2);
        auto& e=*engine;
        auto& manager=primary?e.getDeviceManager():e.getAuxOutputDeviceManager(0);
        auto rig=dynamic_cast<Dummy&>(*manager.getCurrentAudioDevice()).rig;
        auto survivor=dynamic_cast<Dummy&>(*e.getAuxOutputDeviceManager(1).getCurrentAudioDevice()).rig;
        std::weak_ptr<AuxOutputDeviceSink> retired=e.auxOutputSinks.front();
        bool called=false,followed=false;
        survivor->onNextOpen=[&]{ followed=true; };
        rig->onNextOpen=[&]{
            called=true;
            service(e); // A driver can pump the message loop during open().
            if(shutdown) engine.reset();
            else e.removeAuxOutputDevice(0);
            if(!primary) check(!retired.expired(),"Driver destroyed during its own open");
        };
        check(e.requestDeviceRecovery(),"Request forced reopen");
        service(e);
        check(called && retired.expired(),"Timer did not retire the removed driver");
        if(shutdown)
        {
            check(!engine && !followed,"Recovery continued after shutdown");
            return;
        }
        // Removing a slot restarts the primary callback and closes its gate.
        // Revalidate it before forcing another open on the remaining device.
        check(e.getAuxOutputDeviceCount()==1,"Removal changed another output");
        service(e);
        check(e.auxOutputSinks.front()->isDeviceRecoveryReady(),"Surviving output did not recover");
        check(e.requestDeviceRecovery(),"Retry remaining output");
        service(e);
        check(followed && e.getAuxOutputDeviceCount()==1,"Surviving output skipped after removal");
    }

    static void recoverySyncShutdown()
    {
        auto engine=start(2,1);
        auto& manager=engine->getAuxOutputDeviceManager(0);
        auto setup=manager.getAudioDeviceSetup();
        setup.bufferSize=256;
        check(manager.setAudioDeviceSetup(setup,true).isEmpty(),"Change aux block");
        auto rig=dynamic_cast<Dummy&>(*manager.getCurrentAudioDevice()).rig;
        rig->onNextOpen=[&]{ engine.reset(); };
        service(*engine); // Validating the new block synchronises it back to 128.
        check(!engine,"Timer did not enter the driver during timing sync");
    }

    static void changedPorts()
    {
        auto engine=start(4);
        auto& e=*engine;
        auto& m=e.getDeviceManager();
        e.setPlaybackOutputManaged(true);
        for(int mask:{3,12})
        {
            auto setup=m.getAudioDeviceSetup();
            setup.useDefaultOutputChannels=false;
            setup.outputChannels=juce::BigInteger(mask);
            check(m.setAudioDeviceSetup(setup,true).isEmpty(),"Switch between stereo port pairs");
            check(e.isPlaybackOutputHeld() && e.needsPlaybackOutputRevalidation(),"Unconfirmed ports before timer");
            service(e);
            check(e.isPlaybackOutputHeld() && e.needsPlaybackOutputRevalidation(),"Unconfirmed ports after timer");
            e.acknowledgePlaybackOutputRevalidation();
            e.setPlaybackOutputHeld(false);
        }
    }

    // An additional output that cannot follow a new primary layout must not mute
    // the primary, nor keep the other additional outputs on the old timing.
    static void auxRefusal(bool common)
    {
        auto held=std::make_shared<Rig>();
        auto engine=start(6,0);
        auto& e=*engine;
        addSink(e,true,held);
        addSink(e,true);
        auto& m=e.getDeviceManager();
        const auto choose=[&](int outputs,int block){
            auto setup=m.getAudioDeviceSetup();
            setup.useDefaultOutputChannels=false; setup.outputChannels.clear();
            setup.outputChannels.setRange(0,outputs,true); setup.bufferSize=block;
            check(m.setAudioDeviceSetup(setup,true).isEmpty(),"Change primary");
        };
        choose(2,128);
        service(e);
        juce::String err;
        const auto play=[&](int outputs){
            auto r=e.getRoutingState();
            for(auto& o:r.outputChannels) o.source=OutputSourceSelect::programBusLeft;
            check(e.setRoutingState(r,err),"Routing: "+err.toStdString());
            Buffer in(2,128),out(outputs,128); in.clear();
            std::fill_n(in.getWritePointer(0),128,.25f);
            for(int i=0;i<40;++i) { out.clear(); tick(e,in,out); }
            return e.renderedOutputBlockView.getNumChannels()==outputs+4 ? e.renderedOutputBlockView.getMagnitude(0,0,128) : 0.f;
        };
        check(play(2)>.2f,"Two primary channels play first");
        held->openError="device in use by another application";
        if(common)
        {
            check(!e.applyCommonOutputDeviceTiming(48000,256,err) && err.contains("in use"),"A refused buffer must be reported");
            service(e);
            check(play(2)>.2f,"Primary output after a refused common buffer");
        }
        else
        {
            for(const int outputs:{6,2,4})
            {
                choose(outputs,outputs==2?128:256);
                service(e);
                checkNear(e.getAuxOutputDeviceManager(1).getAudioDeviceSetup().bufferSize,outputs==2?128:256,0,"Healthy output follows in the same step");
                // Installing the new plan restarts the callback; the next tick opens the gate.
                service(e);
                check((int)e.getRoutingState().outputChannels.size()==outputs+4,"Routing kept the old channel count: "
                    +std::to_string(e.getRoutingState().outputChannels.size()));
                check(play(outputs)>.2f,"Primary output silent with "+std::to_string(outputs)+" channels");
            }
        }
        check(e.getAuxOutputDeviceManager(0).getCurrentAudioDevice()==nullptr,"The held device cannot be open");
        checkNear(e.getAuxOutputDeviceManager(1).getAudioDeviceSetup().bufferSize,256,0,"Timing of the healthy output");
        check(e.getDeviceRecoveryStatus().isNotEmpty() && e.getAuxOutputDeviceCount()==2,"The held output keeps its slot");
        // Later the other application releases the device.
        held->openError.clear();
        e.requestDeviceRecovery(); service(e);
        check(e.getAuxOutputDeviceManager(0).getCurrentAudioDevice()!=nullptr,"The released output comes back");
        checkNear(e.getAuxOutputDeviceManager(0).getAudioDeviceSetup().bufferSize,256,0,"Timing of the released output");
    }

    static void unaffectedSink()
    {
        auto e=start(2,2);
        auto& other=*e->auxOutputSinks[1];
        other.serviceDeviceRecovery(juce::Time::getMillisecondCounterHiRes(),true,false);
        Buffer signal(2,128); signal.clear();
        std::fill_n(signal.getWritePointer(0),128,.25f);
        for(int i=0;i<4;i++) other.pushFromOutputSlice(signal,0,2,128,1000.+i*128./48.,i==0);
        check(other.getDiagnostics().pushedFrames==512,"Unchanged aux primed");
        auto& m=e->getAuxOutputDeviceManager(0);
        auto setup=m.getAudioDeviceSetup(); setup.bufferSize=256;
        check(m.setAudioDeviceSetup(setup,true).isEmpty(),"Change first aux");
        e->handleOutputDeviceConfigurationChanged();
        checkNear(AuxOutputDeviceSinkTestAccess::readQueued(other),.25,1e-6,"Other aux lost queued signal");
    }

    static void measurement(int pcm,MeasurementSignalRoute route,bool split=false)
    {
        auto engine=start(2,split?1:0);
        auto& e=*engine;
        e.inputSourceMode=(int)ProcessorInputSourceMode::virtualAvr;
        auto r=e.getRoutingState();
        r.inputChannels.resize(16);
        r.outputChannels[0].speakerPosition="FL"; r.outputChannels[1].speakerPosition="FR";
        e.recompileRoutingPlan(r);
        e.prepareProcessingObjects(48000,128);
        using namespace spatial;
        SpatialGraphDesign d;
        d.sceneGraph=true; d.matrixInputs=16; d.physicalOutputs=(int)r.outputChannels.size(); d.virtualChannels=3;
        d.outputBindings=r.outputChannels; d.sceneSources=pcmScene(2,false);
        d.sceneBasis=makeLayout(LayoutKind::stereo);
        d.sceneBasis.channels.push_back({"LFE","LFE",0,0,1,true});
        auto& c=d.configuration;
        c.enabled=true; c.rendererMode=RendererMode::spatial; c.inputCount=16;
        c.stereoListening=true; c.explicitOutputRouting=true; c.destination=RenderDestination::speakers;
        c.spatialToVirtual.clear(); c.virtualToHardware.clear();
        auto f=std::make_shared<OutputMatrixFilters>();
        for(int i=0;i<d.physicalOutputs;++i)
        {
            c.spatialToVirtual.push_back({i,i,1.f}); c.virtualToHardware.push_back({i,i,1.f});
            f->c.push_back({i,i,{1.f}}); f->d.push_back({i,i,{1.f}});
            if(i<2) d.outputs.push_back({i,i,{1.f}});
        }
        d.outputFilters=f;
        juce::String err;
        auto graph=std::make_shared<SpatialGraph>();
        check(graph->prepare(std::move(d),128,nullptr,err),"Prepare stereo Scene");
        check(e.installSpatialGraph(graph,e.getRoutingRevision(),err),"Install stereo Scene");
        if(pcm) avr::VirtualAvrInputTestAccess::feed(e.virtualAvrInput,pcm);
        Buffer in(2,128),out(2,128); in.clear();
        tick(e,in,out);
        if(pcm!=2) checkNear(out.getMagnitude(0,128),0,0,"Unsupported programme must stay silent");
        auto& m=e.getMeasurementSession();
        std::vector<float> signal(512,0.f); signal[32]=.125f;
        check(m.startMeasurementCapture(signal,0,0,0,1.f,[](MeasurementCaptureResult){},err,{0,-1},route),"Arm measurement");
        tick(e,in,out);
        check(e.getSpatialFault()==0,"Scene fault");
        const auto& dispatched=split?e.renderedOutputBlockView:out;
        check(dispatched.getNumChannels()==(int)r.outputChannels.size(),"Measurement output count");
        for(int n=0;n<128;n++)
        {
            checkNear(dispatched.getSample(0,n),n==32?.125:0,1e-6,"Isolated measurement marker");
            for(int i=1;i<dispatched.getNumChannels();++i)
                checkNear(dispatched.getSample(i,n),0,1e-6,"Programme leak");
        }
        m.cancelMeasurementCapture();
    }
};
}

namespace
{
using Access=CoreEngineTestAccess;

void defaultDevice()
{
    auto engine=Access::start();
    auto state=engine->captureAudioDeviceConfiguration();
    juce::String err;
    check(project_audio_devices::validate(state,err),"Valid device state");
    auto xml=juce::parseXML(state["primary"].toString());
    checkText(xml->getStringAttribute("audioOutputDeviceName"),"Bench","Default output");
    checkText(xml->getStringAttribute("audioDeviceOutChans"),"11","Resolved channels");
    checkNear(xml->getDoubleAttribute("audioDeviceRate"),48000,0,"Default rate");
    checkNear(xml->getIntAttribute("audioDeviceBufferSize"),128,0,"Default block");
    check(engine->resetAudioDeviceConfiguration(err),"Disconnect");
    auto none=engine->captureAudioDeviceConfiguration();
    check(engine->restoreAudioDeviceConfiguration(state,err),"Restore default");
    check(engine->getDeviceManager().getCurrentAudioDevice()!=nullptr,"Restore resolved output");
    check(engine->restoreAudioDeviceConfiguration(none,err),"Restore disconnect");
    check(engine->getDeviceManager().getCurrentAudioDevice()==nullptr,"Disconnected must stay disconnected");
}

struct Session
{
    explicit Session(std::shared_ptr<Rig> r,const juce::String& saved={},int width=2) : rig(std::move(r))
    {
        auto added=std::make_unique<OnlyDummy>(width,rig);
        type=added.get();
        engine.getDeviceManager().addAudioDeviceType(std::move(added));
        started=engine.initialise(error,saved,{},0);
        check(engine.getDeviceManager().getAvailableDeviceTypes().size()==1,"Refusing non-dummy device");
    }
    juce::String device()
    {
        const auto* d=engine.getDeviceManager().getCurrentAudioDevice();
        return d?d->getName():juce::String();
    }
    std::shared_ptr<Rig> rig;
    AudioEngine engine;
    OnlyDummy* type=nullptr;
    juce::String error;
    bool started=false;
};

std::shared_ptr<Rig> desk(juce::StringArray names,int standard,juce::Array<double> rates={48000.})
{
    auto rig=std::make_shared<Rig>();
    rig->names=std::move(names); rig->standard=standard; rig->rates=std::move(rates);
    return rig;
}

// What the app settings keep. Without a choice every start follows the system default.
void unchosenDefault(juce::Array<double> rates)
{
    juce::String saved,err;
    juce::var project;
    {
        Session first(desk({"Built-in","AirPods"},1,rates));
        checkText(first.device(),"AirPods","System default");
        checkNear(first.engine.getCurrentOutputSampleRate(),48000,0,"Rate of the default device");
        saved=first.engine.serialiseDeviceState();
        checkText(saved,{},"Settings after a default start");
        project=first.engine.captureAudioDeviceConfiguration();
        checkText(juce::parseXML(project["primary"].toString())->getStringAttribute("audioOutputDeviceName"),"AirPods","Project device");
        // Reopening the device that is already in use is not a choice either.
        check(first.engine.requestDeviceRecovery(),"Reconnect");
        Access::service(first.engine);
        checkText(first.device(),"AirPods","Reconnected default");
        checkText(first.engine.serialiseDeviceState(),{},"Settings after a reconnect");
        // The default disappears while the app runs. A project saved now still names it.
        const auto same=[&](const char* when){
            checkText(juce::JSON::toString(first.engine.captureAudioDeviceConfiguration()),juce::JSON::toString(project),
                      std::string("Project device ")+when);
        };
        same("after a reconnect");
        first.rig->names={"Built-in"}; first.rig->standard=0;
        first.type->changed();
        same("at the moment of the loss");
        Access::service(first.engine);
        same("while waiting");
        checkText(first.engine.serialiseDeviceState(),{},"Settings after the default disappeared");
        first.engine.requestDeviceRecovery(); Access::service(first.engine);
        check(first.engine.getDeviceRecoveryStatus().contains("AirPods"),"The missing default is named: "+first.engine.getDeviceRecoveryStatus().toStdString());
        same("after a failed attempt");
        first.rig->names={"Built-in","AirPods"};
        first.engine.requestDeviceRecovery(); Access::service(first.engine);
        checkText(first.device(),"AirPods","The default comes back in the same session");
        same("after its return");
        checkText(first.engine.serialiseDeviceState(),{},"Settings after its return");
        // Choosing the device that already plays changes the settings, not the project.
        auto setup=first.engine.getDeviceManager().getAudioDeviceSetup();
        setup.useDefaultInputChannels=setup.useDefaultOutputChannels=false;
        first.engine.getDeviceManager().closeAudioDevice(); // JUCE ignores a pick that changes nothing.
        check(first.engine.getDeviceManager().setAudioDeviceSetup(setup,true).isEmpty(),"Choose the running device");
        check(first.engine.serialiseDeviceState().contains("AirPods"),"A pick of the running device is a choice");
        Access::service(first.engine);
        same("after choosing it");
    }
    Session second(desk({"Built-in"},0,rates),saved);
    check(second.started,"Start without the former default: "+second.error.toStdString());
    checkText(second.device(),"Built-in","Current default");
    // A project names its device, so it must not open on another one.
    check(!second.engine.restoreAudioDeviceConfiguration(project,err) && err.contains("AirPods"),"Project device missing: "+err.toStdString());
    checkText(second.device(),"Built-in","Kept device");
    Session third(desk({"Built-in","AirPods"},0,rates));
    check(third.engine.restoreAudioDeviceConfiguration(project,err),"Project restore: "+err.toStdString());
    checkText(third.device(),"AirPods","Restored project device");
    check(third.engine.serialiseDeviceState().contains("AirPods"),"A device opened for a project is explicit");
}

void failedDefaultReopen()
{
    Session s(desk({"Built-in"},0));
    const auto project=juce::JSON::toString(s.engine.captureAudioDeviceConfiguration());
    s.rig->openError="busy";
    s.engine.requestDeviceRecovery(); Access::service(s.engine);
    checkText(s.device(),{},"Busy device");
    checkText(juce::JSON::toString(s.engine.captureAudioDeviceConfiguration()),project,"Project device while it is busy");
    for(int i=0;i<3;++i) Access::service(s.engine);
    check(s.engine.getDeviceRecoveryStatus().contains("Built-in"),"Still waiting for the device: "+s.engine.getDeviceRecoveryStatus().toStdString());
    s.rig->openError.clear();
    s.engine.requestDeviceRecovery(); Access::service(s.engine);
    checkText(s.device(),"Built-in","Released default device");
}

void chosenDevice()
{
    juce::String saved;
    {
        Session first(desk({"Built-in","AirPods"},0));
        auto setup=first.engine.getDeviceManager().getAudioDeviceSetup();
        setup.outputDeviceName=setup.inputDeviceName="AirPods";
        check(first.engine.getDeviceManager().setAudioDeviceSetup(setup,true).isEmpty(),"Choose");
        saved=first.engine.serialiseDeviceState();
        checkText(juce::parseXML(saved)->getStringAttribute("audioOutputDeviceName"),"AirPods","Saved choice");
    }
    // Also a setup that an earlier build saved without being asked: it looks the
    // same as a choice, so it waits instead of moving the sound to another output.
    for(const auto& state:{saved,juce::String("<DEVICESETUP deviceType=\"OnlyDummy\" audioInputDeviceName=\"AirPods\" audioOutputDeviceName=\"AirPods\" "
        "audioDeviceRate=\"48000\" audioDeviceBufferSize=\"128\" audioDeviceInChans=\"11\" audioDeviceOutChans=\"11\"/>")})
    {
        Session second(desk({"Built-in"},0),state);
        checkText(second.device(),{},"A chosen device is not replaced");
        second.engine.requestDeviceRecovery(); Access::service(second.engine);
        check(second.engine.getDeviceRecoveryStatus().contains("AirPods"),"The missing device is named");
        check(second.engine.serialiseDeviceState().contains("AirPods"),"The choice is kept while it is missing");
        auto setup=second.engine.getDeviceManager().getAudioDeviceSetup();
        setup.outputDeviceName=setup.inputDeviceName="Built-in";
        setup.useDefaultOutputChannels=setup.useDefaultInputChannels=false;
        setup.outputChannels=setup.inputChannels=juce::BigInteger(3);
        check(second.engine.getDeviceManager().setAudioDeviceSetup(setup,true).isEmpty(),"Pick the other output");
        Access::service(second.engine);
        checkText(second.device(),"Built-in","One pick ends the wait");
        checkText(juce::parseXML(second.engine.serialiseDeviceState())->getStringAttribute("audioOutputDeviceName"),"Built-in","New choice");
    }
}

void fallbackRate()
{
    auto rig=desk({"Interface","Built-in"},0,{44100.,48000.});
    Session s(rig,"<DEVICESETUP deviceType=\"OnlyDummy\" audioOutputDeviceName=\"Interface\" "
                  "audioDeviceRate=\"48000\" audioDeviceInChans=\"0\" audioDeviceOutChans=\"11\"/>");
    auto& m=s.engine.getDeviceManager();
    check(s.started && s.device()=="Interface","Open chosen interface");
    rig->names={"Built-in"};
    s.type->changed();
    checkText(s.device(),"Built-in","Temporary default");
    checkNear(s.engine.getCurrentOutputSampleRate(),44100,0,"Fallback starts at 44.1 kHz");
    bool entered=false;
    rig->onNextOpen=[&]{
        entered=true;
        Access::service(s.engine);
        checkText(s.device(),"Built-in","Recovery closed the fallback during open");
    };
    Access::correctRate(s.engine);
    check(entered,"Rate correction did not exercise nested recovery");
    checkNear(s.engine.getCurrentOutputSampleRate(),48000,0,"Automatic rate correction");
    const auto saved=m.createStateXml();
    check(saved && saved->getStringAttribute("audioOutputDeviceName")=="Interface","Rate correction changed JUCE choice");
    checkText(juce::parseXML(s.engine.serialiseDeviceState())->getStringAttribute("audioOutputDeviceName"),"Interface","Fallback saved");
    Access::service(s.engine);
    checkText(s.device(),{},"Unchosen fallback is not allowed to play");
    rig->names.add("Interface");
    s.engine.requestDeviceRecovery(); Access::service(s.engine);
    checkText(s.device(),"Interface","Reconnect original selection");
    checkNear(s.engine.getCurrentOutputSampleRate(),48000,0,"Reconnected rate");
}

void chosenRate()
{
    Session s(desk({"Interface"},0,{44100.,48000.}),
              "<DEVICESETUP deviceType=\"OnlyDummy\" audioOutputDeviceName=\"Interface\" "
              "audioDeviceRate=\"44100\" audioDeviceInChans=\"0\" audioDeviceOutChans=\"11\"/>");
    Access::service(s.engine);
    check(s.started && s.engine.isRoutingRestoreReady(),"Chosen device did not accept automatic correction");
    const auto xml=juce::parseXML(s.engine.serialiseDeviceState());
    check(xml && xml->getStringAttribute("audioOutputDeviceName")=="Interface"
          && xml->getIntAttribute("audioDeviceRate")==48000,"Rate policy lost on the selected device");
}

void startupChannelMask()
{
    for(const auto* mask:{"111111","100001"})
    {
        const auto saved=juce::String("<DEVICESETUP deviceType=\"OnlyDummy\" audioOutputDeviceName=\"Interface\" "
                                      "audioDeviceRate=\"48000\" audioDeviceInChans=\"0\" audioDeviceOutChans=\"")+mask+"\"/>";
        Session s(desk({"Interface"},0),saved,2);
        check(s.started && !s.engine.isRoutingRestoreReady(),"Driver shrink was accepted at startup");
        const auto checkMask=[&]{
            const auto xml=juce::parseXML(s.engine.serialiseDeviceState());
            check(xml && xml->getStringAttribute("audioDeviceOutChans")==mask,"Saved output mask was truncated");
        };
        checkMask();
        s.engine.requestDeviceRecovery(); Access::service(s.engine);
        checkMask();
        s.type->width=6;
        s.engine.requestDeviceRecovery(); Access::service(s.engine);
        auto* device=s.engine.getDeviceManager().getCurrentAudioDevice();
        check(device && device->getActiveOutputChannels().toString(2)==mask,"Original ports did not recover");

        AuxOutputDeviceSink aux;
        isolate(aux.getDeviceManager(),2,desk({"Interface"},0));
        juce::String error;
        check(aux.initialise(error,saved,true),"Open clamped auxiliary device");
        aux.setEnabled(true);
        aux.syncDeviceTiming(48000,256,error);
        aux.serviceDeviceRecovery(juce::Time::getMillisecondCounterHiRes(),true,false);
        const auto snapshot=juce::parseXML(aux.serialiseDeviceState());
        check(!aux.isDeviceRecoveryReady() && snapshot && snapshot->getStringAttribute("audioDeviceOutChans")==mask,
              "Timing sync replaced the requested auxiliary ports");
    }
}

void primaryTimingMask(bool chosen)
{
    for(const auto* mask:{"111111","100001"})
    {
        if(!chosen && juce::String(mask)!="111111") continue;
        const auto saved=juce::String("<DEVICESETUP deviceType=\"OnlyDummy\" audioOutputDeviceName=\"Bench\" "
                                      "audioDeviceRate=\"48000\" audioDeviceBufferSize=\"128\" audioDeviceInChans=\"0\" audioDeviceOutChans=\"")+mask+"\"/>";
        Session session(desk({"Bench"},0),chosen?saved:juce::String(),6);
        auto& engine=session.engine;
        auto& manager=engine.getDeviceManager();
        check(session.started && engine.isRoutingRestoreReady(),"Initial primary not ready");
        auto& device=dynamic_cast<Dummy&>(*manager.getCurrentAudioDevice());
        const auto original=manager.createStateXml();
        const auto choice=engine.serialiseDeviceState();
        const auto project=engine.captureAudioDeviceConfiguration()["primary"].toString();
        checkText(device.output.toString(2),mask,"Initial primary ports");
        const int count=device.output.countNumberOfSetBits();
        device.width=2;
        if(count==2) device.rig->onNextOpen=[&]{ device.output=juce::BigInteger(3); };
        juce::String error;
        const bool accepted=engine.applyCommonOutputDeviceTiming(48000,256,error);
        check(device.block==256 && device.output==juce::BigInteger(3),"Driver did not clamp the primary ports");
        const auto preserved=[&]{
            const auto xml=manager.createStateXml();
            check(chosen ? xml && original && xml->toString()==original->toString() : !xml,"Buffer change replaced JUCE choice");
            checkText(engine.serialiseDeviceState(),choice,"Settings while waiting for primary ports");
            checkText(engine.captureAudioDeviceConfiguration()["primary"].toString(),project,"Project while waiting for primary ports");
            check(!engine.isRoutingRestoreReady() && engine.getActiveOutputChannelCount()==count,"Clamped primary was published");
        };
        preserved();
        check(!accepted && error.isNotEmpty(),"Silent primary port loss accepted");
        Access::service(engine);
        preserved();
        // A second timing request while clamped must not adopt the smaller setup.
        check(!engine.applyCommonOutputDeviceTiming(48000,256,error),"Retried timing adopted clamped ports");
        preserved();
        engine.requestDeviceRecovery(); Access::service(engine);
        check(engine.isRoutingRestoreReady() && manager.getCurrentAudioDevice()!=nullptr,"Primary did not recover");
        checkText(manager.getCurrentAudioDevice()->getActiveOutputChannels().toString(2),mask,"Recovered primary ports");
        check(engine.getCurrentOutputBufferSize()==128,"Recovery adopted the rejected buffer");
        int opens=0;
        auto& recovered=dynamic_cast<Dummy&>(*manager.getCurrentAudioDevice());
        recovered.onOpen=[&]{ ++opens; };
        check(engine.applyCommonOutputDeviceTiming(48000,256,error),"Valid primary buffer change");
        recovered.onOpen={};
        check(opens==1,"Saving the buffer reopened the driver twice");
        const auto committed=manager.createStateXml();
        check(committed && committed->getIntAttribute("audioDeviceBufferSize")==256
              && committed->getStringAttribute("audioDeviceOutChans")==mask,"Validated JUCE choice lost");
        Access::service(engine);
        const auto xml=juce::parseXML(engine.serialiseDeviceState());
        check(engine.isRoutingRestoreReady() && xml && xml->getIntAttribute("audioDeviceBufferSize")==256
              && xml->getStringAttribute("audioDeviceOutChans")==mask,"Validated primary timing lost");
    }
}

void primaryTimingAfterPick()
{
    auto engine=Access::start(6);
    auto& manager=engine->getDeviceManager();
    juce::String error;
    check(engine->applyCommonOutputDeviceTiming(48000,128,error) && !manager.createStateXml(),
          "Unchanged timing saved an unchosen device");
    auto setup=manager.getAudioDeviceSetup();
    setup.useDefaultOutputChannels=false;
    setup.outputChannels=juce::BigInteger(18); // Select ports 2 and 5 before the recovery timer runs.
    check(manager.setAudioDeviceSetup(setup,true).isEmpty(),"Select a new output pair");
    check(engine->applyCommonOutputDeviceTiming(48000,256,error),"Buffer change after explicit selection");
    Access::service(*engine);
    const auto saved=juce::parseXML(engine->serialiseDeviceState());
    check(saved && saved->getStringAttribute("audioDeviceOutChans")=="10010"
          && saved->getIntAttribute("audioDeviceBufferSize")==256,"Buffer change discarded a fresh choice");
}

void auxTimingMask(bool chosen)
{
    for(const auto* mask:{"111111","100001"})
    {
        if(!chosen && juce::String(mask)!="111111") continue;
        AuxOutputDeviceSink aux;
        auto& manager=aux.getDeviceManager();
        isolate(manager,6);
        const auto saved=juce::String("<DEVICESETUP deviceType=\"OnlyDummy\" audioOutputDeviceName=\"Bench\" "
                                      "audioDeviceRate=\"48000\" audioDeviceInChans=\"0\" audioDeviceOutChans=\"")+mask+"\"/>";
        juce::String error;
        check(aux.initialise(error,chosen?saved:juce::String(),true),"Initial six-port device");
        aux.setEnabled(true);
        const auto service=[&](bool force){return aux.serviceDeviceRecovery(juce::Time::getMillisecondCounterHiRes(),true,force);};
        service(false);
        auto& device=dynamic_cast<Dummy&>(*manager.getCurrentAudioDevice());
        checkText(device.getActiveOutputChannels().toString(2),mask,"Initial mask");
        const auto width=aux.getAssignedOutputChannelCount();
        // Only the next open clamps the ports. In the sparse case the driver
        // remaps them to the first pair, retaining the count but not the mask.
        device.width=2;
        if(width==2) device.rig->onNextOpen=[&]{ device.output=juce::BigInteger(3); };
        check(!aux.syncDeviceTiming(48000,256,error) && error.isNotEmpty(),"Silent port loss accepted");
        const auto preserved=[&]{
            const auto xml=manager.createStateXml();
            const auto snapshot=juce::parseXML(aux.serialiseDeviceState());
            check(chosen ? xml && xml->getStringAttribute("audioDeviceOutChans")==mask : !xml,"JUCE choice changed");
            check(snapshot && snapshot->getStringAttribute("audioDeviceOutChans")==mask,"Saved ports changed");
            check(!aux.isDeviceRecoveryReady() && aux.getAssignedOutputChannelCount()==width,"Unverified output published");
        };
        preserved();
        service(false);
        preserved();
        check(service(true),"Full-width auxiliary device did not recover");
        checkText(manager.getCurrentAudioDevice()->getActiveOutputChannels().toString(2),mask,"Recovered ports");
        check(aux.syncDeviceTiming(48000,256,error),"Valid buffer change");
        service(false);
        const auto snapshot=juce::parseXML(aux.serialiseDeviceState());
        check(aux.isDeviceRecoveryReady() && snapshot && snapshot->getIntAttribute("audioDeviceBufferSize")==256
              && snapshot->getStringAttribute("audioDeviceOutChans")==mask,"Validated timing lost");
    }
}

void defaultChannelMask()
{
    Session session(desk({"Bench"},0),{},6);
    auto& engine=session.engine;
    auto& manager=engine.getDeviceManager();
    Access::service(engine);
    auto& device=dynamic_cast<Dummy&>(*manager.getCurrentAudioDevice());
    device.width=2;
    auto setup=manager.getAudioDeviceSetup();
    setup.bufferSize=256;
    check(manager.setAudioDeviceSetup(setup,false).isEmpty() && device.output==juce::BigInteger(3),"Silent default shrink");
    Access::service(engine);
    const auto snapshot=juce::parseXML(engine.captureAudioDeviceConfiguration()["primary"].toString());
    check(!engine.isRoutingRestoreReady() && !manager.createStateXml() && snapshot
          && snapshot->getStringAttribute("audioDeviceOutChans")=="111111","Default recovery adopted the smaller mask");
    engine.requestDeviceRecovery(); Access::service(engine);
    check(engine.isRoutingRestoreReady() && engine.getActiveOutputChannelCount()==6 && !manager.createStateXml(),
          "Default recovery did not reopen the original six ports");
}

// The three driver types that a Windows start goes through, in JUCE's order.
struct WindowsStart
{
    explicit WindowsStart(const juce::StringArray& names,int standard,const juce::String& broken={},const juce::String& alsoBroken={})
    {
        for(const auto* driver:{"Windows Audio","Windows Audio (Exclusive Mode)","Windows Audio (Low Latency Mode)"})
        {
            auto rig=desk(names,standard);
            if(broken==driver||alsoBroken==driver) rig->openError="unsupported";
            manager.addAudioDeviceType(std::make_unique<OnlyDummy>(2,std::move(rig),driver));
        }
        error=openDefaultWindowsDevice(manager);
        recovery.start();
    }
    void expect(const juce::String& device,const juce::String& driver)
    {
        checkText(error,{},"Start "+driver.toStdString());
        check(manager.getCurrentAudioDevice()!=nullptr,"No device is open for "+driver.toStdString());
        checkText(manager.getCurrentAudioDevice()->getName(),device,"Default device");
        checkText(manager.getCurrentAudioDeviceType(),driver,"Driver type");
        const auto settings=recovery.createStateXml();
        checkText(settings?settings->toString():juce::String(),{},"Settings after a start without a choice");
        const auto project=recovery.createSnapshotXml();
        check(project!=nullptr&&project->getStringAttribute("audioOutputDeviceName")==device
              &&project->getStringAttribute("deviceType")==driver,"A project names the device");
    }
    juce::AudioDeviceManager manager;
    AudioDeviceRecovery recovery{manager};
    juce::String error;
};

void windowsStart()
{
    // JUCE itself pauses 1.5 s whenever it leaves an open driver type.
    WindowsStart({"Speakers","USB headset"},1).expect("USB headset","Windows Audio (Low Latency Mode)");
}

void windowsStartRefused()
{
    const juce::String low="Windows Audio (Low Latency Mode)",exclusive="Windows Audio (Exclusive Mode)";
    WindowsStart({"Speakers"},0,low).expect("Speakers",exclusive);
    WindowsStart({"Speakers"},0,low,exclusive).expect("Speakers","Windows Audio");
    WindowsStart none({},0);
    check(none.manager.getCurrentAudioDevice()==nullptr&&!none.recovery.createStateXml(),"No device is not a choice");
}

// The way back from a project to the unchosen default, with other states of that device.
void returnToDefault()
{
    const auto shown=[](Session& s){ return juce::JSON::toString(s.engine.captureAudioDeviceConfiguration()); };
    juce::var project;
    { Session other(desk({"Built-in","AirPods"},0)); project=other.engine.captureAudioDeviceConfiguration(); }
    juce::String err;
    {
        // Held by another application at that moment: it comes back later.
        Session s(desk({"Built-in","AirPods"},1));
        const auto prior=s.engine.captureAudioDeviceConfiguration(); const auto before=shown(s);
        check(s.engine.restoreAudioDeviceConfiguration(project,err),"Open");
        check(s.engine.serialiseDeviceState().contains("Built-in"),"The project device is explicit");
        s.rig->heldDevice="AirPods";
        check(!s.engine.restoreAudioDeviceConfiguration(prior,err,false) && err=="in use","Held: "+err.toStdString());
        checkText(shown(s),before,"Project device while it is held");
        s.rig->heldDevice.clear();
        s.engine.requestDeviceRecovery(); Access::service(s.engine);
        checkText(s.device(),"AirPods","Released default");
        checkText(s.engine.serialiseDeviceState(),{},"Settings after the release");
        checkText(shown(s),before,"Project device after the release");
        // A setup that did not change can still carry a choice that must go.
        check(s.engine.restoreAudioDeviceConfiguration(project,err)&&s.engine.restoreAudioDeviceConfiguration(prior,err),"Explicit way back");
        check(s.engine.serialiseDeviceState().contains("AirPods"),"Explicit");
        check(s.engine.restoreAudioDeviceConfiguration(prior,err,false),"Same setup without the choice");
        checkText(s.engine.serialiseDeviceState(),{},"Settings after taking back only the choice");
        checkText(s.device(),"AirPods","Device after taking back only the choice");
    }
    {
        // Missing, and its driver type has no device left while another type has one.
        Session s(desk({"AirPods"},0));
        auto other=desk({"Built-in"},0);
        s.engine.getDeviceManager().addAudioDeviceType(std::make_unique<OnlyDummy>(2,other,"Second driver"));
        const auto before=shown(s);
        s.rig->names.clear(); s.type->changed(); Access::service(s.engine);
        const auto prior=s.engine.captureAudioDeviceConfiguration();
        auto elsewhere=project.clone();
        elsewhere.getDynamicObject()->setProperty("primary",project["primary"].toString().replace("OnlyDummy","Second driver"));
        check(s.engine.restoreAudioDeviceConfiguration(elsewhere,err),"Open on the other driver: "+err.toStdString());
        checkText(s.device(),"Built-in","Project device");
        check(s.engine.restoreAudioDeviceConfiguration(prior,err,false,true),"Back to waiting: "+err.toStdString());
        checkText(s.device(),{},"Nothing opens instead");
        checkText(shown(s),before,"Project device while waiting");
        s.rig->names={"AirPods"};
        s.engine.requestDeviceRecovery(); Access::service(s.engine);
        checkText(s.device(),"AirPods","The default comes back: "+s.engine.getDeviceRecoveryStatus().toStdString());
        checkText(s.engine.getDeviceManager().getCurrentAudioDeviceType(),"OnlyDummy","Driver type");
        checkText(s.engine.serialiseDeviceState(),{},"Settings");
    }
    {
        // Nothing was open and nothing was chosen.
        Session s(desk({},0));
        const auto prior=s.engine.captureAudioDeviceConfiguration();
        s.rig->names={"Built-in","AirPods"};
        check(s.engine.restoreAudioDeviceConfiguration(project,err),"Open: "+err.toStdString());
        check(s.engine.restoreAudioDeviceConfiguration(prior,err,false,true),"Back: "+err.toStdString());
        checkText(s.engine.serialiseDeviceState(),{},"No device is not a chosen disconnect");
        // A disconnect that the user asked for stays one.
        check(s.engine.resetAudioDeviceConfiguration(err),"Disconnect");
        const auto none=s.engine.captureAudioDeviceConfiguration();
        check(s.engine.restoreAudioDeviceConfiguration(project,err)&&s.engine.restoreAudioDeviceConfiguration(none,err),"Back to the disconnect");
        checkText(s.device(),{},"Disconnected");
        Session next(desk({"Built-in"},0),s.engine.serialiseDeviceState());
        checkText(next.device(),{},"A chosen disconnect survives the next start");
    }
    // The settings text of a37cfa9 after it opened a project on the default device.
    Session old(desk({"Built-in"},0),"<DEVICESETUP audioInputDeviceName=\"\" audioOutputDeviceName=\"\" audioDeviceInChans=\"0\" audioDeviceOutChans=\"0\"/>");
    checkText(old.device(),"Built-in","Start with old settings that recorded no device");
    checkText(old.engine.serialiseDeviceState(),{},"Old settings");
}

// Back to a missing device after another one played with fewer channels and a larger
// buffer. The whole route and its running renderer return before the device does.
void returnToWideMissingDevice()
{
    using namespace xtc::spatial;
    Session s(desk({"AirPods"},0),{},6);
    auto& e=s.engine; auto& m=e.getDeviceManager();
    // Windows defaults to output only. Give this renderer its two input
    // ports explicitly while keeping the device an unchosen default.
    auto setup=m.getAudioDeviceSetup();
    setup.inputDeviceName="AirPods";
    setup.useDefaultInputChannels=false;
    setup.inputChannels=juce::BigInteger(3);
    check(m.setAudioDeviceSetup(setup,false).isEmpty(),"Open both physical inputs");
    Access::service(e);
    Access::service(e);
    check(!m.createStateXml(),"Input fixture must preserve default-device semantics");
    m.addAudioDeviceType(std::make_unique<OnlyDummy>(2,desk({"Built-in"},0),"Second driver"));
    juce::String err;
    auto r=e.getRoutingState();
    check(r.inputChannels.size()==2&&r.outputChannels.size()==6,"Two inputs and six outputs");
    r.inputChannels[1].dsp.gainDb=-3;
    for(int i=0;i<6;++i) { r.outputChannels[(size_t)i].speakerPosition=juce::String(i+1); r.outputChannels[(size_t)i].dsp.gainDb=-1.-i; }
    r.outputChannels[0].speakerPosition="FL"; r.outputChannels[1].speakerPosition="FR";
    check(e.setRoutingState(r,err),"Route: "+err.toStdString());
    SpatialGraphDesign d;
    d.sceneGraph=true; d.matrixInputs=2; d.physicalOutputs=6; d.virtualChannels=3;
    d.outputBindings=r.outputChannels; d.sceneSources=pcmScene(2,false);
    d.sceneBasis=makeLayout(LayoutKind::stereo); d.sceneBasis.channels.push_back({"LFE","LFE",0,0,1,true});
    auto& c=d.configuration;
    c.enabled=true; c.rendererMode=RendererMode::spatial; c.inputCount=2;
    c.stereoListening=c.explicitOutputRouting=true; c.destination=RenderDestination::speakers;
    c.spatialToVirtual.clear(); c.virtualToHardware.clear();
    auto f=std::make_shared<OutputMatrixFilters>();
    for(int i=0;i<6;++i)
    {
        c.spatialToVirtual.push_back({i,i,1.f}); c.virtualToHardware.push_back({i,i,1.f});
        f->c.push_back({i,i,{1.f}}); f->d.push_back({i,i,{1.f}});
        if(i<2) d.outputs.push_back({i,i,{1.f}});
    }
    d.outputFilters=f;
    auto graph=std::make_shared<SpatialGraph>();
    check(graph->prepare(std::move(d),128,nullptr,err),"Prepare: "+err.toStdString());
    Buffer in(2,128),out(6,128); in.clear(); std::fill_n(in.getWritePointer(0),128,.1f);
    const auto play=[&]{ for(int i=0;i<200;++i) { out.clear(); tick(e,in,out); } return out.getMagnitude(0,0,128); };
    check(e.installSpatialGraph(graph,e.getRoutingRevision(),err),"Install: "+err.toStdString());
    const auto level=play();
    check(level>.001f&&e.getSpatialFault()==0,"The renderer plays");
    const auto route=[&]{ return persistence::serialiseRoutingState(e.getRoutingState()); };
    const auto prior=e.captureAudioDeviceConfiguration(); const auto accepted=e.getAcceptedSpatialState(); const auto before=route();
    check(accepted.graph==graph,"Accepted renderer");

    s.rig->names.clear(); s.type->changed(); Access::service(e);
    checkText(s.device(),{},"Lost"); checkText(route(),before,"Route after the loss");
    auto elsewhere=prior.clone();
    elsewhere.getDynamicObject()->setProperty("primary","<DEVICESETUP deviceType=\"Second driver\" audioInputDeviceName=\"Built-in\" "
        "audioOutputDeviceName=\"Built-in\" audioDeviceRate=\"48000\" audioDeviceBufferSize=\"256\" audioDeviceInChans=\"1\" audioDeviceOutChans=\"11\"/>");
    check(e.restoreAudioDeviceConfiguration(elsewhere,err),"Other device: "+err.toStdString());
    check(e.getRoutingState().inputChannels.size()==1&&e.getRoutingState().outputChannels.size()==2,"Route of the other device");
    e.setSystemPresetMuted(true);
    check(e.restoreAudioDeviceConfiguration(prior,err,false,true),"Back: "+err.toStdString());
    check(e.setRoutingState(persistence::deserialiseRoutingState(before),err,{},true,accepted.graph,true,accepted.matrices),"Route back: "+err.toStdString());
    checkText(route(),before,"Route while waiting");
    check(e.getAcceptedSpatialState().graph==graph,"Renderer while waiting");
    e.setSystemPresetMuted(false);
    s.rig->names={"AirPods"};
    e.requestDeviceRecovery(); Access::service(e);
    checkText(s.device(),"AirPods","The device returns");
    checkText(route(),before,"Route after the return");
    checkNear(play(),level,1e-5,"Level after the return");
    check(e.getSpatialFault()==0&&e.getOutputMatrixFault()==0,"Renderer after the return");
    auto narrow=e.getRoutingState(); narrow.outputChannels.resize(2);
    check(e.setRoutingState(narrow,err,{},false,{},false)&&e.getRoutingState().outputChannels.size()==6,"An open device decides the width");
}

void topologyOfMissingDevice()
{
    using project_audio_devices::matchesTopology;
    const juce::String speakers("CoreAudio|Speakers|outputs:0,1,;"),gone("CoreAudio|unavailable;"),aux("CoreAudio|DAC|outputs:0,1,;");
    check(matchesTopology(speakers,speakers)&&matchesTopology(gone,speakers)&&matchesTopology(gone,gone),"Saved with or without the device");
    check(!matchesTopology(speakers,gone)&&!matchesTopology(speakers,aux),"A recorded device is still required");
    check(!matchesTopology("CoreAudio|Speakers|outputs:0,;",speakers),"A recorded channel choice is still required");
    check(!matchesTopology(gone,speakers+aux)&&!matchesTopology(gone+aux,speakers+speakers),"Other outputs are compared");
    const juce::String quiet("transport:common-clock-v1|block:128|presentation:0;"),timed("transport:common-clock-v1|block:512|presentation:900;");
    check(matchesTopology(gone+aux+quiet,speakers+aux+timed),"Timing without a device is not recorded");
    check(!matchesTopology(speakers+aux+quiet,speakers+aux+timed),"Recorded timing is still required");
}

void auxDefaultLost()
{
    auto rig=desk({"Bench"},0);
    auto engine=Access::start();
    Access::addSink(*engine,true,rig);
    const auto before=juce::JSON::toString(engine->captureAudioDeviceConfiguration());
    rig->openError="busy";
    engine->getAuxOutputDeviceManager(0).closeAudioDevice();
    engine->requestDeviceRecovery(); Access::service(*engine);
    check(engine->getAuxOutputDeviceManager(0).getCurrentAudioDevice()==nullptr,"Lost additional output");
    checkText(juce::JSON::toString(engine->captureAudioDeviceConfiguration()),before,"Project while an additional output is missing");
}

struct Panel
{
    explicit Panel(AudioEngine& e) : engine(e)
    {
        juce::PropertiesFile::Options options;
        options.applicationName="engine-test"; options.filenameSuffix="settings";
        options.folderName=folder.path.getFullPathName(); options.osxLibrarySubFolder="Application Support";
        options.doNotSave=true;
        properties.setStorageParameters(options);
        store=std::make_unique<AppStateStore>(properties,folder.path);
        view=std::make_unique<AudioDevicePanelComponent>(*store,engine);
    }
    juce::ComboBox& box(const char* id)
    {
        std::function<juce::Component*(juce::Component&)> search=[&](juce::Component& c)->juce::Component*{
            if(c.getComponentID()==id) return &c;
            for(auto* child:c.getChildren()) if(auto* found=search(*child)) return found;
            return nullptr;
        };
        auto* found=dynamic_cast<juce::ComboBox*>(search(*view));
        check(found!=nullptr,std::string("No box ")+id);
        return *found;
    }
    void pick(const char* id,const juce::String& text)
    {
        auto& b=box(id);
        for(int i=0;i<b.getNumItems();++i)
            if(b.getItemText(i).startsWith(text)) { b.setSelectedItemIndex(i,juce::sendNotificationSync); return; }
        throw Failure("No entry "+text.toStdString()+" in "+id);
    }
    bool shows(const juce::String& text)
    {
        std::function<bool(juce::Component&)> search=[&](juce::Component& c){
            if(auto* label=dynamic_cast<juce::Label*>(&c)) if(label->getText().contains(text)) return true;
            for(auto* child:c.getChildren()) if(search(*child)) return true;
            return false;
        };
        return search(*view);
    }
    ScopedFolder folder;
    juce::ApplicationProperties properties;
    std::unique_ptr<AppStateStore> store;
    AudioEngine& engine;
    std::unique_ptr<AudioDevicePanelComponent> view;
};

// A pick that the driver refuses goes back to what was there before, which may
// be the unchosen default or a device that is still missing.
void refusedPick()
{
    const juce::String away("<DEVICESETUP deviceType=\"OnlyDummy\" audioOutputDeviceName=\"AirPods\" audioInputDeviceName=\"AirPods\" "
        "audioDeviceRate=\"48000\" audioDeviceBufferSize=\"128\" audioDeviceInChans=\"11\" audioDeviceOutChans=\"11\"/>");
    for(const auto& saved:{juce::String(),away})
    {
        Session s(desk({"Built-in","Held"},0),saved);
        auto other=desk({"Other"},0); other->openError="unsupported";
        s.engine.getDeviceManager().addAudioDeviceType(std::make_unique<OnlyDummy>(2,other,"Second driver"));
        const auto settings=s.engine.serialiseDeviceState(),device=s.device();
        const auto project=juce::JSON::toString(s.engine.captureAudioDeviceConfiguration());
        Panel panel(s.engine);
        const auto unchanged=[&](const char* what){
            Access::service(s.engine);
            checkText(s.device(),device,std::string("Device after ")+what);
            checkText(s.engine.serialiseDeviceState(),settings,std::string("Choice after ")+what);
            checkText(panel.store->loadAudioDeviceStateXml(),settings,std::string("Settings after ")+what);
            checkText(juce::JSON::toString(s.engine.captureAudioDeviceConfiguration()),project,std::string("Project after ")+what);
        };
        s.rig->heldDevice="Held";
        panel.pick("audio-output-device","Held");
        check(panel.shows("in use"),"The refused output is reported");
        unchanged("a refused output");
        if(saved.isEmpty())
        {
            panel.pick("audio-input-device","Held");
            check(panel.shows("in use"),"The refused input is reported");
            unchanged("a refused input");
        }
        panel.pick("audio-driver-type","Second driver");
        check(panel.shows("unsupported"),"The refused driver type is reported");
        checkText(s.engine.getDeviceManager().getCurrentAudioDeviceType(),"OnlyDummy","Driver type");
        unchanged("a refused driver type");
        // The next pick that works is a choice.
        s.rig->heldDevice.clear();
        panel.pick("audio-output-device","Held");
        check(s.engine.serialiseDeviceState().contains("Held"),"An accepted pick is saved");
    }
}

void bufferMessage()
{
    const auto changed=juce::String::fromUTF8("버퍼 크기를 256 샘플로 바꿨지만"),refused=juce::String::fromUTF8("버퍼 크기를 바꾸지 못했습니다");
    auto held=desk({"Bench"},0),spare=desk({"Bench"},0);
    auto engine=Access::start(2);
    Access::addSink(*engine,true,spare);
    Access::addSink(*engine,true,held);
    Panel panel(*engine);
    held->openError="in use";
    panel.pick("audio-output-buffer-size","256");
    checkNear(engine->getCurrentOutputBufferSize(),256,0,"Primary buffer");
    check(panel.box("audio-output-buffer-size").getText().startsWith("256"),"Shown buffer");
    check(panel.shows(changed),"The changed buffer is reported as changed");
    check(!panel.shows(refused),"The changed buffer is reported as refused");
    check(panel.shows(juce::String::fromUTF8("추가 출력 장치 2")),"The output that did not follow is named");
    check(panel.store->loadAudioDeviceStateXml().contains("audioDeviceBufferSize=\"256\""),"The new buffer is saved");
    const auto aux=panel.store->loadAuxOutputDeviceStateXmls();
    check(aux.size()==2&&aux[0].contains("audioDeviceBufferSize=\"256\"")&&aux[1].contains("Bench"),"The additional outputs are saved");
    // All outputs follow: no message. A primary that refuses keeps the old text.
    held->openError.clear();
    engine->requestDeviceRecovery(); Access::service(*engine);
    panel.pick("audio-output-buffer-size","128");
    check(!panel.shows(refused)&&!panel.shows(juce::String::fromUTF8("바꿨지만")),"Nothing to report");
    dynamic_cast<Dummy&>(*engine->getDeviceManager().getCurrentAudioDevice()).rig->openError="driver error";
    panel.pick("audio-output-buffer-size","256");
    check(panel.shows(refused)&&panel.shows("driver error"),"A refused primary buffer");
}

// The preamp of a REW text without a measurement name must not get lost.
void rewPreampWithoutName()
{
    const juce::String header("Filter Settings file\n\nRoom EQ V5.31.3\nDated: 12 Mar 2026 21:14:05\n\n"),filter("Filter  1: ON  PK       Fc   60.00 Hz  Gain   6.00 dB  Q  1.410\n");
    const auto expect=[&](const juce::String& body,double gain,bool imported){
        const auto r=importRewEqText(header+body+filter);
        check(r.success,body.toStdString()+": "+r.error.toStdString());
        checkNear(r.config.gainDb,gain,1e-12,body.toStdString());
        check(r.importedPreamp==imported&&r.importedBandCount==1,"Bands or preamp flag: "+body.toStdString());
    };
    for(const double gain:{3.,.5,12.,-3.,0.})
    {
        const auto line="Preamp: "+juce::String(gain)+" dB\n";
        expect("Notes:\n\nEqualiser: Generic\n"+line,gain,true);
        expect("Notes:\n\nEqualizer: Generic\n\n"+line,gain,true);
        expect("Notes:\n\n"+line,gain,true);
        expect("Notes: left seat\nmoved the sofa: louder\n"+line,gain,true);
        expect(line,gain,true);
        // Closed notes: a positive value is a microphone gain, as before.
        expect("Notes:\n"+line+"\nEqualiser: Generic\nL Mar 12\n",gain>0?0:gain,gain<=0);
    }
    expect("Notes:\nPreamp: 30 dB\nEqualiser: Generic\nPreamp: 2 dB\n",2,true);
    expect("Notes:\nPreamp: 30 dB\nEqualiser: Generic\nPreamp: tube\n",0,false);
    expect("Notes:\nPreamp: tube\n",0,false);
    check(!importRewEqText(header+"Notes:\nPreamp: 30 dB\n"+filter).success,"An impossible preamp is refused, not dropped");
    // An "Equaliser:" line below the filters belongs to another export.
    const auto two=importRewEqText(header+"Notes:\nPreamp: 3 dB\n"+filter+header+"Equaliser: Generic\nFilter 1: ON PK Fc 90 Hz Gain 1 dB Q 1\n");
    check(two.success,"Two exports: "+two.error.toStdString());
    checkNear(two.config.gainDb,3,1e-12,"Two exports");
}

void blankSlot()
{
    auto engine=Access::start();
    Access::addSink(*engine,false);
    Access::addSink(*engine,true);
    Access::addSink(*engine,false);
    auto state=engine->captureAudioDeviceConfiguration();
    juce::String err;
    check(project_audio_devices::validate(state,err),"Saved blank aux rejected");
    auto slots=*state["auxiliary"].getArray();
    check(slots.size()==3,"Preserve slots");
    for(int i:{0,1,2})
    {
        auto xml=juce::parseXML(slots[i].toString());
        check(xml && xml->hasTagName("DEVICESETUP"),"Explicit aux setup");
        checkText(xml->getStringAttribute("audioOutputDeviceName"),i==1?"Bench":"","Output order");
    }
    slots.set(0,"");
    state.getDynamicObject()->setProperty("auxiliary",slots);
    check(project_audio_devices::validate(state,err),"Legacy empty aux rejected");
    check(engine->restoreAudioDeviceConfiguration(state,err),"Restore legacy blank");
    check(engine->getAuxOutputDeviceCount()==3,"Retain blank slots");
    slots.set(0,"<WRONG/>");
    state.getDynamicObject()->setProperty("auxiliary",slots);
    check(!project_audio_devices::validate(state,err),"Incorrect XML root accepted");
    slots.set(0,"  ");
    state.getDynamicObject()->setProperty("auxiliary",slots);
    check(!project_audio_devices::validate(state,err),"Whitespace XML accepted");
}

void auxReopen(bool common, int retire = 0)
{
    auto engine=Access::start(2,true);
    auto& e=*engine;
    auto& manager=e.getAuxOutputDeviceManager(0);
    auto setup=manager.getAudioDeviceSetup();
    setup.bufferSize=256;
    check(manager.setAudioDeviceSetup(setup,true).isEmpty(),"Set alternate aux block");
    auto& device=dynamic_cast<Dummy&>(*manager.getCurrentAudioDevice());
    auto& lock=e.getDeviceManager().getAudioCallbackLock();
    Buffer in(2,128),out(2,128); in.clear();
    bool called=false,ran=false;
    device.onOpen=[&]{
        called=true;
        if(retire==1) { e.removeAuxOutputDevice(0); return; }
        if(retire==2) { engine.reset(); return; }
        std::thread callback([&]{
            const juce::ScopedTryLock guard(lock);
            if(guard.isLocked())
            {
                tick(e,in,out);
                ran=true;
            }
        });
        callback.join();
    };
    juce::String err;
    if(common) check(e.applyCommonOutputDeviceTiming(48000,128,err)==(retire==0),"Apply timing");
    else e.handleOutputDeviceConfigurationChanged();
    if(retire!=0)
    {
        check(called && (!engine || e.getAuxOutputDeviceCount()==0),"Retired aux came back");
        return;
    }
    device.onOpen={};
    check(called && ran,"Primary callback excluded during aux open");
    check(device.block==128,"Aux timing not applied");
}

void fir(int path)
{
    ScopedFolder folder;
    auto file=folder.path.getChildFile("filter.wav");
    const bool shared=path==1 || path==3;
    const int length=path==4?1:2;
    Buffer taps(shared?2:1,length); taps.clear();
    const int ch=shared?1:0;
    if(shared) taps.setSample(0,0,.5f);
    taps.setSample(ch,0,.25f);
    if(length==2) taps.setSample(ch,1,-.125f);
    {
        std::unique_ptr<juce::OutputStream> stream=file.createOutputStream();
        juce::WavAudioFormat wav;
        auto writer=wav.createWriterFor(stream,juce::AudioFormatWriterOptions{}.withSampleRate(48000).withNumChannels(ch+1).withBitsPerSample(16));
        check(writer && writer->writeFromAudioSampleBuffer(taps,0,length),"Write test IR");
    }
    juce::AudioFormatManager formats; formats.registerBasicFormats();
    InputConvolutionConfig c{InputConvolutionMode::customFile,file.getFullPathName(),shared&&path!=3?1:-1};
    MonoConvolutionBlock m(formats,path==3?2:1,0);
    PhysicalResponseCalibration cal(formats);
    OutputChannelConfig o;
    o.speakerCalibration.enabled=true; o.speakerCalibration.convolution=c;
    Buffer x(1,128),y(path==3?2:1,128);
    x.clear(); x.setSample(0,0,.25f); y.clear();
    if(path==2)
    {
        cal.prepare(o,48000,128);
        check(cal.ready(o),"Calibration preparation");
        y.copyFrom(0,0,x,0,0,128);
        cal.process(y,128);
    }
    else
    {
        m.prepare(48000,128); m.setConfig(c);
        check(m.matchesLoadedConfig(c),"FIR preparation");
        m.process(x,y);
    }
    if(path==3) checkNear(y.getSample(0,0),.125,2e-5,"Matrix first row");
    checkNear(y.getSample(path==3?1:0,0),.0625,2e-5,"First FIR sample");
    checkNear(y.getSample(path==3?1:0,1),length==1?0:-.03125,2e-5,"Second FIR sample");
    if(path!=2)
    {
        c.filePath=folder.path.getChildFile("absent.wav").getFullPathName();
        m.setConfig(c); y.clear(); m.process(x,y);
        check(!m.hasActiveConvolution() && y.getMagnitude(0,128)==0,"Failed FIR must stay silent");
    }
}

void bypass()
{
    DesignedFilterSet f;
    f.effectiveGenerator=f.generatorSettings.kind; f.sampleRate=48000; f.filterLength=4096;
    for(auto& v:f.impulseResponses) v.assign(4096,0);
    f.impulseResponses[0][0]=f.impulseResponses[3][0]=.25f;
    for(int block:{127,128}) for(int count:{0,1,2,64})
    {
        StaticStftProcessor p;
        p.loadFilters(f); p.prepare(48000,block);
        check(p.hasFilters(),"Static FIR");
        Buffer in(2,block),out(2,block); in.clear();
        std::fill_n(in.getWritePointer(0),block,.25f);
        p.configureBypassForStagedInstall(true); p.setBypassed(false);
        for(int i=0;i<count;i++) p.process(in,out,1);
        p.setBypassed(true);
        for(int i=0;i<24;i++) p.process(in,out,1);
        check(p.isDirectBypassActive() && p.isPathSettled(),"Bypass did not settle after pre-roll "+std::to_string(count));
        checkNear(out.getSample(0,0),.25,1e-6,"Direct output");
        p.setBypassed(false);
        for(int i=0;i<64;i++) p.process(in,out,1);
        checkNear(out.getSample(0,0),.0625,1e-6,"Reactivated FIR");
    }
}

void slope()
{
    for(double db:{0.,-6.,3.,-3.}) for(int hz:{40,80,160})
    {
        TrOutputProcessor p;
        ChannelDspConfig d; d.trSlope={true,80.,db,12.,-120.};
        p.prepare(48000,240); p.setConfig(true,d); p.reset();
        Buffer b(1,240);
        double input=0,output=0;
        for(int k=0;k<200;k++)
        {
            for(int n=0;n<240;n++)
            {
                const float v=(float)(.01*std::sin(juce::MathConstants<double>::twoPi*hz*(k*240+n)/48000));
                b.setSample(0,n,v);
                if(k>=100) input+=double(v)*v;
            }
            p.process(b,false);
            if(k>=100) for(int n=0;n<240;n++){double v=b.getSample(0,n);output+=v*v;}
        }
        const auto measured=10*std::log10(output/input);
        checkNear(measured,evaluateTrSlopeGainDbAtFrequency(d.trSlope,hz,48000),.5,
                  "TR at "+std::to_string(hz)+" Hz");
        checkNear(measured,makeTrSlopeResponse(d.trSlope,48000).gainDbAtFrequency(hz),.005,"Realised TR response");
    }
}

void slopeRange()
{
    for(const auto& c:std::array<TrSlopeShapingConfig,8>{{
        {true,63.,-4.5,8.,-30.},{true,210.,7.5,5.,-15.},{true,1250.,-11.,4.,-36.},
        {true,100.,12.,0.,-18.},{true,37.,-36.,9.,-60.},{true,169.,-120.,12.,-120.},
        {true,9300.,-18.,6.,-36.},{true,16000.,2.5,12.,-120.}}})
    {
        const auto filter=makeTrSlopeResponse(c,48000);
        checkNear(filter.gainDbAtFrequency(c.pivotFrequencyHz),0,1e-5,"TR pivot");
        for(int i=0;i<=960;++i)
        {
            const double hz=20*std::pow(800.,i/960.);
            const double db=filter.gainDbAtFrequency(hz);
            check(db<=c.maxBoostDb+.1,"TR above boost limit");
            const double octaves=std::log2(hz/c.pivotFrequencyHz);
            if(std::min(std::abs(octaves-c.maxBoostDb/c.slopeDbPerOct),
                        std::abs(octaves-c.minCutDb/c.slopeDbPerOct))>=.5)
                checkNear(db,std::clamp(c.slopeDbPerOct*octaves,c.minCutDb,c.maxBoostDb),.5,"TR in-band error");
        }
    }
    for(bool enabled:{false,true})
    {
        ChannelDspConfig d; d.trSlope={enabled,80.,enabled?0.:-9.,12.,-120.};
        TrOutputProcessor p; p.prepare(48000,128); p.setConfig(true,d);
        Buffer b(1,128);
        for(int n=0;n<128;++n) b.setSample(0,n,n==0?-0.f:std::sin(.2f*n));
        Buffer original(b); p.process(b);
        check(std::memcmp(b.getReadPointer(0),original.getReadPointer(0),128*sizeof(float))==0,"TR identity bits");
    }
}

// A project saved without an input has nothing to calibrate. Opening it must not be
// treated like a broken filter.
void silentRms()
{
    using namespace xtc::spatial;
    SpatialGraphDesign g;
    g.matrixInputs=1; g.physicalOutputs=g.virtualChannels=2;
    g.configuration.fixedRmsGain=true;
    g.outputBindings.resize(2);
    for(int i=0;i<2;++i) { g.outputBindings[(size_t)i].role=OutputRole::speaker; g.outputBindings[(size_t)i].speakerPosition=i?"FR":"FL"; }
    std::atomic<bool> cancelled{false};
    auto rms=calculateFixedRms(g,{},nullptr,g.outputBindings,{},cancelled);
    check(rms.error.isNotEmpty()&&rms.silentReference,"No source must be reported as a silent reference");
    g.upmix={{0,0,{std::numeric_limits<float>::quiet_NaN()}}};
    rms=calculateFixedRms(g,{},nullptr,g.outputBindings,{},cancelled);
    check(rms.error.isNotEmpty()&&!rms.silentReference,"A broken filter must stay a failure");
}

void sceneRms(bool moving)
{
    using namespace xtc::spatial;
    SpatialGraphDesign g;
    g.sceneGraph=true; g.matrixInputs=1; g.physicalOutputs=3; g.virtualChannels=2;
    auto& c=g.configuration;
    c.fixedRmsGain=c.rawHeadphoneEqEnabled=c.postEq.enabled=true;
    c.destination=RenderDestination::headphones;
    c.postEq.linked=false;
    g.postEqFilters[1].push_back({.5});
    g.postEqFilters[2].push_back({.25});
    g.outputBindings.resize(3);
    for(int i=0;i<2;++i)
    {
        g.outputBindings[(size_t)i].role=OutputRole::headphone;
        g.outputBindings[(size_t)i].speakerPosition=i?"HPR":"HPL";
    }
    g.outputBindings[2].speakerPosition="FL";
    g.outputBindings[2].endpoint.bassSupport=true;
    g.upmix={{0,0,{1.f}}};
    g.outputs={{0,0,{1.f}},{0,1,{1.f}}};
    if(moving)
    {
        g.sceneSources.push_back({"Object",0,SceneSourceKind::object,{0,0,1},1,0});
        g.outputs.push_back({1,2,{4.f}});
    }
    else g.outputs.push_back({0,2,{1.f}});
    std::atomic<bool> cancelled{false};
    const auto rms=calculateFixedRms(g,{},nullptr,g.outputBindings,{},cancelled);
    check(rms.error.isEmpty(),rms.error.toStdString());
    const double energy=.5*.5+.25*.25+(moving?0.:1.);
    const double makeup=-10*std::log10(energy);
    checkNear(rms.gainDb,makeup,1e-5,"Headphone pair and independent bass energy");
    if(moving) checkNear(rms.maximumTransferDb,20*std::log10(4.)+makeup,1e-5,"Moving bass bound");
    if(moving) return;

    // A duplicate label must not turn a third channel into another ear.
    g.outputBindings[2]=g.outputBindings[0];
    auto duplicate=calculateFixedRms(g,{},nullptr,g.outputBindings,{},cancelled);
    checkNear(duplicate.gainDb,makeup,1e-5,"Duplicate HPL");
    g.outputBindings[2]=g.outputBindings[1];
    duplicate=calculateFixedRms(g,{},nullptr,g.outputBindings,{},cancelled);
    checkNear(duplicate.gainDb,makeup,1e-5,"Duplicate HPR");

    g.outputBindings.resize(2); g.physicalOutputs=2;
    for(auto& o:g.outputBindings) o.role=OutputRole::speaker;
    g.outputBindings[0].speakerPosition="FR"; g.outputBindings[1].speakerPosition="FL";
    g.outputs={{0,0,{2.f}},{0,1,{1.f}}};
    const auto fallback=calculateFixedRms(g,{},nullptr,g.outputBindings,{},cancelled);
    checkNear(fallback.gainDb,-10*std::log10(.5),1e-5,"Reversed FR/FL fallback");
    c.destination=RenderDestination::speakers;
    const auto speakers=calculateFixedRms(g,{},nullptr,g.outputBindings,{},cancelled);
    checkNear(speakers.gainDb,-10*std::log10(5.),1e-5,"Speaker mode must skip ear EQ");
}

juce::var trRoute(const ChannelDspConfig& dsp,bool legacy)
{
    RoutingState r;
    r.outputChannels.resize(1);
    r.outputChannels[0].role=OutputRole::tr;
    r.outputChannels[0].dsp=dsp;
    auto value=juce::JSON::parse(persistence::serialiseRoutingState(r));
    if(legacy) value["outputs"][0]["dsp"]["trSlope"].getDynamicObject()->removeProperty("responseLawVersion");
    return value;
}

void migratedSlope(double slope,bool compress)
{
    ChannelDspConfig d;
    d.trSlope={true,80.,slope,12.,-120.};
    d.trDeviceGainDb=-7.;
    d.trCompressor.enabled=compress;
    d.trCompressor.thresholdDb=-35;
    const auto old=juce::JSON::toString(trRoute(d,true));
    auto r=persistence::deserialiseRoutingState(old);
    check(r.outputChannels.size()==1,"Read old route");
    const auto& migrated=r.outputChannels[0].dsp;
    using Coeff=juce::dsp::IIR::Coefficients<float>;
    const auto gain=[&](double hz){return juce::Decibels::decibelsToGain((float)evaluateTrSlopeGainDbAtFrequency(d.trSlope,hz,48000));};
    juce::dsp::IIR::Filter<float> lo(Coeff::makeLowShelf(48000,80.f,.70710678f,gain(10)));
    juce::dsp::IIR::Filter<float> hi(Coeff::makeHighShelf(48000,80.f,.70710678f,gain(21600)));
    for(float amplitude:{.005f,.7f})
    {
        TrOutputProcessor p;
        p.prepare(48000,240); p.setConfig(true,migrated); p.reset();
        Buffer b(1,240);
        lo.reset(); hi.reset();
        double before=0,after=0,env=0;
        for(int k=0;k<300;k++)
        {
            for(int n=0;n<240;n++)
            {
                const float x=amplitude*std::sin(juce::MathConstants<double>::twoPi*(240*k+n)/600.);
                b.setSample(0,n,x);
                const double y=hi.processSample(lo.processSample(x));
                const double target=trCompressorReductionDb(20*std::log10(std::max(1.e-12,std::abs(y))),d.trCompressor);
                const double ms=target<env?d.trCompressor.attackMs:d.trCompressor.releaseMs;
                env=target+std::exp(-1./(48*ms))*(env-target);
                if(k>=200) before+=y*y*std::pow(10.,(env+d.trDeviceGainDb)/10.);
            }
            p.process(b);
            if(k>=200) for(int n=0;n<240;n++) after+=std::pow(b.getSample(0,n),2);
        }
        checkNear(10*std::log10(after/before),0,.1,"Pivot level change in dB");
    }
    const auto saved=persistence::serialiseRoutingState(r);
    check((int)juce::JSON::parse(saved)["outputs"][0]["dsp"]["trSlope"]["responseLawVersion"]==1,"Missing TR marker");
    auto twice=saved;
    for(int i=0;i<2;i++) twice=persistence::serialiseRoutingState(persistence::deserialiseRoutingState(twice));
    checkText(twice,saved,"Migration applied twice");
}

void migrationControls()
{
    using namespace xtc::persistence;
    ChannelDspConfig d;
    d.trDeviceGainDb=-7;
    for(bool enabled:{true,false})
    {
        d.trSlope={enabled,80.,enabled?0.:-6.,12.,-120.};
        const auto legacy=juce::JSON::toString(trRoute(d,true));
        RoutingState r;
        check(deserialiseCanonicalRoutingState(legacy,r) && r.outputChannels.at(0).dsp==d,"Inactive legacy TR");
    }
    d.trSlope={true,80.,-6.,12.,-120.};
    RoutingState r;
    auto fresh=trRoute(d,false);
    check(deserialiseCanonicalRoutingState(juce::JSON::toString(fresh),r) && r.outputChannels.at(0).dsp==d,"New TR changed");
    auto value=trRoute(d,true);
    check(deserialiseCanonicalRoutingState(juce::JSON::toString(value),r),"Legacy canonical route");
    checkNear(r.outputChannels.at(0).dsp.trDeviceGainDb,-25.2306,.1,"Legacy archive gain");
    auto disabled=trRoute(d,true);
    auto* output=disabled["outputs"][0].getDynamicObject();
    output->setProperty("outputRole",toPersistentString(OutputRole::none));
    output->setProperty("trOutputEnabled",false);
    const auto dormant=deserialiseRoutingState(juce::JSON::toString(disabled));
    check(dormant.outputChannels.at(0).dsp==r.outputChannels.at(0).dsp,"Excluded TR no longer matches its playback bank");
    auto preset=juce::var(new juce::DynamicObject());
    preset.getDynamicObject()->setProperty("name","Shaker");
    preset.getDynamicObject()->setProperty("state",value);
    auto presets=deserialiseRoutingPresets(juce::JSON::toString(juce::var(juce::Array<juce::var>{preset})));
    check(presets.at(0).outputChannels.at(0).dsp==r.outputChannels.at(0).dsp,"Preset and route disagree");
    auto slope=value["outputs"][0]["dsp"]["trSlope"];
    slope.getDynamicObject()->setProperty("responseLawVersion",2);
    check(!deserialiseCanonicalRoutingState(juce::JSON::toString(value),r),"Future schema accepted");
    slope.getDynamicObject()->removeProperty("responseLawVersion");
    slope.getDynamicObject()->setProperty("unknown",1);
    check(!deserialiseCanonicalRoutingState(juce::JSON::toString(value),r),"Unknown legacy field accepted");

    d.trDeviceGainDb=-59.;
    d.trCompressor.enabled=true;
    d.trCompressor.thresholdDb=-31.;
    const auto read=[&]{return deserialiseRoutingState(juce::JSON::toString(trRoute(d,true))).outputChannels.at(0).dsp;};
    const auto low=read();
    checkNear(low.trDeviceGainDb,-60.,0,"Lower device limit");
    checkNear(low.gainDb+low.trDeviceGainDb,-77.2306,.1,"Residual TR cut");
    checkNear(low.trCompressor.thresholdDb,-30.,.1,"Detector tracks residual gain");
    d.trDeviceGainDb=12.; d.trSlope.slopeDbPerOct=3.;
    checkNear(read().trDeviceGainDb,12.,0,"Upper device limit");
    d.trDeviceGainDb=-9.; d.trCompressor.thresholdDb=-80.;
    check(read().trDeviceGainDb<=-9.,"Compressor threshold floor must not raise output");
}

void firstTrLevel(bool slopeEnabled)
{
    auto engine=Access::start();
    auto r=engine->getRoutingState();
    for(auto& out:r.outputChannels)
    {
        out.role=OutputRole::tr;
        out.source=OutputSourceSelect::programBusLeft;
        out.dsp.trSlope={slopeEnabled,80.,-6.,12.,-120.};
    }
    r.outputChannels[0].dsp.trDeviceGainDb=-40;
    juce::String error;
    check(engine->setRoutingState(r,error),"Set TR pair");
    Buffer input(2,128),output(2,128);
    input.clear();
    for(int i=0;i<128;i++) input.setSample(0,i,.1f*std::sin(juce::MathConstants<double>::twoPi*i/600.));
    tick(*engine,input,output);
    const auto reference=output.getMagnitude(1,0,128);
    check(reference>1.e-7f,"Silent TR reference");
    checkNear(20*std::log10(output.getMagnitude(0,0,128)/reference),-40.,.01,"First TR block device trim");
    if(!slopeEnabled)
    {
        TrOutputProcessor tr;
        tr.prepare(48000,128);
        auto dsp=r.outputChannels[0].dsp;
        tr.setConfig(true,dsp);
        Buffer mono(1,128);
        std::fill_n(mono.getWritePointer(0),128,1.f);
        tr.process(mono);
        for(int n=0;n<128;++n) checkNear(mono.getSample(0,n),.01,1.e-7,"First sample and block at -40 dB");
        dsp.trDeviceGainDb=0;
        tr.setConfig(true,dsp);
        std::fill_n(mono.getWritePointer(0),128,1.f);
        tr.process(mono);
        check(mono.getSample(0,0)>.01f && mono.getSample(0,127)<1.f,"Live gain no longer smoothed");
    }
}

enum class XtcStop { clear, suppress, source, mode, bypass, stalePublication };

void xtcReplacement(XtcStop stop,bool staticBypassed=false)
{
    using namespace xtc::spatial;
    auto engine=Access::start();
    auto& e=*engine;
    juce::String err;
    auto r=e.getRoutingState();
    r.outputChannels[0].speakerPosition="FL"; r.outputChannels[1].speakerPosition="FR";
    check(e.setRoutingState(r,err),"Stereo route");
    const auto prepare=[&](float gain)
    {
        DesignedFilterSet f;
        f.effectiveGenerator=f.generatorSettings.kind; f.sampleRate=48000; f.filterLength=4096;
        for(auto& v:f.impulseResponses) v.assign(4096,0);
        f.impulseResponses[0][0]=f.impulseResponses[3][0]=gain;
        return e.prepareStaticFilterInstall(f);
    };
    const auto scene=[&](float gain)
    {
        SpatialGraphDesign d;
        d.sceneGraph=true; d.matrixInputs=2; d.physicalOutputs=2; d.virtualChannels=3;
        d.outputBindings=r.outputChannels; d.sceneSources=pcmScene(2,false);
        d.sceneBasis=makeLayout(LayoutKind::stereo);
        d.sceneBasis.channels.push_back({"LFE","LFE",0,0,1,true});
        d.physicalXtc=e.getRendererXtcCoefficients();
        auto& c=d.configuration;
        c.enabled=c.rawBrirPlayback=c.explicitOutputRouting=true;
        c.rendererMode=RendererMode::xtcOnly; c.inputCount=2; c.destination=RenderDestination::speakers;
        c.spatialToVirtual.clear(); c.virtualToHardware.clear();
        auto f=std::make_shared<OutputMatrixFilters>();
        for(int i=0;i<2;i++)
        {
            c.spatialToVirtual.push_back({i,i,1.f}); c.virtualToHardware.push_back({i,i,1.f});
            f->c.push_back({i,i,{1.f}}); f->d.push_back({i,i,{1.f}});
            d.outputs.push_back({i,i,{gain}});
        }
        d.outputFilters=f;
        auto graph=std::make_shared<SpatialGraph>();
        if(!graph->prepare(std::move(d),128,nullptr,err)) throw std::runtime_error(err.toStdString());
        return graph;
    };
    check(e.installPreparedStaticFilters(prepare(.5f),staticBypassed),"Initial bank");
    check(e.installSpatialGraph(scene(.5f),e.getRoutingRevision(),err),"Publish first Scene");
    Buffer in(2,128),out(2,128); in.clear();
    std::fill_n(in.getWritePointer(0),128,.125f);
    auto block=[&]{tick(e,in,out);return out.getMagnitude(0,128);};
    for(int k=0;k<96;k++) block();
    const float baseline=block();
    check(baseline>.001f,"Initial Scene is silent");
    auto replace=[&](float gain){
        std::uint64_t id=0;
        check(e.installPreparedStaticFiltersWithActiveCrossfade(prepare(gain),e.isXtcBypassed(),id)
            ==AudioEngine::ActiveStaticFilterInstallResult::installed,"Install active XTC");
    };
    auto stale=scene(.5f);
    auto prepared=prepare(.25f);
    float minimum=baseline;
    std::thread render([&]{for(int i=0;i<64;i++) minimum=std::min(minimum,block());});
    std::uint64_t id=0;
    const auto installed=e.installPreparedStaticFiltersWithActiveCrossfade(prepared,e.isXtcBypassed(),id);
    render.join();
    check(installed==AudioEngine::ActiveStaticFilterInstallResult::installed,"Install concurrent XTC");
    checkNear(minimum,baseline,1.e-5,"Concurrent Scene continuity");
    for(int k=0;k<64;k++) checkNear(block(),baseline,1.e-5,"Accepted XTC while rebuilding");
    replace(.75f);
    checkNear(block(),baseline,1.e-5,"Superseded design");
    if(stop==XtcStop::stalePublication)
    {
        if(e.installSpatialGraph(stale,e.getRoutingRevision(),err))
            checkNear(block(),0,0,"Old bank incorrectly accepted on a different Scene");
        return;
    }
    check(e.installSpatialGraph(scene(.75f),e.getRoutingRevision(),err),"Publish replacement Scene");
    for(int k=0;k<96;k++) block();
    checkNear(block(),baseline*1.5,1.e-5,"New Scene level");
    replace(.25f);
    checkNear(block(),baseline*1.5,1.e-5,"Second outgoing Scene");
    switch(stop)
    {
        case XtcStop::clear: e.clearFilters(); break;
        case XtcStop::suppress: e.setSpeakerOutputSuppressed(true); break;
        case XtcStop::source: Access::switchToPhysical(e); break;
        case XtcStop::mode: check(e.disableSpatialGraph(),"Disable Scene"); break;
        case XtcStop::bypass: e.setXtcBypassed(true); break;
        case XtcStop::stalePublication: break;
    }
    checkNear(block(),0,0,"Stop must silence stale Scene");
    if(stop==XtcStop::suppress)
    {
        e.setSpeakerOutputSuppressed(false);
        replace(.625f);
        checkNear(block(),0,0,"Replacement re-authorised a suppressed Scene");
    }
}

const Suite suite { "engine", {
    {"TR-old-cut",[]{migratedSlope(-6,false);}},
    {"TR-old-boost",[]{migratedSlope(3,false);}},
    {"TR-comp-cut",[]{migratedSlope(-6,true);}},
    {"TR-comp-boost",[]{migratedSlope(3,true);}},
    {"TR-controls",migrationControls},
    {"TR-first-level",[]{firstTrLevel(true);}},
    {"TR-first-level-flat",[]{firstTrLevel(false);}},
    {"XTC-replacement",[]{xtcReplacement(XtcStop::clear);}},
    {"XTC-static-bypassed",[]{xtcReplacement(XtcStop::clear,true);}},
    {"XTC-boundaries",[]{for(auto stop:{XtcStop::suppress,XtcStop::source,XtcStop::mode,XtcStop::bypass,XtcStop::stalePublication}) xtcReplacement(stop);}},
    {"silent-rms",silentRms},
    {"scene-ear-rms",[]{ sceneRms(false); }},
    {"scene-ear-moving",[]{ sceneRms(true); }},
    {"F6-blank-aux",blankSlot},
    {"F5-default-device",defaultDevice},
    {"unchosen-default",[]{ unchosenDefault({48000.}); }},
    {"unchosen-default-44k",[]{ unchosenDefault({44100.,48000.}); }},
    {"default-reopen-fails",failedDefaultReopen},
    {"chosen-device",chosenDevice},
    {"fallback-rate",fallbackRate}, {"chosen-rate",chosenRate}, {"startup-channel-mask",startupChannelMask},
    {"common-buffer-reentry",Access::commonBufferReentry},
    {"reset-primary-shutdown",[]{Access::resetReentry(false,false);}},
    {"restore-primary-shutdown",[]{Access::resetReentry(true,false);}},
    {"reset-aux-shutdown",[]{Access::resetReentry(false,true);}},
    {"primary-timing-mask",[]{primaryTimingMask(true);}}, {"primary-default-mask",[]{primaryTimingMask(false);}},
    {"primary-timing-after-pick",primaryTimingAfterPick},
    {"capture-during-install",Access::captureDuringInstall},
    {"aux-timing-mask",[]{auxTimingMask(true);}}, {"aux-default-mask",[]{auxTimingMask(false);}},
    {"default-channel-mask",defaultChannelMask},
    {"windows-start",windowsStart}, {"windows-start-refused",windowsStartRefused},
    {"return-to-default",returnToDefault}, {"return-to-wide-missing",returnToWideMissingDevice}, {"missing-topology",topologyOfMissingDevice}, {"aux-default-lost",auxDefaultLost},
    {"refused-pick",refusedPick}, {"buffer-message",bufferMessage}, {"rew-preamp-without-name",rewPreampWithoutName},
    {"aux-refuses-layout",[]{ Access::auxRefusal(false); }},
    {"aux-refuses-buffer",[]{ Access::auxRefusal(true); }},
    {"F1-matrix",[]{ Access::matrix(true); Access::matrix(false); }},
    {"F2-mono",[]{ fir(0); }}, {"F2-shared",[]{ fir(1); }}, {"F2-calibration",[]{ fir(2); }},
    {"F2-input-matrix",[]{ fir(3); }}, {"F2-single",[]{ fir(4); }},
    {"F3-slope",slope}, {"F3-range",slopeRange},
    {"F7-remove",[]{ auxReopen(false,1); }}, {"F7-shutdown",[]{ auxReopen(true,2); }},
    {"recovery-remove",[]{Access::recoveryReentry(false,false);}},
    {"recovery-shutdown",[]{Access::recoveryReentry(true,false);}},
    {"recovery-primary-shutdown",[]{Access::recoveryReentry(true,true);}},
    {"recovery-sync-shutdown",Access::recoverySyncShutdown},
    {"changed-ports",Access::changedPorts},
    {"F7-reopen",[]{ auxReopen(false); }}, {"F7-common",[]{ auxReopen(true); }},
    {"F7-unaffected-aux",Access::unaffectedSink},
    {"F10-aux-marker",[]{ Access::measurement(0,MeasurementSignalRoute::processorCorrectedOutput,true); }},
    {"F9-warm-bypass",bypass},
    {"F10-output",[]{ Access::measurement(0,MeasurementSignalRoute::processorOutput); }},
    {"F10-corrected",[]{ Access::measurement(0,MeasurementSignalRoute::processorCorrectedOutput); }},
    {"F10-programme",[]{ for(int n:{1,2}) Access::measurement(n,MeasurementSignalRoute::processorOutput); }}
} };
}
