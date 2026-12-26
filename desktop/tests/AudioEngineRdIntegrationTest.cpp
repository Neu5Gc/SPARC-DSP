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
#include "Routing/PlaybackOutputState.h"
#include "VirtualRoomFixture.h"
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
struct AudioEngineTestAccess
{
    static void run(AudioEngine& e)
    {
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
        std::printf("near=%g room=%g\n",nearLevel,roomLevel);
        std::printf("dual=%g fine=%g wet=%g safe=%g restored=%g sigma=%g->%g flags=%u new=%u\n",
            dual,fine,wet,safe,restored,good.sigma_pos_mm,bad.sigma_pos_mm,bad.flags,allocations);
        CHECK(std::abs(restored-base)<1.e-6f);
        CHECK(allocations==0);
    }
};
}
int main()
{
    juce::ScopedJuceInitialiser_GUI juceInit;
    auto engine=std::make_unique<xtc::AudioEngine>();
    xtc::AudioEngineTestAccess::run(*engine);
}
