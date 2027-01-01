#pragma once
#include "Ui/Spatial/SpatialRendererComponent.h"
#include "Audio/Spatial/NextGenSpatial.h"
#include "MimoTestWav.h"
#include "Audio/Spatial/SpatialGraph.h"
#include <random>
#include "Spatialization/RmsFirBank.h"
#include "Spatialization/SpatialPreparationAnalysis.h"

namespace xtc::test
{
using namespace spatial;
inline void impulseMetricsTest()
{
    std::vector<float> x(4096);
    x[144]=1;x[1104]=float(std::pow(10.,-1.5));
    auto a=analyseImpulse(x);
    CHECK(a.guideMs==20&&a.guideDb==-30&&a.arrivalMs==3);
    CHECK(std::abs(a.etc[1104]+30)<.001&&a.reflections==1&&a.strongestMs==20);
    CHECK(a.etc[145]>-4.1&&a.etc[145]<-3.8); // Hilbert quadrature, zero real sample
    x[1104]=0;
    a=analyseImpulse(x);
    for(auto ms:a.delay)CHECK(std::abs(ms-3)<.001);
    for(const auto& curve:a.magnitude)for(auto db:curve)CHECK(std::abs(db)<.001);
    // A two-tap comb is non-flat and separates smoothing kernels.
    auto comb=x;comb[192]=.95f;
    auto smoothed=analyseImpulse(comb);
    for(int band=1;band<5;++band)
        CHECK(smoothed.magnitude[band]!=smoothed.magnitude[band-1]);
    auto preview=std::make_shared<SpatialImpulsePreview>(makeSpatialImpulsePreview({x,comb},"FL"));
    preview->orir=a;preview->model=smoothed;
    SpatialImpulsePreviewComponent panel;panel.setSize(440,panel.getPreferredHeight());
    panel.setData(preview);
    auto* views=dynamic_cast<juce::ComboBox*>(panel.findChildWithID("renderer.impulse.view"));
    auto* sources=dynamic_cast<juce::ComboBox*>(panel.findChildWithID("renderer.impulse.source"));
    auto* smoothing=dynamic_cast<juce::ComboBox*>(panel.findChildWithID("renderer.impulse.smoothing"));
    CHECK(views&&sources&&smoothing&&views->getNumItems()==5&&smoothing->getNumItems()==5);
    for(int v=2;v<=5;++v)
    {
        views->setSelectedId(v,juce::sendNotificationSync);
        CHECK(smoothing->isVisible()==(v==3));
        CHECK(sources->isItemEnabled(1)==(v==2||v==5));
        for(int s=2;s<=5;++s)sources->setSelectedId(s,juce::sendNotificationSync);
    }
    auto opposite=x;opposite[144]=-1;
    CHECK(analyseImpulse(x,&opposite).etc.at(144)==0);
    CHECK(analyseImpulse(std::vector<float>(64)).etc.empty());
    CHECK(a.t20==0&&a.t30==0);
    x.resize(48000);
    for(size_t i=0;i<x.size();++i)x[i]=float(std::pow(10.,-3.0*double(i)/24000.));
    a=analyseImpulse(x);
    std::printf("Impulse EDT=%.6f T20=%.6f T30=%.6f s\n",a.edt,a.t20,a.t30);
    CHECK(std::abs(a.edt-.5)<.001&&std::abs(a.t20-.5)<.001&&std::abs(a.t30-.5)<.001);
}
inline void listeningTest()
{
    impulseMetricsTest();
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
    auto* tab=dynamic_cast<juce::TextButton*>(ui.findChildWithID("listening.targetTab"));
    CHECK(tab);tab->setToggleState(true,juce::dontSendNotification);ui.refresh();
    auto* phone=dynamic_cast<juce::ComboBox*>(ui.findChildWithID("listening.phoneTarget"));
    CHECK(phone&&phone->isVisible()&&phone->isEnabled());
    phone->setSelectedId(3,juce::sendNotificationSync);
    CHECK(plan.target(true)==ListeningPlan::replaceBass);ui.refresh();
    auto* compare=dynamic_cast<juce::ToggleButton*>(ui.findChildWithID("listening.targetA"));
    CHECK(compare&&compare->isEnabled());compare->setToggleState(true,juce::dontSendNotification);compare->onClick();
    CHECK(plan.target(true)==ListeningPlan::keep&&plan.phoneTarget==ListeningPlan::replaceBass);
    selection.headphones=false;selection.xtc=true;ui.refresh();
    auto* clean=dynamic_cast<juce::ToggleButton*>(ui.findChildWithID("listening.cleanBass"));
    CHECK(clean&&clean->isVisible()&&clean->isEnabled()&&!phone->isVisible());
    clean->setToggleState(true,juce::dontSendNotification);clean->onClick();
    CHECK(plan.cleanBass&&!plan.speakerRepair&&plan.target(true)==ListeningPlan::keep);
    SpatialConfiguration pair;
    pair.inputCount=2;
    pair.destination=RenderDestination::headphones;
    auto renderer=std::make_unique<SpatialRendererComponent>(pair);
    renderer->editListeningSelection(true,true);
    renderer->editDownmix(true);
    auto findRoom=[](auto& self,juce::Component& root)->juce::ComboBox*
    {
        if(auto* room=dynamic_cast<juce::ComboBox*>(root.findChildWithID("listening.room")))return room;
        for(auto* child:root.getChildren())if(auto* found=self(self,*child))return found;
        return nullptr;
    };
    auto* room=findRoom(findRoom,*renderer);
    CHECK(room&&room->isEnabled());
    for(int id:{2,3,1})
    {
        const auto before=renderer->listeningSelection();
        CHECK(before.xtc&&!before.stereo);
        room->setSelectedId(id,juce::sendNotificationSync);
        const auto after=renderer->listeningSelection();
        std::fprintf(stderr,"inputs=2 XTC room=%d->%d downmix=%d->%d stereoOnly=%d->%d\n",
            before.plan.room,after.plan.room,!before.stereo,!after.stereo,before.stereo,after.stereo);
        CHECK(after.plan.room==id-1&&after.xtc&&after.stereo==before.stereo);
    }
    renderer->keepReviewSelectionAsDraft();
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
        assignment.omniFile=file.getFullPathName();
        assignment.omniChannel=i;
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
        if(mode==0)
        {
            CHECK(design.roomImpulsePreview&&!design.roomImpulsePreview->orir.etc.empty());
            auto exercise=[](SpatialGraphDesign&& variant,const char* name,int output)
            {
                auto graph=std::make_unique<SpatialGraph>();juce::String reason;
                const bool ok=graph->prepare(std::move(variant),137,nullptr,reason);
                if(!ok)std::fprintf(stderr,"%s\n",reason.toRawUTF8());
                CHECK(ok);
                std::mt19937 random(12);
                std::normal_distribution<float> sample(0,.035f);
                juce::AudioBuffer<float> input(2,128),capture(2,96000);
                std::array<double,750> elapsed{};
                for(int block=0;block<750;++block)
                {
                    for(int n=0;n<128;++n)
                    {
                        const float common=sample(random);
                        for(int c=0;c<2;++c)input.setSample(c,n,common+sample(random));
                    }
                    const auto start=std::chrono::steady_clock::now();
                    counting=true;
                    CHECK(graph->process(input,128));
                    counting=false;
                    elapsed[block]=std::chrono::duration<double,std::micro>(std::chrono::steady_clock::now()-start).count();
                    capture.copyFrom(0,block*128,graph->output(),0,0,128);
                    capture.copyFrom(1,block*128,graph->output(),output,0,128);
                }
                CHECK(allocations==0&&capture.getMagnitude(1,0,96000)>0);
                std::sort(elapsed.begin(),elapsed.end());
                std::printf("%s_p99_us=%f new=%u\n",name,elapsed[742],allocations);
                if(std::getenv("SPARC_PLAN_CAPTURE"))writeMimoWav(capture,(std::string(name)+".wav").c_str());
            };
            auto b=config;
            b.listening.phoneTarget=ListeningPlan::replaceBass;
            auto repaired=designUnifiedSceneGraph(b,routing,{},{});
            CHECK(repaired&&repaired.outputs.front().taps!=design.outputs.front().taps);
            exercise(std::move(repaired),"bassB",1);
            b.listening.phoneCompareOriginal=true;
            auto original=designUnifiedSceneGraph(b,routing,{},{});
            CHECK(original&&original.outputs.size()==design.outputs.size());
            for(size_t i=0;i<design.outputs.size();++i)CHECK(original.outputs[i].taps==design.outputs[i].taps);
            exercise(std::move(original),"targetA",1);
            b.listening.phoneCompareOriginal=false;
            b.listening.phoneTarget=ListeningPlan::correctRoom;
            b.listening.omniDb[3]=6;
            auto eq=designUnifiedSceneGraph(b,routing,{},{});
            CHECK(eq&&eq.outputs.front().taps!=design.outputs.front().taps);
            exercise(std::move(eq),"roomB",1);
            b.destination=RenderDestination::speakers;b.speakerXtcEnabled=true;
            b.listening.output=ListeningPlan::xtcPair;b.listening.cleanBass=true;
            auto routes=routing;
            for(int i=0;i<2;++i)
            {
                auto& o=routes.outputChannels[i];o.role=OutputRole::speaker;o.speakerPosition=i?"FR":"FL";
                o.endpoint.bassSupport=false;
            }
            auto bank=std::make_shared<RmsFirBank>();
            bank->taps={std::vector<float>{1},{.01f},{.01f},{1}};
            auto missing=designUnifiedSceneGraph(b,routes,{},bank);
            CHECK(!missing&&missing.error.contains("weighted SUB"));
            routes.outputChannels.resize(3);
            routes.outputChannels[2].role=OutputRole::lfe;
            routes.outputChannels[2].endpoint.bassWeight=1;
            auto uncorrected=b;uncorrected.listening.cleanBass=false;
            auto baseline=designUnifiedSceneGraph(uncorrected,routes,{},bank);
            auto baselineSub=designUnifiedSceneGraph(uncorrected,routes,{},bank);
            CHECK(baseline&&baselineSub);
            exercise(std::move(baseline),"speakerA",1);
            exercise(std::move(baselineSub),"subA",2);
            auto clean=designUnifiedSceneGraph(b,routes,{},bank);
            if(!clean)std::fprintf(stderr,"%s\n",clean.error.toRawUTF8());
            CHECK(clean);
            auto sub=[](const auto& graph)
            {
                for(const auto& path:graph.outputs)if(path.input==0&&path.output==2)return path.taps;
                return std::vector<float>{};
            };
            CHECK(!sub(clean).empty());
            auto muted=routes;
            muted.outputChannels[2].endpoint.direct=0;
            auto noSub=designUnifiedSceneGraph(b,muted,{},bank);
            auto cross=b;cross.scene.crossoverHz=100;
            auto delayedBank=std::make_shared<RmsFirBank>(*bank);
            for(auto& taps:delayedBank->taps)taps.insert(taps.begin(),240,0.f);
            auto sync=designUnifiedSceneGraph(cross,routes,{},bank);
            auto delayed=designUnifiedSceneGraph(cross,routes,{},delayedBank);
            CHECK(sync&&delayed);
            auto combined=[](const auto& render)
            {
                std::complex<double> response{};
                for(const auto& p:render.outputs)if(p.input==0&&(p.output==0||p.output==2))
                    for(size_t n=0;n<p.taps.size();++n)
                        response+=double(p.taps[n])*std::polar(1.,-juce::MathConstants<double>::twoPi*double(n)/480.);
                return response;
            };
            const auto sumError=std::abs(combined(sync)+combined(delayed));
            std::fprintf(stderr,"clean mutedAccepted=%d delay240 combined100Hz error=%.9g ref=%.9g\n",
                         int(bool(noSub)),sumError,std::abs(combined(sync)));
            CHECK(!noSub&&noSub.error.contains("weighted SUB"));
            CHECK(std::abs(combined(sync))>.01&&sumError<1.e-5);
            CHECK(sub(delayed).size()==sub(sync).size()+240);
            bank->trim=.5f;
            auto changed=designUnifiedSceneGraph(b,routes,{},bank);
            CHECK(changed&&sub(changed)==sub(clean));
            bank->trim=1;
            b.listening.cleanBass=false;b.listening.speakerRepair=true;
            auto repair=designUnifiedSceneGraph(b,routes,{},bank);
            CHECK(repair&&sub(repair)!=sub(clean));
            SpatialConfiguration saved;juce::String reason;
            CHECK(deserialise(serialise(clean.configuration),saved,reason));
            CHECK(saved.listening.cleanBass&&saved.listening.target(false)==ListeningPlan::replaceBass);
            CHECK(saved.listening.target(true)==ListeningPlan::correctRoom);
            exercise(std::move(clean),"cleanSub",2);
            exercise(std::move(repair),"speakerB",1);
        }
        if(mode==3)
        {
            CHECK(design.sceneBasis.channels.size()==22);
            CHECK(design.roomImpulsePreview&&!design.roomImpulsePreview->model.etc.empty());
        }
        if(mode==1||mode==2)
        {
            auto transfer=[&](double d,double e,double l)
            {
                auto routes=routing;
                for(auto& out:routes.outputChannels)
                {
                    out.endpoint.direct=d;
                    out.endpoint.early=e;
                    out.endpoint.late=l;
                }
                const auto isolated=designUnifiedSceneGraph(config,routes,{},{});
                if(!isolated)std::fprintf(stderr,"%s\n",isolated.error.toRawUTF8());
                CHECK(isolated);
                for(const auto& path:isolated.outputs)
                    if(path.input==0&&path.output==0)return path.taps;
                CHECK(false);
                return std::vector<float>{};
            };
            auto energy=[](const auto& taps,size_t first)
            {
                double sum=0;
                for(size_t i=first;i<taps.size();++i)sum+=double(taps[i])*taps[i];
                return sum;
            };
            const auto direct=transfer(1,0,0);
            const auto tail=energy(direct,3840);
            std::fprintf(stderr,"room=%d FL->L 1/0/0 n>=3840 energy=%.12g taps=%zu\n",mode,tail,direct.size());
            CHECK(energy(direct,0)>1e-6&&tail<1e-12);
            const auto early=transfer(0,1,0),late=transfer(0,0,1);
            CHECK(energy(early,0)>1e-8&&energy(late,3840)>1e-8);
            if(mode==1)
            {
                // Preparation can prepend a guard. Measure from the FL peak.
                const auto onset=std::max_element(direct.begin(),direct.end(),
                    [](float a,float b){return std::abs(a)<std::abs(b);})-direct.begin();
                std::fprintf(stderr,"tidy onset=%td direct_after_6ms=%.12g early_after_80ms=%.12g\n",
                    onset,energy(direct,onset+288),energy(early,onset+3840));
                CHECK(energy(direct,onset+288)<1e-12&&energy(early,onset+3840)<1e-12);
            }
            const auto mix=transfer(.25,.5,.75);
            auto at=[](const auto& h,size_t i){return i<h.size()?double(h[i]):0.;};
            double worst=0;
            for(size_t i=0;i<std::max({direct.size(),early.size(),late.size(),mix.size()});++i)
                worst=std::max(worst,std::abs(at(mix,i)-.25*at(direct,i)-.5*at(early,i)-.75*at(late,i)));
            std::fprintf(stderr,"room=%d early=%.12g late=%.12g mix_max_error=%.12g\n",
                mode,energy(early,0),energy(late,3840),worst);
            CHECK(worst<1e-6);
        }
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
