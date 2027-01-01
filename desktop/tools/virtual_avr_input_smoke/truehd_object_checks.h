#pragma once
#include "truehd_object_fixture.h"
#include <cmath>
#include "VirtualAvr/PcmQueue.h"
inline void trueHdObjectChecks(){
    using namespace xtc::avr;
    const auto check=[](bool ok,const char* error){if(!ok)throw std::runtime_error(error);};
    const auto rejects=[&](auto action){bool bad=false;try{action();}catch(const std::exception&){bad=true;}check(bad,"invalid TrueHD object block admitted");};
    for(unsigned channels:{2u,12u,14u,16u}){
        auto value=truehd_fixture::block(channels);std::vector<Frame> output;
        TrueHdScene scene([&](auto frames){output.insert(output.end(),frames.begin(),frames.end());});scene.accept(value);
        check(output.size()==40&&scene.channels()==channels,"TrueHD object output clock/inventory");
        for(const auto& frame:output){check(frame.objects&&frame.pcmChannels==0&&frame.trueHd.dialnorm==31&&frame.trueHd.policy==3,"TrueHD object provenance/policy");
            check(frame[0]==.125f&&frame[1]==.25f&&frame.points[0].gain==1&&frame.points[1].gain==1,"TrueHD named LFE/object gain or signed24bit PCM changed");
            check(frame.points[1].y==0,"TrueHD object position changed");}
    }
    {std::vector<Frame> output;TrueHdScene scene([&](auto frames){output.assign(frames.begin(),frames.end());});scene.accept(truehd_fixture::block(2,21));
        check(std::abs(output[0][1]-.25f*std::pow(10.f,-.5f))<1e-7f,"TrueHD dialnorm not applied exactly once");}
    {unsigned epochs=0;std::vector<Frame> output;TrueHdScene scene([&](auto frames){output.assign(frames.begin(),frames.end());},[&]{++epochs;});
        auto value=truehd_fixture::block();scene.accept(value);
        auto update=value;update.info.base.sequence=1;update.info.base.firstSample=40;update.packets[0].sampleOffset=80;
        const auto right=truehd_fixture::points(2,62,62,15,128);update.info.bytes=unsigned(right.size());update.packets[0].length=unsigned(right.size());std::copy(right.begin(),right.end(),update.metadata.begin());
        scene.accept(update);check(output[0].points[1].x==.5f,"future TrueHD update applied early");
        for(unsigned i=2;i<7;++i){auto next=value;next.info.base.sequence=i;next.info.base.firstSample=i*40;next.info.packets=next.info.bytes=0;scene.accept(next);}
        check(output.back().points[1].x>.99f&&output.back().points[1].z>.99f&&epochs==0,"TrueHD future/ramp update lost at AU boundary");
        auto changed=value;changed.info.base.sequence=7;changed.info.base.firstSample=280;changed.info.extra[1]=21;scene.accept(changed);check(epochs==1,"TrueHD programme splice did not retire history");}
    {std::vector<Frame> output;TrueHdScene scene([&](auto frames){output.assign(frames.begin(),frames.end());}, {},TrueHdScene::Profile::observedCodecData8);
        auto source=truehd_fixture::block();source.info.hmacUnverified=1;source.packets[0].reserved=0x108;scene.accept(source);
        check(output[0].trueHd.codecData==8&&output[0].trueHd.hmacUnverified==1&&output[0].trueHd.channelMeaning==source.info.extra,"TrueHD raw metadata provenance lost");
        auto queue=std::make_unique<PcmQueue>();std::vector<Frame> buffer(6000,output[0]);check(queue->push(buffer),"TrueHD queue enqueue");
        std::array<std::array<float,512>,16> pcm{};std::array<float*,16> ptr{};for(unsigned ch=0;ch<16;++ch)ptr[ch]=pcm[ch].data();std::array<Frame,512> metadata{};
        queue->pull(ptr.data(),16,512,metadata.data());check(metadata.back().trueHd==output[0].trueHd&&metadata.back().objects&&metadata.back().pcmChannels==0,"TrueHD SRC/queue discarded raw programme/policy or became raw PCM");
        TrueHdScene strict([](auto){});rejects([&]{strict.accept(source);});}
    for(unsigned negative=0;negative<8;++negative){auto value=truehd_fixture::block();if(negative==0)value.info.base.channels=3;
        if(negative==1)value.info.base.firstSample=40;if(negative==2)value.info.extra[1]=0;if(negative==3)value.packets[0].offset=1;
        if(negative==4)value.info.bytes--;if(negative==5){const auto locked=truehd_fixture::points(2,31,0,0,0,true);value.info.bytes=unsigned(locked.size());value.packets[0].length=unsigned(locked.size());std::copy(locked.begin(),locked.end(),value.metadata.begin());}
        if(negative==6)value.info.base.sequence=UINT64_MAX;if(negative==7)value.info.base.firstSample=UINT64_MAX;
        unsigned emitted=0;TrueHdScene scene([&](auto){++emitted;});rejects([&]{scene.accept(value);});rejects([&]{scene.accept(truehd_fixture::block());});check(emitted==0,"failed TrueHD scene emitted audio");}
    std::cout<<"PASS TrueHD object PCM/OAMD binding,2/12/14/16planes,dialnorm,future ramps,epochs and fail-closed metadata; synthetic PCM, not encoded Atmos conformance\n";
}
