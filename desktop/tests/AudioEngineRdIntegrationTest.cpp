/* Build after SPARCDSP Release from an x64 MSVC Developer PowerShell in desktop.
   Reuse the app's JUCE defines and libraries without changing the CMake graph.
   Push-Location build-rd-integration/apps/processor
   $dir='SPARCDSP.dir/Release/SPARCDSP.tlog'
   $cc=(Get-Content "$dir/CL.command.1.tlog" -Encoding Unicode | Select-String 'ENGINE\\AUDIOENGINE.cpp' | Select-Object -Last 1).Line
   $cc=$cc -replace '/Fo.*','/Fo"AudioEngineRdIntegrationTest.obj" /utf-8 /bigobj ../../../tests/AudioEngineRdIntegrationTest.cpp'
   $ln=(Get-Content "$dir/link.command.1.tlog" -Encoding Unicode | Select-Object -Skip 1) -join ' '
   $ln=$ln -replace '/OUT:".*?"','/OUT:AudioEngineRdIntegrationTest.exe' -replace '/(PDB|IMPLIB):".*?"',''
   $ln=$ln -replace '/SUBSYSTEM:WINDOWS','/SUBSYSTEM:CONSOLE' -replace 'SPARCDSP.DIR\\RELEASE\\MAIN.OBJ','AudioEngineRdIntegrationTest.obj'
   Set-Content rdcl.rsp $cc -Encoding ASCII
   Set-Content rdlink.rsp $ln -Encoding ASCII
   cl '@rdcl.rsp'
   link '@rdlink.rsp'
   .\AudioEngineRdIntegrationTest.exe
   Pop-Location
*/
// Exercise the real device callback without opening hardware or installing a UI.
#include "Audio/Engine/AudioEngine.h"
#include "Capture/MicCalibrationData.h"
#include "Routing/LinkGroupOperations.h"
#include "Routing/PlaybackOutputState.h"
#include "VirtualRoomFixture.h"
#include "Ui/MainWindow/ListeningWizards.h"
#include "Ui/MainWindow/StudioTheme.h"
#include "Ui/Xtc/StudioXtc.h"
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <new>

namespace
{
thread_local bool counting=false;
thread_local unsigned allocations=0;
#define CHECK(x) do { if(!(x)){std::fprintf(stderr,"FAIL line %d: %s\n",__LINE__,#x);std::exit(1);} } while(false)
}
void* operator new(std::size_t size)
{
    if(counting)++allocations;
    if(auto* p=std::malloc(size?size:1))return p;
    throw std::bad_alloc();
}
void* operator new[](std::size_t n){return ::operator new(n);}
void operator delete(void* p) noexcept {std::free(p);}
void operator delete[](void* p) noexcept {std::free(p);}
void operator delete(void* p,std::size_t) noexcept {std::free(p);}
void operator delete[](void* p,std::size_t) noexcept {std::free(p);}
void* operator new(std::size_t n,std::align_val_t a)
{
    if(counting)++allocations;
    if(auto* p=_aligned_malloc(n?n:1,std::size_t(a)))return p;
    throw std::bad_alloc();
}
void* operator new[](std::size_t n,std::align_val_t a){return ::operator new(n,a);}
void operator delete(void* p,std::align_val_t) noexcept {_aligned_free(p);}
void operator delete[](void* p,std::align_val_t) noexcept {_aligned_free(p);}
void operator delete(void* p,std::size_t,std::align_val_t) noexcept {_aligned_free(p);}
void operator delete[](void* p,std::size_t,std::align_val_t) noexcept {_aligned_free(p);}

namespace xtc
{
struct AuxOutputDeviceSinkTestAccess
{
    static void checkWidth()
    {
        AuxOutputDeviceSink sink;
        sink.enabled=true;
        for(int width : {2,63,64,65,128,256})
        {
            sink.deviceChannelCount=width;
            CHECK(sink.getAssignedOutputChannelCount()==std::min(width,AuxOutputDeviceSink::maximumAssignedOutputChannels));
        }
    }
};

struct WasapiLoopbackCaptureTestAccess
{
    static void checkRestart()
    {
        WasapiLoopbackCapture c;
        juce::AudioBuffer<float> block(2,32);
        c.requested=true;
        c.runningSampleRate=48000;
        c.effectiveTargetLatencyMs=5;
        for(auto kind : {WasapiSourceKind::renderLoopback,WasapiSourceKind::measurementCapture})
        {
            c.running=false;
            c.requestedKind=kind;
            c.sourceChannelCount=2;
            c.resetRing();
            for(int n=0;n<240;++n)c.writeFrame({.75f,.5f},2);
            c.resetRing();
            c.sourceChannelCount=1;
            c.running=true;
            for(int n=0;n<239;++n)c.writeFrame({.125f},1);
            c.readInto(block,32);
            CHECK(!c.measurementStreamReady() && block.getMagnitude(0,32)==0.f);
            c.writeFrame({.125f},1);
            c.readInto(block,32);
            CHECK(c.measurementStreamReady());
            for(int n=0;n<32;++n)CHECK(block.getSample(0,n)==.125f && block.getSample(1,n)==0.f);
        }
    }
};

struct AudioEngineTestAccess
{
    static void checkLinkMove()
    {
        for(int count : {2,3})
        {
            std::vector<LinkGroup> groups;
            for(int i=0;i<count;++i)createLinkGroup(groups,ChannelLayer::hardwareOutput,i);
            addChannelToLinkGroup(groups,0,3);
            addChannelToLinkGroup(groups,1,3);
            CHECK((int)groups.size()==count-1);
            CHECK(groups[0].hostChannel==1 && findLinkGroupIndex(groups,ChannelLayer::hardwareOutput,3)==0);
        }
    }

    static void checkCompensation()
    {
        std::array<std::vector<float>,2> data{{{1,2,3},{4,5,6}}};
        MicCalibrationCompensation correction{true,48000,{.5f,2.f},{1,-1}};
        CHECK(applyMicCalibrationCompensation(data,correction));
        CHECK(data[0]==std::vector<float>({0,.5f,1}) && data[1]==std::vector<float>({10,12,0}));
        const auto saved=data;
        correction.sampleShift[1]=3;
        CHECK(!applyMicCalibrationCompensation(data,correction) && data==saved);
    }

    static void checkWarmupBypass()
    {
        StaticStftProcessor processor;
        processor.prepare(48000,64);
        DesignedFilterSet filters;
        filters.sampleRate=48000;
        filters.effectiveGenerator=filters.generatorSettings.kind;
        filters.filterLength=16;
        for(auto& impulse:filters.impulseResponses)impulse.resize(16);
        filters.impulseResponses[0][0]=filters.impulseResponses[3][0]=.75f;
        processor.loadFilters(filters);
        CHECK(processor.hasFilters());
        juce::AudioBuffer<float> input(2,32),output(2,32);
        input.clear();
        input.setSample(0,0,.25f);
        processor.process(input,output,.5f);
        processor.setBypassed(true);
        processor.process(input,output,.5f);
        CHECK(processor.isDirectBypassActive() && processor.isPathSettled());
        CHECK(output.getSample(0,0)==.125f);
    }

    static void checkPresetFade(AudioEngine& e)
    {
        float data[64];
        float* channels[]{data,nullptr};
        auto step=[&] {
            std::fill_n(data,64,.5f);
            e.applySystemPresetFade(channels,2,64);
        };
        step();
        CHECK(data[0]==.5f && data[63]==.5f);
        e.setSystemPresetMuted(true);
        step();
        CHECK(data[0]<.5f && data[0]>data[63]);
        for(int i=0;i<40;++i)step();
        CHECK(data[0]==0.f && data[63]==0.f);
        e.setSystemPresetMuted(false);
        step();
        CHECK(data[0]>0.f && data[0]<data[63]);
        for(int i=0;i<40;++i)step();
        CHECK(data[0]==.5f && data[63]==.5f);
    }

    static void run(AudioEngine& e)
    {
        AuxOutputDeviceSinkTestAccess::checkWidth();
        WasapiLoopbackCaptureTestAccess::checkRestart();
        checkLinkMove();
        checkCompensation();
        checkWarmupBypass();
        checkPresetFade(e);
        using namespace spatial;
        constexpr int cap=257;
        RoutingState state;
        state.inputChannels.resize(2);
        state.outputChannels.resize(2);
        for(int c=0;c<2;++c)
        {
            state.outputChannels[c].source=outputSourceForInputChannel(c);
            state.outputChannels[c].speakerPosition=c?"FR":"FL";
        }
        e.compiledRoutingPlan=compileRoutingPlan(state,2,2).plan;
        e.requiredOutputSampleRateActive=true;
        e.staticStftProcessor->prepare(48000,cap);
        e.prepareProcessingObjects(48000,cap);
        e.inputBuffer.setSize(2,cap); // No physical device is open.
        e.speakerModeSelected=true;
        e.spatialEnabled=true;
        e.spatialEnableMix=1;
        e.xtcBypassed=false;
        SpatialGraphDesign d;
        d.matrixInputs=d.configuration.inputCount=2;
        d.configuration.rendererMode=RendererMode::legacy;
        d.configuration.virtualLayout=LayoutKind::surround51;
        d.configuration.rawBrirPlayback=true;
        d.configuration.enabled=true;
        d.virtualChannels=6;
        d.physicalOutputs=2;
        d.outputBindings=e.compiledRoutingPlan.outputChannels;
        d.upmix=d.binaural=d.outputs={{0,0,{1.f}},{1,1,{1.f}}};
        juce::String why;
        e.spatialGraph=std::make_shared<SpatialGraph>();
        if(!e.spatialGraph->prepare(std::move(d),cap,{},why))
        {std::fprintf(stderr,"%s\n",why.toRawUTF8());CHECK(false);}
        auto bank=Fine32PackedBank::create([](double az,double,Fine32PackedBank::Response& r)
        {
            r.delay[0]=r.delay[1]=60;
            r.h[0][0]=.3f+.1f*float(std::sin(juce::degreesToRadians(az)));
            r.h[1][0]=.25f;
            return true;
        });
        CHECK(bank);
        e.spatialGraph->installFine32(bank);
        float left[cap],right[cap],outL[cap]{},outR[cap]{};
        std::fill_n(left,cap,.125f);std::fill_n(right,cap,.0625f);
        const float* in[]{left,right};
        float* out[]{outL,outR};
        auto block=[&](int n)
        {
            e.audioDeviceIOCallbackWithContext(in,2,out,2,n,{});
            CHECK(!e.spatialFault.load());
            for(int i=0;i<n;++i)CHECK(std::isfinite(outL[i])&&std::isfinite(outR[i]));
            return e.renderedOutputBuffer.getSample(0,n-1);
        };
        auto cycle=[&]()
        {
            for(int i=0;i<16;++i)block(i%2?63:257);
            return block(128);
        };
        CHECK(e.getNextGenDspSettings().bits()==15u);
        e.beginNextGenBlock(0.,true);
        CHECK(e.callbackSettings.bits()==0u);
        e.beginNextGenBlock(0.,false);
        CHECK(e.callbackSettings.bits()==15u);
        e.setNextGenDspSettings(NextGenDspSettings::bypass());
        const float base=cycle();
        std::printf("base=%g\n",base);
        CHECK(std::abs(base-.125f)<1.e-5f);
        PlaybackOutputState output;
        counting=true;
        for (double db : {-60., -100., -30., 0.})
        {
            output.systemDb=db;
            e.setPlaybackOutputGains(playbackOutputGains(output));
            block(128);
            if (db<=-60.) CHECK(e.renderedOutputBuffer.getMagnitude(0,128)==0.f);
            const float expected=db<=-60. ? 0.f : base*std::pow(10.f,float(db)/20.f);
            CHECK(std::abs(block(128)-expected)<1.e-6f);
        }
        e.setNextGenDspSettings({true,true,false,false});
        e.enqueueSceneListener(ListenerRotation::fromDegrees(5,0,0));
        block(128);
        CHECK(e.getNextGenSigma().flags&head_tracking::PoseUncertaintySnapshot::warmup);
        e.enqueueSceneListenerPose(ListenerPose{});
        const auto dual=cycle();
        CHECK(e.spatialGraph->upmixOutput().getMagnitude(2,0,128)>1.e-5f);
        e.setNextGenDspSettings({true,true,true,false});
        const auto fine=cycle();
        CHECK(std::abs(fine-dual)>.001f);
        e.setNextGenDspSettings({true,true,true,true});
        head_tracking::RobustPoseInput pose;
        auto now=[](){return juce::Time::getMillisecondCounterHiRes()*.001;};
        const double t=now();
        for(int i=0;i<=120;++i)
        {
            pose.cameraSeconds=t-1.2+.01*i;
            e.receiveNextGenPose(pose,pose.cameraSeconds);
        }
        const auto wet=cycle();
        CHECK(e.callbackPose.sequence>=120);
        const auto good=e.getNextGenSigma();
        CHECK(good.sigma_pos_mm>0&&good.sigma_pos_mm<65&&good.sigma_rot_deg<10);
        CHECK(std::abs(wet-fine)>.0001f);
        // A missing camera frame preserves the last sensor timestamp.
        juce::Thread::sleep(100);
        e.receiveNextGenPose(pose,now());
        const auto safe=cycle();
        const auto bad=e.getNextGenSigma();
        CHECK(bad.sigma_pos_mm>=65||bad.sigma_rot_deg>=10);
        // The live renderer may still smooth a previous yaw. Compare against
        // this block's ear bus rather than an earlier head orientation.
        CHECK(std::abs(safe-e.programBusBuffer.getSample(0,127))<1.e-4f);
        // Check exact Off timing against the actual post-spatial bus, not
        // just the steady DC gain. Vary driver split points across the delay.
        float reference[2][adaptive::AnchorXtcRenderer::dryDelay]{};
        int sample=0;
        for(int b=0;b<12;++b)
        {
            const int size=b%2?200:73;
            for(int i=0;i<size;++i)
            {
                left[i]=.1f*std::sin(.071f*(sample+i));
                right[i]=.09f*std::cos(.113f*(sample+i));
            }
            block(size);
            for(int i=0;i<size;++i,++sample)
                for(int c=0;c<2;++c)
                {
                    auto& delayed=reference[c][sample%adaptive::AnchorXtcRenderer::dryDelay];
                    if(sample>=adaptive::AnchorXtcRenderer::dryDelay)
                        CHECK(e.postXtcBuffer.getSample(c,i)==delayed);
                    delayed=e.programBusBuffer.getSample(c,i);
                }
        }
        std::fill_n(left,cap,.125f);std::fill_n(right,cap,.0625f);
        e.setNextGenDspSettings(NextGenDspSettings::bypass());
        const auto restored=cycle();
        CHECK(e.getNextGenSigma().flags&head_tracking::PoseUncertaintySnapshot::invalid);
        CHECK(e.spatialGraph->upmixOutput().getMagnitude(2,0,128)==0);
        CHECK(std::abs(outL[127]-base)<1.e-6f);
        // Audition only on headphones. Check transitions and cancel through
        // real device callbacks, including the short (63 sample) tail.
        e.speakerModeSelected=false;
        e.selectPersonalProfile(4);
        CHECK(std::abs(cycle()-base)<1.e-6f);
        e.selectPersonalProfile(-1);
        e.setPlaybackOutputGains(playbackOutputGains(output),true);
        const float dry=cycle();
        for(int id=0;id<9;++id)
        {
            e.selectPersonalProfile(id);
            CHECK(std::abs(cycle()-dry)>.001f);
            CHECK(e.auditioned(id));
        }
        e.selectPersonalProfile(-1);
        e.setPlaybackOutputHeld(true);
        block(63);
        e.setPlaybackOutputHeld(false);
        block(63);
        for(int c=0;c<2;++c)
            CHECK(e.postXtcBuffer.getSample(c,0)==e.programBusBuffer.getSample(c,0));
        CHECK(std::abs(cycle()-dry)<1.e-6f);
        counting=false;
        {
            ui::StudioTheme theme;
            bool hp=false,device=false;
            studio::PersonalListening wizard(e,[&]{return hp&&device;});
            wizard.setLookAndFeel(&theme);
            wizard.headphones=[&]{return hp;};
            wizard.connected=[&]{return device;};
            wizard.switchOutput=[&]{hp=true;};
            wizard.timerCallback();
            CHECK(wizard.output.isVisible() && wizard.settings.isVisible() && !wizard.listen[0].isVisible());
            wizard.output.onClick();
            CHECK(!wizard.output.isVisible() && wizard.settings.isVisible());
            device=true;
            wizard.timerCallback();
            CHECK(wizard.listen[0].isVisible() && !wizard.settings.isVisible());
            for(int i=0;i<8;++i)
            {
                const auto pair=wizard.selector.pendingPair();
                for(auto& button:wizard.listen)
                {
                    button.onClick();
                    counting=true;cycle();counting=false;
                    wizard.timerCallback();
                }
                CHECK(wizard.skip.isEnabled());
                if(i==0 && std::getenv("SPARC_WAVE9_CAPTURE"))
                {
                    juce::Image image(juce::Image::RGB,wizard.getWidth(),wizard.getHeight(),true);
                    {
                        juce::Graphics g(image);
                        g.fillAll(ui::cardColour());
                        wizard.paintEntireComponent(g,true);
                    }
                    juce::MemoryOutputStream png;
                    CHECK(juce::PNGImageFormat().writeImageToStream(image,png));
                    CHECK(juce::File::getCurrentWorkingDirectory().getChildFile("wave9-compare.png")
                        .replaceWithData(png.getData(),png.getDataSize()));
                }
                wizard.skip.onClick();
                CHECK(wizard.selector.completed()==i+1 && wizard.selector.answered()==0);
                CHECK(pair!=wizard.selector.pendingPair());
                for(double probability:wizard.posterior)CHECK(probability==1./9.);
            }
            CHECK(wizard.finished && !wizard.apply.isVisible() && wizard.restart.isVisible());
            wizard.restart.onClick();
            CHECK(wizard.selector.completed()==0);
            for(int i=0;i<8;++i)
            {
                CHECK(!wizard.prefer[0].isEnabled());
                for(auto& button:wizard.listen)
                {
                    button.onClick();
                    counting=true;cycle();counting=false;
                    wizard.timerCallback();
                }
                CHECK(wizard.prefer[0].isEnabled());
                wizard.prefer[i%2].onClick();
            }
            CHECK(wizard.winner>=0 && wizard.apply.isVisible());
            wizard.apply.onClick();
        }
        const int applied=e.personalProfile();
        CHECK(applied>=0);
        {
            studio::PersonalListening wizard(e,[]{return true;});
            wizard.listen[0].onClick();
        }
        CHECK(e.personalProfile()==applied);
        e.selectPersonalProfile(-1);
        cycle();
        e.setPlaybackOutputGains(playbackOutputGains(output),false);
        e.speakerModeSelected=true;
        cycle();
        std::shared_ptr<BrirData> modeFixture;
        {
            std::array<std::vector<float>,4> ir;
            for(int c=0;c<4;++c)
            {
                ir[c].resize(512);
                const bool direct=c==0||c==3;
                ir[c][direct?100:112]=direct?1.f:.6f;
                ir[c][350]=.3f;
            }
            auto brir=BrirData::createFromChannels("stereo",48000,std::move(ir));
            CHECK(brir);
            modeFixture=brir;
            using Mode=AudioEngine::ListeningMode;
            DesignedFilterSet centre;
            centre.sampleRate=48000;centre.filterLength=4096;centre.designDelaySamples=2048;
            CHECK(master_xtc::renderCentre(StudioXtc::makeBank(*brir,false),centre));
            CHECK(centre.impulseResponses[0][2048]==1.f && centre.impulseResponses[1][2060]==-.30f);
            CHECK(!master_xtc::renderCentre({},centre));
            const auto seat=[&](Mode mode,bool tracking=false)
            {
                auto bank=StudioXtc::makeBank(*brir,mode==Mode::livingRoom);
                CHECK(bank && e.selectListeningMode(mode,bank,tracking));
                counting=true;
                const auto level=cycle();
                counting=false;
                return level;
            };
            const auto front=seat(Mode::front),protectedRoom=seat(Mode::livingRoom),tracked=seat(Mode::livingRoom,true);
            CHECK(std::abs(seat(Mode::front,true)-base)<1.e-5f);
            CHECK(front<protectedRoom && protectedRoom<tracked && std::abs(tracked-base)<1.e-5f);
            std::printf("wizard=%d front=%g room=%g tracking=%g\n",applied,front,protectedRoom,tracked);
        }
        counting=true;
        static VirtualRoomFixture fixture;
        CHECK(fixture.setup());
        float h[4*AudioEngine::StereoPipeline::Beat::activeTaps]{};
        h[0]=h[3]=.75f;
        CHECK(e.installNextGenRoom(fixture.bank));
        CHECK(e.installNextGenBeat(AudioEngine::StereoPipeline::Beat::Bank::certifyR3(h,std::size(h))));
        using Space = AudioEngine::StereoPipeline::Space;
        CHECK(e.setNextGenStereo({Space::off,true}));
        CHECK(std::abs(cycle()-.75f*base)<1.e-5f);
        CHECK(e.setNextGenStereo({Space::nearfield,true,1.2,.2}));
        auto nearLevel=cycle();
        CHECK(std::abs(nearLevel-.75f*base)>.001f);
        CHECK(e.setNextGenStereo({Space::room,true}));
        auto roomLevel=cycle();
        CHECK(std::abs(nearLevel-roomLevel)>.001f);
        CHECK(e.setNextGenStereo({}));
        CHECK(std::abs(cycle()-base)<1.e-6f);
        // Time the actual device callback, including routing, gain and the
        // already installed graph. Normalize variable sizes per deadline.
        for (int size : {32, 64, 128, 0})
        {
            constexpr int iterations = 4096;
            static double elapsed[iterations], fraction[iterations];
            int sampleIndex = 0;
            double maxStep = 0;
            float previous[2]{};
            for (int j=0; j<iterations; ++j)
            {
                constexpr int sizes[]{32, 64, 128, 257, 47, 91};
                const int n = size ? size : sizes[j%6];
                if (j%64 == 0)
                {
                    constexpr Space scenes[]{Space::off,Space::nearfield,Space::room,Space::room};
                    const int scene=(j/64)%4;
                    CHECK(e.setNextGenStereo({scenes[scene],scene==1||scene==2,1.9,.1}));
                }
                for (int i=0; i<n; ++i,++sampleIndex)
                {
                    left[i]=float(.08*std::sin(.013*sampleIndex));
                    right[i]=float(.07*std::sin(.017*sampleIndex));
                }
                const auto start=std::chrono::steady_clock::now();
                e.audioDeviceIOCallbackWithContext(in,2,out,2,n,{});
                elapsed[j]=std::chrono::duration<double,std::micro>(std::chrono::steady_clock::now()-start).count();
                fraction[j]=elapsed[j]*48000/(1.e6*n);
                CHECK(!e.spatialFault.load());
                for (int i=0; i<n; ++i)
                    for (int c=0; c<2; ++c)
                    {
                        CHECK(std::isfinite(out[c][i]));
                        if (j) maxStep=(std::max)(maxStep,std::abs(double(out[c][i])-previous[c]));
                        previous[c]=out[c][i];
                    }
            }
            std::sort(elapsed,elapsed+iterations);
            std::sort(fraction,fraction+iterations);
            std::printf("callback block=%d p99.9=%.2fus budget=%.3f max=%.2fus maxStep=%.6f new=%u\n",
                        size,elapsed[4091],fraction[4091],elapsed[4095],maxStep,allocations);
            CHECK(fraction[4091]<1 && maxStep<.02 && maxStep>0);
            CHECK(e.setNextGenStereo({}));
            cycle();
        }
        counting=false;
        if(std::getenv("SPARC_WAVE9_CAPTURE"))
        {
            e.speakerModeSelected=false;
            e.setPlaybackOutputGains(playbackOutputGains(output),true);
            const auto fixtures=juce::File::getCurrentWorkingDirectory().getChildFile("wave9-room");
            if(fixtures.isDirectory())
            {
                const auto files=fixtures.findChildFiles(juce::File::findFiles,false,"*.wav");
                const auto result=studio::RoomPreview::solve(files);
                CHECK(result.result.profile.channels==3);
                CHECK(result.result.profile.channel[1].gain<0);
                CHECK(result.result.crossoverHz>=60 && result.result.crossoverHz<=120);
                std::printf("room preview crossover=%d Hz, middle channel inverted\n",result.result.crossoverHz);
            }
            std::array<double,750> times{};
            for(int take=0;take<3;++take)
            {
                auto* file=std::fopen(take==2?"seats.f32":take?"personal.f32":"reference.f32","wb");
                if(take==2)
                {
                    e.speakerModeSelected=true;
                    e.setPlaybackOutputGains(playbackOutputGains(output),false);
                    e.setNextGenDspSettings({false,false,false,true});
                    CHECK(e.selectListeningMode(AudioEngine::ListeningMode::front,StudioXtc::makeBank(*modeFixture,false)));
                }
                CHECK(file);
                e.selectPersonalProfile(-1);
                std::fill_n(left,cap,0.f);std::fill_n(right,cap,0.f);
                cycle();
                unsigned seed=11;
                for(int b=0;b<750;++b)
                {
                    if(take==1 && b%75==0)e.selectPersonalProfile(b/75-1);
                    if(take==2 && b==375)
                        CHECK(e.selectListeningMode(AudioEngine::ListeningMode::livingRoom,StudioXtc::makeBank(*modeFixture,true)));
                    for(int i=0;i<128;++i)
                    {
                        const auto noise=[&](){seed=1664525u*seed+1013904223u;return float(int(seed>>16)-32768)*.000003f;};
                        left[i]=noise();right[i]=noise();
                    }
                    counting=true;
                    const auto t0=std::chrono::steady_clock::now();
                    block(128);
                    times[b]=std::chrono::duration<double,std::micro>(std::chrono::steady_clock::now()-t0).count();
                    counting=false;
                    for(int i=0;i<128;++i)
                    {
                        const float pair[]{outL[i],outR[i]};
                        CHECK(std::fwrite(pair,sizeof(pair),1,file)==1);
                    }
                }
                std::fclose(file);
                std::sort(times.begin(),times.end());
                std::printf("take%d_p99_us=%.3f\n",take,times[742]);
            }

        }
        std::printf("near=%g room=%g\n",nearLevel,roomLevel);
        std::printf("dual=%g fine=%g wet=%g safe=%g restored=%g sigma=%g->%g flags=%u new=%u\n",
            dual,fine,wet,safe,restored,good.sigma_pos_mm,bad.sigma_pos_mm,bad.flags,allocations);
        CHECK(std::abs(restored-base)<1.e-6f);
        CHECK(allocations==0);
        e.spatialModeOrigin.graph=e.spatialGraph;
        e.spatialModePhase=AudioEngine::SpatialModePhase::warming;
        e.publishedSpatialLatencySamples=e.spatialGraph->latencySamples()+1;
        e.publishedSpatialPluginLatencySamples=64;
        e.cancelSpatialModeForDevice();
        const auto diagnostics=e.getRealtimeAudioDiagnostics();
        CHECK(diagnostics.spatialLatencySamples==e.spatialGraph->latencySamples());
        CHECK(diagnostics.spatialPluginLatencySamples==0);
    }
};
}
int main()
{
    juce::ScopedJuceInitialiser_GUI juceInit;
    auto engine=std::make_unique<xtc::AudioEngine>();
    xtc::AudioEngineTestAccess::run(*engine);
}
