#include "TrueHdScene.h"
#include "ObjectTimeline.h"
#include <algorithm>
#include <cmath>
#include <string>
namespace xtc::avr {
namespace {
extern "C" void* sparc_truehd_atmos_create(std::uint32_t);
extern "C" void sparc_truehd_atmos_destroy(void*);
extern "C" int sparc_truehd_atmos_process(void*,const std::uint8_t*,std::size_t,std::int32_t*,std::size_t,
    TrueHdMetadataPacket*,std::size_t,std::uint8_t*,std::size_t,TrueHdAtmosInfo*,char*,std::size_t);
extern "C" int sparc_truehd_metadata(const std::uint8_t*,std::size_t,std::uint64_t,std::uint32_t,const TrimState*,
    ObjectEvent*,std::size_t,std::uint32_t*,TrimState*,char*,std::size_t);
}
struct TrueHdScene::Impl {
    void* native;PcmSink sink;EpochSink epoch;Profile profile;
    TrueHdObjectBlock decoded;ObjectTimeline timeline;TrimState trim{};
    std::array<ObjectEvent,768> incoming{};
    std::vector<ObjectEvent> pending,due;
    std::array<bool,16> known{};
    std::vector<float> pcm=std::vector<float>(2560);
    std::vector<Frame> frames=std::vector<Frame>(160);
    std::uint64_t expected=0,sequence=0,origin=0;
    std::array<std::uint8_t,16> meaning{};
    unsigned count=0;bool failed=false,bound=false,hmacUnverified=false;std::uint8_t codecData=255;
    Impl(PcmSink s,EpochSink e,Profile p):native(sparc_truehd_atmos_create(std::uint32_t(p))),sink(std::move(s)),epoch(std::move(e)),profile(p){
        if(!native)throw std::runtime_error("Cannot create TrueHD Atmos decoder.");pending.reserve(2048);due.reserve(768);
    }
    ~Impl(){sparc_truehd_atmos_destroy(native);}
    void accept(const TrueHdObjectBlock& block){
        if(failed)throw std::runtime_error("TrueHD scene failed; restart required.");
        try{
            const auto& info=block.info;const auto& b=info.base;
            if(b.version!=1||b.samples==0||b.samples>160||b.channels<2||b.channels>16||b.rate!=48000||b.presentation!=3
                ||b.sequence!=sequence||b.firstSample!=expected||b.sequence==UINT64_MAX||b.firstSample>UINT64_MAX-b.samples||b.duplicate>1||(b.boundary&~7u)||info.reserved
                ||info.packets>8||info.bytes>8190||info.hmacUnverified>1||info.extra[1]==0||info.extra[1]>31
                ||info.extra[4]!=1||info.extra[5]!=1||unsigned(info.extra[3])+1!=b.channels||info.extra[11]||info.extra[14]||info.extra[15]
                ||b.labels[0]!=TrueHdChannel::LFE||std::any_of(b.labels.begin()+1,b.labels.end(),[](auto name){return name!=TrueHdChannel::absent;}))
                throw std::runtime_error("Invalid TrueHD Atmos clock/programme/PCM binding.");
            for(unsigned n=0;n<160;++n)for(unsigned ch=0;ch<16;++ch){
                const auto v=block.pcm[n][ch];
                if((n>=b.samples||ch>=b.channels)?v!=0:(v < -8388608||v>8388607))throw std::runtime_error("Invalid TrueHD Atmos signed24bit PCM inventory.");
            }
            ++sequence;if(b.duplicate)return;
            expected+=b.samples;
            const bool boundary=bound&&(b.boundary||meaning!=info.extra||count!=b.channels);
            if(boundary){timeline={};trim={};pending.clear();known.fill(false);bound=false;hmacUnverified=false;codecData=255;count=0;if(epoch)epoch();}
            hmacUnverified=hmacUnverified||info.hmacUnverified!=0;
            if(!bound)origin=b.firstSample;
            std::size_t consumed=0;
            for(unsigned i=0;i<info.packets;++i){
                const auto& packet=block.packets[i];
                if((packet.reserved!=0&&packet.reserved!=0x100&&!(profile==Profile::observedCodecData8&&packet.reserved==0x108))
                    ||packet.offset!=consumed||!packet.length||packet.length>info.bytes-consumed||packet.sampleOffset>65536)
                    throw std::runtime_error("Invalid TrueHD OAMD packet inventory.");
                if(packet.reserved)codecData=std::uint8_t(packet.reserved&255);
                if(b.firstSample-origin>UINT64_MAX-packet.sampleOffset)throw std::runtime_error("TrueHD metadata clock overflow.");
                consumed+=packet.length;std::array<char,1024> error{};std::uint32_t events=0;TrimState next{};
                const auto base=b.firstSample-origin+packet.sampleOffset;
                if(sparc_truehd_metadata(block.metadata.data()+packet.offset,packet.length,base,b.channels,&trim,
                    incoming.data(),incoming.size(),&events,&next,error.data(),error.size())!=0)
                    throw std::runtime_error(std::string("TrueHD OAMD: ")+error.data());
                if(events>incoming.size()||!validTrim(next)||pending.size()+events>2048|| (packet.sampleOffset&&next!=trim))
                    throw std::runtime_error("TrueHD metadata queue/trim timing exceeds the admitted contract.");
                trim=next;pending.insert(pending.end(),incoming.begin(),incoming.begin()+events);
                if(events)bound=true;
            }
            if(consumed!=info.bytes)throw std::runtime_error("TrueHD metadata bytes were not fully accounted for.");
            if(!bound)return; // Explicit codec priming until the first real object pose.
            count=b.channels;meaning=info.extra;
            std::stable_sort(pending.begin(),pending.end(),[](auto& a,auto& z){return a.sample<z.sample;});
            const auto first=b.firstSample-origin,last=first+b.samples;
            if(!pending.empty()&&pending.front().sample<first)throw std::runtime_error("Late TrueHD metadata cannot rewrite emitted audio.");
            const auto end=std::lower_bound(pending.begin(),pending.end(),last,[](auto& event,auto value){return event.sample<value;});
            due.assign(pending.begin(),end);pending.erase(pending.begin(),end);
            frames.resize(b.samples);pcm.resize(std::size_t(b.samples)*16);
            const float dialnorm=std::pow(10.f,(float(info.extra[1])-31.f)/20.f);
            std::size_t event=0;
            for(unsigned n=0;n<b.samples;++n){
                while(event<due.size()&&due[event].sample<=first+n){if(due[event].source>=b.channels)throw std::runtime_error("TrueHD object ID outside its PCM binding.");known[due[event++].source]=true;}
                for(unsigned ch=0;ch<16;++ch){
                    if(ch<b.channels&&!known[ch]&&block.pcm[n][ch]!=0)throw std::runtime_error("TrueHD object PCM precedes its initial metadata.");
                    pcm[n*16+ch]=float(block.pcm[n][ch])/8388608.f*dialnorm;
                }
            }
            timeline.process(first,pcm,due,frames);
            for(auto& frame:frames){frame.trim=trim;frame.trueHd={1,info.extra[1],3,std::uint8_t(hmacUnverified),codecData,info.extra,b.programme};}
            sink(frames);
        }catch(...){failed=true;throw;}
    }
    void push(std::span<const std::uint8_t> bytes){
        if(failed)throw std::runtime_error("TrueHD scene failed; restart required.");
        std::array<char,1024> error{};decoded={};
        if(sparc_truehd_atmos_process(native,bytes.data(),bytes.size(),decoded.pcm[0].data(),2560,decoded.packets.data(),8,
            decoded.metadata.data(),decoded.metadata.size(),&decoded.info,error.data(),error.size())!=0){failed=true;throw std::runtime_error(std::string("TrueHD Atmos: ")+error.data());}
        accept(decoded);
    }
};
TrueHdScene::TrueHdScene(PcmSink sink,EpochSink epoch,Profile profile):impl(std::make_unique<Impl>(std::move(sink),std::move(epoch),profile)){}
TrueHdScene::~TrueHdScene()=default;
void TrueHdScene::push(std::span<const std::uint8_t> bytes){impl->push(bytes);}
void TrueHdScene::accept(const TrueHdObjectBlock& block){impl->accept(block);}
unsigned TrueHdScene::channels()const noexcept{return impl->count;}
}
