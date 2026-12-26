// SPDX-License-Identifier: AGPL-3.0-only
#include "AppTest.h"
#include "Audio/Engine/AudioEngine.h"
#include "Audio/Loopback/CoreAudioTapPolicy.h"
#include "Audio/VirtualAvr/AvrDecode.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <thread>

using namespace sparc::test;
using namespace xtc;

namespace xtc
{
struct WasapiLoopbackCaptureTestAccess
{
    static void arm(WasapiLoopbackCapture& c,int channels=2)
    {
        c.resetRing();
        c.requested=true;
        c.runningSampleRate=48000;
        c.sourceChannelCount=channels;
        c.lastKnownSourceChannelCount=channels;
        c.setCaptureRunning(true);
        c.effectiveTargetLatencyMs=5;
    }
    static void playback()
    {
        WasapiLoopbackCapture c;
        arm(c);
        juce::AudioBuffer<float> out(2,128);
        std::array<float,128*2> pcm;
        pcm.fill(.25f);
        c.writeFrameIndex=c.ringCapacityFrames-192;
        c.requestReadReprime();
        auto push=[&]{c.pushExternalAudioBlock(nullptr,2,128,true,pcm.data());};
        push();push();c.readInto(out,128);
        check(c.getDiagnostics().priming && !c.measurementStreamReady(),"Need packet and callback lookahead");
        push();c.readInto(out,128);
        checkNear(out.getSample(1,0),.25,1.e-6,"Ring wrap");
        check(c.measurementStreamReady(),"Full block");
        for(int k=0;k<6;k++)c.readInto(out,128);
        check(c.getDiagnostics().idle && !c.measurementStreamReady(),"Idle continuity");
        pcm.fill(-.25f);
        push();push();push();c.readInto(out,128);
        check(out.getSample(0,127)<-.24f,"Replayed previous packet");
        for(int k=0;k<50;k++)push();
        c.readInto(out,128);
        check(c.getDiagnostics().resyncCount==1 && out.getSample(0,0)==0,"Backlog recovery");
    }
    // The writer passes the reader while readInto() copies: the block then holds
    // samples of two ring generations and must not be played or measured.
    static void lapDuringCopy(int written)
    {
        constexpr int samples=60000,channels=16,margin=64;
        WasapiLoopbackCapture c;
        arm(c);
        c.sourceChannelCount=channels;
        for(auto& lane:c.ring) std::fill(lane.begin(),lane.end(),.125f);
        const std::uint64_t start=1000,filled=start+c.ringCapacityFrames-margin;
        c.writeFrameIndex=filled;
        c.readNeedsReprime=false;
        c.readPositionFrames=(double)start;
        juce::AudioBuffer<float> out(channels,samples);
        // Suspend the consumer before it validates the copied block. Join
        // the writer here so even a missing resync is a definitive failure.
        WasapiLoopbackCapture::WorkerTestHooks hooks;
        hooks.context=&written;
        hooks.beforeReadValidation=[](WasapiLoopbackCapture& capture,void* context){
            std::thread producer([&]{
                std::array<float,WasapiLoopbackCapture::maximumCapturedChannels> fresh{};
                for(int i=0;i<*static_cast<int*>(context);++i) capture.writeFrame(fresh,channels);
            });
            producer.join();
        };
        c.workerTestHooks=&hooks;
        c.readInto(out,samples);
        c.workerTestHooks=nullptr;
        check(c.writeFrameIndex.load()==filled+(std::uint64_t)written,"Writer did not finish during the read");
        const auto diagnostics=c.getDiagnostics();
        if(written>=margin)
        {
            check(out.getMagnitude(0,samples)==0,"A block of two ring generations was played");
            check(diagnostics.resyncCount==1 && diagnostics.priming,"Lapped reader not restarted");
            check(!c.measurementStreamReady(),"Lapped block offered to a measurement");
            c.readInto(out,128);
            check(out.getMagnitude(0,128)==0 && c.getDiagnostics().priming,"Old ring content after the restart");
        }
        else
        {
            check(out.getMagnitude(channels-1,0,samples)==.125f && out.getSample(0,samples-1)==.125f,"Intact block discarded");
            check(diagnostics.resyncCount==0 && c.measurementStreamReady(),"Intact block reported as lapped");
        }
    }
    static void overlap()
    {
        for(const int written:{63,64,65,4096}) lapDuringCopy(written);
    }
    static void stoppedFormat()
    {
        WasapiLoopbackCapture c;
        arm(c);
        c.lastKnownSourceChannelCount=6;
        c.sourceChannelCount=6;
        check(c.getCapturedChannelCount()==6,"Active tap format");
        const auto initial=c.getFormatGeneration();
        c.setCaptureRunning(false); // Worker noticed a format change before the control thread stopped it.
        const auto stopped=c.getFormatGeneration();
        c.setCaptureRunning(false);
        check(initial!=stopped && stopped==c.getFormatGeneration(),"Repeated stop changed the generation");
        check(c.getCapturedChannelCount()==0 && c.getDiagnostics().sourceChannels==0,"Stale capture format");
        check(c.getLastKnownCapturedChannelCount()==6,"Lost last known input width");
        c.sourceChannelCount=2;
        c.setCaptureRunning(true);
        check(stopped!=c.getFormatGeneration(),"Restart did not enable a fresh restore attempt");
        check(c.getCapturedChannelCount()==2,"New capture format");
    }
    static void native()
    {
        WasapiLoopbackCapture c;
        arm(c);c.requestedKind=WasapiSourceKind::measurementCapture;
        juce::AudioBuffer<float> out(2,240);
        c.noteMeasurementPacket(10,240,true,false);
        for(int i=0;i<240;i++)c.writeFrame({i/240.f,-i/240.f},2);
        c.readInto(out,240,true);
        check(c.measurementStreamReady() && out.getSample(1,239)==-239/240.f,"Native microphone samples");
        c.noteMeasurementPacket(255,240,true,false);
        check(!c.measurementStreamReady(),"Packet loss invalidates readiness");
    }
    static void stride()
    {
        WasapiLoopbackCapture c;
        arm(c);
        std::array<float,128*24> samples{};
        for(int n=0;n<128;n++)
        {
            samples[n*24]=.125f;
            samples[n*24+15]=-.25f;
            samples[n*24+1]=std::numeric_limits<float>::infinity();
        }
        c.sourceChannelCount=16;
        for(int k=0;k<4;k++) c.pushExternalAudioBlock(nullptr,24,128,true,samples.data());
        juce::AudioBuffer<float> out(16,128);
        c.readInto(out,128);
        check(out.getSample(0,120)==.125f && out.getSample(15,120)==-.25f && out.getSample(1,120)==0,"Wide stride or Inf");
    }
    static void silent()
    {
        WasapiLoopbackCapture c;
        arm(c);
        juce::AudioBuffer<float> out(2,128);
        c.readInto(out,128);
        check(c.getDiagnostics().idle && !c.measurementStreamReady(),"No packet is not a silent signal");
        std::array<float,256> zeros{};
        for(int k=0;k<4;k++)c.pushExternalAudioBlock(nullptr,2,128,true,zeros.data());
        c.readInto(out,128);
        check(!c.getDiagnostics().idle && c.getDiagnostics().capturedFrames==512
            && c.measurementStreamReady() && out.getMagnitude(0,128)==0,"Silence misreported as a lost device");
    }
#if JUCE_MAC
    static void multiple()
    {
        WasapiLoopbackCapture c;
        arm(c); c.sourceChannelCount=5;
        std::array<float,384> a{};
        std::array<float,256> b{};
        for(int n=0;n<128;++n)
        {
            a[n*3]=.125f; a[n*3+1]=-.125f; a[n*3+2]=.25f;
            b[n*2]=-.25f; b[n*2+1]=.5f;
        }
        struct List { UInt32 count; AudioBuffer buffers[2]; } input{2,{{3,sizeof a,a.data()},{2,sizeof b,b.data()}}};
        const auto mapped=capture_tap::map(*reinterpret_cast<AudioBufferList*>(&input),5);
        check(mapped.channels==5 && mapped.frames==128,"3+2 stream widths");
        for(int i=0;i<4;++i)c.pushExternalAudioBlock(mapped.data.data(),mapped.channels,mapped.frames,false,nullptr,mapped.stride.data());
        juce::AudioBuffer<float> out(5,128);
        c.readInto(out,128);
        const float expected[]{.125f,-.125f,.25f,-.25f,.5f};
        for(int i=0;i<5;i++)checkNear(out.getSample(i,93),expected[i],0,"5-lane reader");
    }
#endif
};

struct CaptureEngineTestAccess
{
    static void stoppedRouting()
    {
        AudioEngine engine;
        engine.inputSourceMode=(int)ProcessorInputSourceMode::wasapiSystemLoopback;
        engine.audioDeviceRunning=true;
        auto& capture=engine.loopbackCapture;
        WasapiLoopbackCaptureTestAccess::arm(capture);
        auto saved=engine.getRoutingState();
        saved.inputChannels.resize(6);
        saved.inputChannels[5].dsp.gainDb=-4.0;
        juce::String error;
        check(engine.isRoutingRestoreReady(),"Expected a live capture");
        const auto generation=engine.getRoutingRestoreGeneration();
        const auto revision=engine.getRoutingRevision();
        capture.stop(); // Producer lost after readiness, before the pending document is applied.
        check(!engine.setRoutingState(saved,error) && error.isNotEmpty() && engine.getRoutingRevision()==revision,
              "Stopped capture committed a stereo fallback");
        check(!engine.isRoutingRestoreReady() && generation!=engine.getRoutingRestoreGeneration(),
              "Capture stop did not invalidate the restore attempt");
        WasapiLoopbackCaptureTestAccess::arm(capture,6);
        check(engine.isRoutingRestoreReady() && engine.setRoutingState(saved,error),"Live multichannel restore failed");
        const auto installed=engine.getRoutingState();
        check(installed.inputChannels.size()==6,"Restored channel six was lost");
        checkNear(installed.inputChannels[5].dsp.gainDb,-4.0,0.0,"Channel six gain");
    }

    static void latency()
    {
        using namespace spatial;
        AudioEngine e;
        SpatialGraphDesign d;
        d.sceneGraph=true; d.matrixInputs=2; d.physicalOutputs=2; d.virtualChannels=3;
        d.outputBindings.resize(2); d.sceneSources=pcmScene(2,false);
        d.sceneBasis=makeLayout(LayoutKind::stereo);
        d.sceneBasis.channels.push_back({"LFE","LFE",0,0,1,true});
        d.referenceDelaySamples=32; d.targetReferenceSamples={32,400};
        auto& c=d.configuration;
        c.enabled=c.explicitOutputRouting=true;
        c.rendererMode=RendererMode::spatial;c.destination=RenderDestination::speakers;c.inputCount=2;
        c.stereoListening=true;c.spatialToVirtual.clear();c.virtualToHardware.clear();
        auto f=std::make_shared<OutputMatrixFilters>();
        for(int i=0;i<2;i++)
        {
            c.spatialToVirtual.push_back({i,i,1.f});c.virtualToHardware.push_back({i,i,1.f});
            f->c.push_back({i,i,{1.f}});f->d.push_back({i,i,{1.f}});
            d.outputs.push_back({i,i,{1.f}});
        }
        d.outputFilters=f;
        e.compiledRoutingPlan.outputChannels=d.outputBindings;
        e.callbackSampleRate=48000;e.callbackMaximumBlockSize=128;
        e.prepareProcessingObjects(48000,128);
        auto graph=std::make_shared<SpatialGraph>();
        juce::String error;
        if(!graph->prepare(std::move(d),128,nullptr,error)||!e.installSpatialGraph(graph,e.getRoutingRevision(),error))
            throw Failure(error.toStdString());
        juce::AudioBuffer<float> source(2,128);source.clear();
        e.renderSpatialGraph(source,128,false);
        auto diag=e.getRealtimeAudioDiagnostics();
        checkNear(diag.spatialLatencySamples,graph->displayedLatencySamples(),0,"Displayed total");
        checkNear(diag.spatialReferenceSamples,432,0,"Reference including BRIR lead");
    }
};
}

namespace
{
using Capture=WasapiLoopbackCaptureTestAccess;
#if JUCE_MAC
using namespace xtc::capture_tap;
void formats()
{
    AudioStreamBasicDescription f{48000,kAudioFormatLinearPCM,kAudioFormatFlagsNativeFloatPacked,8,1,8,2,32,0};
    check(accepted(f,48000),"Packed stereo");
    f.mFormatFlags|=kAudioFormatFlagIsNonInterleaved;
    f.mBytesPerPacket=f.mBytesPerFrame=4;
    check(accepted(f,48000),"Planar stereo");
    auto bad=f;bad.mSampleRate=44100;
    check(!accepted(bad,48000),"Nominal 48k hid 44.1k input");
    bad=f;bad.mFormatFlags=kAudioFormatFlagIsSignedInteger;
    check(!accepted(bad,48000),"Integer input admitted");
    bad=f;bad.mBytesPerFrame=8;
    check(!accepted(bad,48000),"Padded input admitted");
    bad=f;bad.mFormatFlags|=kAudioFormatFlagIsBigEndian;
    check(!accepted(bad,48000),"Swapped float admitted");
}
void buffers()
{
    float a[]{1,2,3,4},b[]{5,6,7,8},c[]{9,10};
    struct List { UInt32 count; AudioBuffer buffers[3]; } input{3,{{2,sizeof a,a},{2,sizeof b,b},{1,sizeof c,c}}};
    auto view=[&]{return capture_tap::map(*reinterpret_cast<AudioBufferList*>(&input),5);};
    const auto block=view();
    checkNear(block.channels,5,0,"Stereo + stereo + mono");
    check(block.frames==2,"Frame count");
    const float second[]{3,4,7,8,10};
    for(int i=0;i<5;i++)checkNear(block.data[i][block.stride[i]],second[i],0,"Second frame lane");
    input.buffers[1].mDataByteSize=8;
    check(!view().frames,"Different frame lengths");
    input.buffers[1].mDataByteSize=15;
    check(!view().frames,"Partial sample");
    input.buffers[1].mDataByteSize=16;
    input.buffers[1].mData=nullptr;
    check(!view().frames,"Missing buffer");
    input={2,{{1,8,a},{1,8,b}}};
    const auto planar=capture_tap::map(*reinterpret_cast<AudioBufferList*>(&input),2);
    check(planar.frames==2 && planar.channels==2 && planar.data[1][1]==6,"Planar stereo");
    check(!view().frames,"Unexpected channel change");
    input={1,{{2,sizeof a,a}}};
    const auto pair=capture_tap::map(*reinterpret_cast<AudioBufferList*>(&input),2);
    check(pair.frames==2 && pair.channels==2 && pair.data[1][pair.stride[1]]==4,"Interleaved pair");
}
void retirement()
{
    capture_tap::Gate old;
    check(old.enter(),"First callback");
    std::thread stop([&]{old.close();});
    stop.join();
    check(!old.drained() && !old.enter(),"Close admitted more input or forgot an entered callback");
    old.leave();
    capture_tap::Gate next;
    check(old.drained() && !old.enter() && next.enter(),"Late callback entered a replacement session");
    next.leave();
}
#endif

const Suite suite{"capture",{
#if JUCE_MAC
    {"exclude",[]{check(tapCount(0,true,1)==0&&tapCount(0,false,2)==0,"Unknown process admitted");
                   check(tapCount(12,true,4)==1,"Global stereo mix");}},
    {"streams",[]{checkNear(tapCount(12,false,3),3,0,"Device tap stream count");}},
    {"format",formats},
    {"buffers",buffers},
    {"multiple",Capture::multiple},
    {"selected-rate",[]{
        check(!healthy({true,true,true,true,48000,48000,44100}),"Changed source rate hidden by aggregate");
        check(healthy({true,true,true,true,48000,48000,48000}),"Stable selected source");
        check(!healthy({false,true,true,true,48000,48000}),"Stopped aggregate stayed active");
        check(!healthy({true,true,true,false,48000,48000}),"Broken stream stayed active");
    }},
    {"retirement",retirement},
    {"rate",[]{check(!healthy({true,true,true,true,44100,48000}),"Stream survived rate change");
                check(healthy({true,true,true,true,48000,48000}),"Stable stream");}},
    {"unplug",[]{check(!healthy({true,false,true,true,48000,48000}),"Dead device reported running");
                  check(!healthy({true,true,false,true,48000,48000}),"Replaced device reported running");}},
#endif
    {"ring",Capture::playback},
    {"silence",Capture::silent},
    {"wide",Capture::stride},
    {"overlap",Capture::overlap},
    {"stopped-format",Capture::stoppedFormat},
    {"stopped-routing",CaptureEngineTestAccess::stoppedRouting},
    {"measurement",Capture::native},
    {"reference",CaptureEngineTestAccess::latency},
    {"status",[]{AudioEngine e;check(!e.getDeviceRecoveryStatus().contains("Primary:"),"English recovery heading");}}
}};
}
