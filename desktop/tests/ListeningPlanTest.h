#pragma once
#include "Ui/Spatial/ListeningControls.h"
#include "Audio/Spatial/NextGenSpatial.h"
#include "MimoTestWav.h"
#include "Audio/Spatial/SpatialGraph.h"
#include <random>

namespace xtc::test
{
using namespace spatial;
inline void listeningTest()
{
    SpatialConfiguration config, restored;
    juce::String error;
    CHECK(deserialise(serialise(config),restored,error));
    CHECK(restored.listening.output==ListeningPlan::inherited&&restored.listening.preset==1);
    auto& plan=config.listening;
    plan.room=ListeningPlan::redesign;
    plan.calibrated=true;
    plan.omniDb[6]=3;
    plan.output=ListeningPlan::direct;
    CHECK(plan.physicalDirect(false)&&!plan.physicalDirect(true));
    ListeningControls ui;
    ListeningSelection selection;
    ui.setSize(440,500);
    ui.read=[&]{selection.plan=plan;return selection;};
    ui.editPlan=[&](ListeningPlan p){plan=p;};
    ui.refresh();
    auto* menu=dynamic_cast<juce::ComboBox*>(ui.findChildWithID("listening.presentation"));
    CHECK(menu&&menu->getNumItems()==3);
    menu->setSelectedId(4,juce::sendNotificationSync);
    CHECK(plan.upmix()&&ui.findChildWithID("listening.content")->isVisible());
    auto* content=dynamic_cast<juce::ComboBox*>(ui.findChildWithID("listening.content"));
    CHECK(content);
    content->setSelectedId(3,juce::sendNotificationSync);
    CHECK(deserialise(serialise(config),restored,error));
    CHECK(restored.listening.content==2&&restored.listening.omniDb[6]==3);
    menu->setSelectedId(3,juce::sendNotificationSync);
    CHECK(plan.output==ListeningPlan::xtcPair&&!ui.findChildWithID("listening.content")->isVisible());
    plan.preset=9;
    CHECK(!deserialise(serialise(config),restored,error));
}

// Device-free production graph, with a synthetic measured tail and real SOFA decoder.
inline void roomGraphTest(ListeningPlan plan)
{
    RoutingState routing;
    routing.inputChannels.resize(2);
    routing.outputChannels.resize(2);
    SpatialConfiguration config;
    config.rawBrirPlayback=config.projectWorkflow=config.enabled=config.fixedRmsGain=true;
    config.rendererMode=RendererMode::spatial;
    config.destination=RenderDestination::headphones;
    config.field.enabled=true;
    config.upmixMode=UpmixMode::routingOnly;
    config.inputCount=2;
    config.virtualLayout=config.listeningLayout=LayoutKind::stereo;
    juce::AudioBuffer<float> impulse(2,8192);
    const auto name=juce::Uuid().toString()+".wav";
    const auto file=juce::File::getCurrentWorkingDirectory().getChildFile(name);
    struct Cleanup {juce::File f;~Cleanup(){f.deleteFile();}} cleanup{file};
    impulse.clear();
    for(int i=0;i<2;++i)
    {
        auto& output=routing.outputChannels[i];
        output.role=OutputRole::headphone;
        output.source=outputSourceForInputChannel(i);
        output.speakerPosition=i?"HPR":"HPL";
        impulse.setSample(i,32+5*i,i?.4f:.7f);
        impulse.setSample(i,700+17*i,.08f);
        impulse.setSample(i,4210+60*i,.04f);
        BrirAssignment assignment;
        assignment.channelId=i?"FR":"FL";
        assignment.stereoFile=file.getFullPathName();
        assignment.leftChannel=i;assignment.rightChannel=1-i;
        config.virtualBrirs.push_back(assignment);
    }
    writeMimoWav(impulse,name.toRawUTF8());
    for(int mode=0;mode<=3;++mode)
    {
        if(mode==3)
        {
            config.virtualLayout=LayoutKind::combined;
            config.virtualBrirs.clear();
            plan.measuredTail=false;
        }
        plan.output=mode>=2?ListeningPlan::surround:ListeningPlan::direct;
        plan.room=mode==3?ListeningPlan::original:mode;
        plan.preset=1;
        config.listening=plan;
        auto design=designUnifiedSceneGraph(config,routing,{},{});
        if(!design)std::fprintf(stderr,"%s\n",design.error.toRawUTF8());
        CHECK(design);
        if(mode==3)CHECK(design.sceneBasis.channels.size()==22);
        auto graph=std::make_unique<SpatialGraph>();
        juce::String error;
        const bool ok=graph->prepare(std::move(design),137,nullptr,error);
        if(!ok)std::fprintf(stderr,"%s\n",error.toRawUTF8());
        CHECK(ok);
        juce::AudioBuffer<float> input(2,137);
        input.clear();input.setSample(0,0,.1f);
        float peak=0,latePeak=0;
        for(int block=0;block<80;++block)
        {
            counting=true;
            CHECK(graph->process(input,137));
            counting=false;
            const float level=graph->output().getMagnitude(0,137);
            CHECK(std::isfinite(level));
            peak=std::max(peak,level);
            if(block>27)latePeak=std::max(latePeak,level);
            input.clear();
        }
        std::printf("room=%d peak=%f tail=%f latency=%d new=%u\n",mode,peak,latePeak,graph->latencySamples(),allocations);
        CHECK(peak>0&&(mode==3||latePeak>0)&&allocations==0);
        if(std::getenv("SPARC_PLAN_CAPTURE")&&mode<2)
        {
            graph->reset();
            std::mt19937 random(12);
            std::normal_distribution<float> sample(0,.035f);
            juce::AudioBuffer<float> capture(2,96000);
            std::array<double,750> elapsed{};
            for(int b=0;b<750;++b)
            {
                for(int n=0;n<128;++n)
                {
                    const auto common=sample(random);
                    for(int c=0;c<2;++c)input.setSample(c,n,common+sample(random));
                }
                const auto start=std::chrono::steady_clock::now();
                counting=true;
                CHECK(graph->process(input,128));
                counting=false;
                elapsed[b]=std::chrono::duration<double,std::micro>(std::chrono::steady_clock::now()-start).count();
                for(int c=0;c<2;++c)capture.copyFrom(c,b*128,graph->output(),c,0,128);
            }
            CHECK(allocations==0);
            std::sort(elapsed.begin(),elapsed.end());
            std::printf("room%d_p99_us=%f new=%u\n",mode,elapsed[742],allocations);
            writeMimoWav(capture,mode?"tidy.wav":"original.wav");
        }
    }
}

inline void omniTest()
{
    ListeningPlan p;
    CHECK(!OmniRoom::measure(p,{{1000,0}}));
    CHECK(OmniRoom::measure(p,{{125,70},{250,70},{500,70},{1000,70},{2000,70},{4000,74},{8000,70}}));
    std::vector<float> raw(8192);
    raw[0]=1;raw[960]=.3f;raw[4800]=.1f;
    auto ir=raw;
    OmniRoom::shape(ir,p,0);
    CHECK(ir==raw);
    p.room=ListeningPlan::tidy;
    float previous=0;
    for(int i=0;i<3;++i)
    {
        p.preset=i;
        ir=raw;
        OmniRoom::shape(ir,p,0);
        CHECK(ir[4800]>previous&&ir[960]<.31f);
        previous=ir[4800];
        std::complex<double> response{};
        for(int n=0;n<144;++n)response+=double(ir[n])*std::polar(1.,-juce::MathConstants<double>::twoPi*n/12.);
        const double residual=4+20*std::log10(std::abs(response));
        CHECK(std::abs(residual)<2);
        std::printf("preset=%d direct_4k_error_db=%f late=%f\n",i,residual,previous);
    }
    ir.assign(1024,0);ir[1]=1;
    OmniRoom::join(ir,raw,0);
    CHECK(ir[1]==1&&ir[960]==0&&ir[4800]==raw[4800]);
    roomGraphTest(p);
}

inline void envelopingTest()
{
    constexpr int hop=128, frames=96000, blocks=frames/hop;
    auto layout=makeLayout(LayoutKind::combined);
    const int channels=int(layout.channels.size());
    auto bus=std::make_unique<EnvelopingBus>();
    auto legacy=std::make_unique<DualPathUpmixer>();
    ListeningPlan plan;
    plan.output=ListeningPlan::surround;
    juce::AudioBuffer<float> data(channels,hop),ref(2,frames),wet(2,frames);
    std::array<double,blocks> times{};
    double outer[2]{};
    for(int profile=0;profile<3;++profile)
    {
        plan.content=profile;
        plan.immersive=profile==1;
        counting=true;
        CHECK(bus->prepare(layout,plan));
        bus->reset();
        counting=false;
        data.clear();
        data.setSample(2,0,.5f);data.setSample(3,0,.25f);
        data.setSample(0,0,std::numeric_limits<float>::infinity());
        data.setSample(1,0,std::numeric_limits<float>::quiet_NaN());
        for(int b=0;b<=8;++b)
        {
            counting=true;
            bus->process(data,hop);
            counting=false;
            for(int c=0;c<channels;++c)for(int i=0;i<hop;++i)CHECK(std::isfinite(data.getSample(c,i)));
            CHECK(data.getSample(2,0)==(b==8?.5f:0.f)&&data.getSample(3,0)==(b==8?.25f:0.f));
            data.clear();
        }
    }
    plan.content=0;plan.immersive=false;
    CHECK(bus->prepare(layout,plan)&&legacy->prepare(48000,layout));
    float expanded[24*hop]{};
    std::mt19937 gen(77);
    std::normal_distribution<float> noise(0,.025f);
    for(int b=0;b<blocks+8;++b)
    {
        data.clear();
        for(int i=0;i<hop;++i)
        {
            float common=noise(gen);
            for(int e=0;e<2;++e)data.setSample(e,i,common+noise(gen));
        }
        CHECK(legacy->process(data.getReadPointer(0),data.getReadPointer(1),expanded));
        const auto start=std::chrono::steady_clock::now();
        counting=true;
        bus->process(data,hop);
        counting=false;
        if(b<blocks)times[b]=std::chrono::duration<double,std::micro>(std::chrono::steady_clock::now()-start).count();
        for(int k=0;k<2;++k)
        {
            const int frame=(b-(k?8:1))*hop;
            if(frame<0||frame>=frames)continue;
            for(int i=0;i<hop;++i)
            {
                float ears[2]{};
                for(int c=0;c<channels;++c)
                {
                    const float x=k?data.getSample(c,i):expanded[c*hop+i];
                    if(c>=4)outer[k]+=double(x)*x;
                    const auto az=layout.channels[c].azimuthDegrees;
                    for(int e=0;e<2;++e)ears[e]+=x*(c<2?(e==c?1.f:.1f):c==2?.65f:((e==0)==(az>0)?.35f:.12f));
                }
                for(int e=0;e<2;++e)(k?wet:ref).setSample(e,frame+i,ears[e]);
            }
        }
    }
    std::sort(times.begin(),times.end());
    CHECK(allocations==0&&outer[0]>0&&outer[1]>outer[0]);
    std::printf("outer_delta_db=%f p99_us=%f new=%u\n",10*std::log10(outer[1]/outer[0]),times[742],allocations);
    if(std::getenv("SPARC_PLAN_CAPTURE"))
    {
        writeMimoWav(ref,"legacy.wav");
        writeMimoWav(wet,"plan.wav");
    }
}
inline bool runListeningTest(const std::string& name)
{
    if(name=="--listening_plan")listeningTest();
    else if(name=="--omni_room")omniTest();
    else if(name=="--enveloping21")envelopingTest();
    else return false;
    return true;
}
}
