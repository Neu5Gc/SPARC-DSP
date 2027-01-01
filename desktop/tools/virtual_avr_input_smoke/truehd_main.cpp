#include "VirtualAvr/MatBursts.h"
#include "VirtualAvr/TrueHdDecoder.h"
#include "VirtualAvr/AvrDecode.h"
#include "VirtualAvr/SpeakerTrim.h"
#include <algorithm>
#include <fstream>
#include <cstring>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <vector>
using namespace xtc::avr;
#include "truehd_object_checks.h"
namespace {
using Bytes=std::vector<std::uint8_t>;
void require(bool condition,const char* message){if(!condition)throw std::runtime_error(message);}
template<class F> void refused(F&& action,const char* message){bool failed=false;try{action();}catch(const std::exception&){failed=true;}require(failed,message);}
Bytes fixture(){
    std::ifstream file(std::string(SPARC_AVR_TEST_ROOT)+"/tools/virtual_avr_input_smoke/fixtures/truehd-fba.thd",std::ios::binary);
    require(bool(file),"TrueHD fixture missing");return {std::istreambuf_iterator<char>(file),{}};
}
std::vector<TrueHdBlock> direct(const Bytes& bytes,std::uint32_t presentation=TrueHdDecoder::highestPresentation){
    std::vector<TrueHdBlock> result;TrueHdDecoder decoder([&](const auto& block){result.push_back(block);},presentation);
    for(std::size_t offset=0;offset<bytes.size();){
        require(bytes.size()-offset>=8,"partial TrueHD test AU");
        const auto size=(((unsigned(bytes[offset])<<8)|bytes[offset+1])&0xfff)*2;
        require(size>=8&&size<=bytes.size()-offset,"invalid TrueHD test AU length");
        decoder.push(std::span(bytes).subspan(offset,size));offset+=size;
    }
    return result;
}
// Independent fixture writer: two elementary regions are laid out explicitly.
// No production deframer helper or constants are reused by the test encoder.
Bytes pack(const Bytes& units,std::size_t offset){
    constexpr std::size_t capacity=61376;
    Bytes flat(((offset+units.size()+capacity-1)/capacity)*capacity);
    std::copy(units.begin(),units.end(),flat.begin()+offset);
    Bytes wire;
    for(std::size_t first=0;first<flat.size();first+=capacity){
        Bytes payload(61424);
        const std::uint8_t s[]={7,158,0,3,132,1,1,1,128,0,86,165,59,244,129,131,73,128,119,224};
        const std::uint8_t m[]={195,193,66,73,59,250,130,131,73,128,119,224};
        const std::uint8_t e[]={195,194,192,196,0,0,0,0,0,0,0,0,0,0,151,17};
        std::copy(std::begin(s),std::end(s),payload.begin());
        std::copy(std::begin(m),std::end(m),payload.begin()+30708);
        std::copy(std::begin(e),std::end(e),payload.begin()+61408);
        std::copy_n(flat.begin()+first,30688,payload.begin()+20);
        std::copy_n(flat.begin()+first+30688,30688,payload.begin()+30720);
        const std::uint8_t header[]={0x72,0xf8,0x1f,0x4e,0x16,0,0xf0,0xef};
        wire.insert(wire.end(),std::begin(header),std::end(header));
        for(std::size_t i=0;i<payload.size();i+=2){wire.push_back(payload[i+1]);wire.push_back(payload[i]);}
        wire.insert(wire.end(),8,0);
    }
    return wire;
}
SparcPacketHeader matHeader(){
    SparcPacketHeader h{};h.magic=SPARC_AVR_MAGIC;h.version=SPARC_AVR_VERSION;h.header_bytes=sizeof h;
    h.qpc_frequency=10000000;h.generation=1;
    auto& f=h.format;f.transport=SparcMat10;f.carrier_rate=192000;f.content_rate=48000;
    f.channels=8;f.bits=f.valid_bits=16;f.block_align=16;f.channel_mask=0x63f;f.period_bytes=61440;f.dma_bytes=122880;
    f.wave_bytes=40;f.subformat={0x0c,0x0cea,0x10,{0x80,0,0,0xaa,0,0x38,0x9b,0x71}};
    const auto put16=[&](unsigned offset,unsigned value){f.wave[offset]=std::uint8_t(value);f.wave[offset+1]=std::uint8_t(value>>8);};
    put16(0,0xfffe);put16(2,8);std::memcpy(f.wave+4,&f.carrier_rate,4);
    const auto average=f.carrier_rate*16;std::memcpy(f.wave+8,&average,4);put16(12,16);put16(14,16);put16(16,22);put16(18,16);
    std::memcpy(f.wave+20,&f.channel_mask,4);std::memcpy(f.wave+24,&f.subformat,16);return h;
}
void packets(Decoder& decoder,SparcPacketHeader& h,const Bytes& bytes,std::size_t chunk){
    for(std::size_t offset=0;offset<bytes.size();offset+=chunk){
        const auto part=std::span(bytes).subspan(offset,std::min(chunk,bytes.size()-offset));h.payload_bytes=static_cast<std::uint32_t>(part.size());
        require(validatePacket(h,sizeof h+part.size()),"MAT1 test IPC is invalid");decoder.push(h,part);
        ++h.sequence;h.byte_position+=part.size();h.qpc+=1000;
    }
}
unsigned ipcChecks(const Bytes& raw,const std::vector<TrueHdBlock>& reference){
    unsigned cases=0;const auto wire=pack(raw,61336);
    for(const std::size_t fragment:{16u,128u,512u,65536u}){
        unsigned audible=0;std::vector<TrueHdBlock> result;
        Decoder decoder([&](auto pcm){audible+=static_cast<unsigned>(pcm.size());},{},[&](const auto& block){result.push_back(block);});
        auto h=matHeader();packets(decoder,h,wire,fragment);decoder.finish();
        require(result==reference&&audible==0,"MAT1 IPC changed PCM or entered audible BED/Scene");
        require(decoder.decodedChannels()==2&&decoder.decodedMask()==0&&decoder.pendingCarrierBytes()==0&&decoder.pendingAccessUnitBytes()==0,"MAT1 IPC inventory/pending state");
        ++cases;
    }
    {unsigned calls=0;Decoder decoder([](auto){throw std::runtime_error("MAT1 audible leak");},{},[&](auto&){++calls;});
        auto h=matHeader();packets(decoder,h,Bytes(wire.begin(),wire.begin()+61440),128);
        require(calls==0&&decoder.pendingAccessUnitBytes()==40,"MAT1 partial AU not retained");
        // Packet loss retires both carrier accumulation and codec state.
        ++h.sequence;packets(decoder,h,pack(raw,0),128);decoder.finish();
        require(calls==2&&decoder.discontinuities()==1,"MAT1 loss replayed stale partial AU");++cases;
    }
    {std::vector<TrueHdBlock> result;Decoder decoder([](auto){throw std::runtime_error("MAT1 audible leak");},{},[&](auto& block){result.push_back(block);});
        auto h=matHeader();packets(decoder,h,pack(raw,0),512);++h.generation;h.sequence=0;h.byte_position=0;
        packets(decoder,h,pack(raw,0),512);decoder.finish();
        require(result.size()==4&&result[0]==result[2]&&result[1]==result[3]&&decoder.discontinuities()==1,"MAT1 generation did not reset both parser and decoder");++cases;
    }
    {unsigned calls=0;Decoder decoder([](auto){throw std::runtime_error("MAT1 audible leak");},{},[&](auto&){++calls;});
        auto h=matHeader();h.flags=SparcProtected;refused([&]{packets(decoder,h,pack(raw,0),512);},"protected MAT1 decoded");require(calls==0,"protected MAT1 emitted PCM");++cases;
    }
    {Decoder decoder([](auto){throw std::runtime_error("MAT1 audible leak");});auto h=matHeader();
        refused([&]{packets(decoder,h,pack(raw,0),512);},"MAT1 automatically entered audible renderer");++cases;
    }
    for(const unsigned tag:{0x10cu,0x30cu}){
        Decoder decoder([](auto){},{},[](auto&){throw std::runtime_error("wrong MAT version emitted PCM");});
        auto h=matHeader();h.format.subformat.data1=tag;std::memcpy(h.format.wave+24,&h.format.subformat,16);
        refused([&]{packets(decoder,h,pack(raw,0),512);},"MAT2 subtype accepted as MAT1");++cases;
    }
    {Decoder decoder([](auto){},{},[](auto&){});auto h=matHeader();h.format.content_rate=96000;
        refused([&]{packets(decoder,h,pack(raw,0),512);},"TrueHD source rate ignored negotiated descriptor");++cases;
    }
    for(unsigned count:{0u,2u,8u,17u}){
        std::vector<TrueHdBlock> result;Decoder decoder([](auto){throw std::runtime_error("MAT1 audible leak");},{},[&](auto& b){result.push_back(b);});
        auto h=matHeader();auto& f=h.format;f.wave_bytes=52;f.wave[16]=34;
        std::memcpy(f.wave+40,&f.content_rate,4);std::memcpy(f.wave+44,&count,4);
        if(count==2){packets(decoder,h,pack(raw,0),512);decoder.finish();require(result==reference,"MAT1 extended descriptor changed decoded content");}
        else{refused([&]{packets(decoder,h,pack(raw,0),512);},"bad MAT1 decoded-content descriptor accepted");require(result.empty(),"mismatched content descriptor emitted PCM");}
        ++cases;
    }
    return cases;
}
void checks(){
    trueHdObjectChecks();
    const auto raw=fixture();require(raw.size()==104,"pinned FBA fixture size changed");
    const auto reference=direct(raw);require(reference.size()==2,"TrueHD unit count");
    std::uint64_t hash=0xcbf29ce484222325ULL;
    for(const auto& out:reference){
        require(out.info.rate==48000&&out.info.channels==2&&out.info.samples==40&&out.info.presentation==0,"TrueHD typed inventory");
        require(out.info.labels[0]==TrueHdChannel::L&&out.info.labels[1]==TrueHdChannel::R,"TrueHD named channel identity");
        for(unsigned n=0;n<out.info.samples;++n)for(unsigned ch=0;ch<out.info.channels;++ch){
            const auto bits=static_cast<std::uint32_t>(out.pcm[n][ch]);
            for(unsigned shift=0;shift<32;shift+=8)hash=(hash^((bits>>shift)&255))*0x100000001b3ULL;
        }
    }
    require(hash==0x5e248070c1ef30e5ULL,"TrueHD pinned 24-bit reference mismatch");
    unsigned cases=0;
    for(const std::size_t position:{0u,30648u,61336u})for(const std::size_t chunk:{1u,7u,16u,127u,128u,512u,65536u}){
        auto wire=pack(raw,position);wire.insert(wire.begin(),16,0);
        std::vector<TrueHdBlock> output;TrueHdDecoder decoder([&](const auto& b){output.push_back(b);});
        MatBursts mat;
        for(std::size_t i=0;i<wire.size();i+=chunk)mat.push(std::span(wire).subspan(i,std::min(chunk,wire.size()-i)),[&](auto au){decoder.push(au);});
        mat.finish();require(mat.pendingCarrierBytes()==0&&mat.pendingAccessUnitBytes()==0,"MAT1 pending data after complete input");
        require(output==reference,"MAT1 fragmentation/marker/frame-boundary changed TrueHD PCM/metadata");++cases;
    }
    auto good=pack(raw,0);
    for(std::size_t offset:{4u,6u,8u,30716u,61416u,61432u}){
        auto bad=good;bad[offset]^=1;MatBursts mat;unsigned calls=0;
        const auto sink=[&](auto){++calls;};
        refused([&]{mat.push(bad,sink);},"malformed MAT1 accepted");require(calls==0,"malformed MAT1 emitted AU before validation");
        refused([&]{mat.push(good,sink);},"poisoned MAT1 state continued");
        mat.reset();mat.push(good,sink);mat.finish();require(calls==2,"MAT1 reset did not recover exact AUs");++cases;
    }
    {MatBursts mat;mat.push(std::span(good).first(100),[](auto){});refused([&]{mat.finish();},"partial carrier EOF accepted");++cases;}
    {const auto crossing=pack(raw,61336);MatBursts mat;mat.push(std::span(crossing).first(61440),[](auto){});
        require(mat.pendingAccessUnitBytes()==40,"cross-frame AU lost");refused([&]{mat.finish();},"incomplete AU EOF accepted");
        mat.reset();unsigned calls=0;mat.push(good,[&](auto){++calls;});mat.finish();require(calls==2,"stale partial AU after reset");++cases;}
    {MatBursts mat;Bytes noise(2*1024*1024,0x55);mat.push(noise,[](auto){throw std::runtime_error("noise emitted an AU");});
        require(mat.pendingCarrierBytes()<=3&&mat.pendingAccessUnitBytes()==0,"unbounded MAT1 sync search");++cases;}
    for(unsigned selected:{1u,2u,3u}){refused([&]{direct(raw,selected);},"missing presentation silently fell back");++cases;}
    {auto corrupt=raw;corrupt[14]^=1;refused([&]{direct(corrupt);},"TrueHD major CRC accepted");++cases;}
    {unsigned calls=0;TrueHdDecoder decoder([&](auto&){++calls;});Bytes malformed(8);
        refused([&]{decoder.push(malformed);},"bad TrueHD AU accepted");
        refused([&]{decoder.push(std::span(raw).first(84));},"poisoned TrueHD decoder continued");require(calls==0,"failed decoder emitted PCM");++cases;}
    require(direct(raw)==reference,"fresh TrueHD decoder did not recover");
    cases+=ipcChecks(raw,reference);
    std::cout<<"PASS MAT1/TrueHD cases="<<cases<<" units=2 sourceSamples=80 signed24bitFnv64=5e248070c1ef30e5; reference boundary only, Atmos render unverified\n";
}
}

#include "timeline_checks.h"
#include "../../driver/src/acx/test_wave.h"

void checkDdpCarrier()
{
    std::ifstream file(std::string(SPARC_AVR_TEST_ROOT)+
        "/tools/virtual_avr_input_smoke/fixtures/ddp-dependent-cs.eac3",std::ios::binary);
    const Bytes raw{std::istreambuf_iterator<char>(file),{}};
    require(raw.size()==8192,"Missing E-AC-3 fixture");
    Bytes period(24576);
    const auto word=[&](unsigned at,unsigned value){
        period[at]=std::uint8_t(value);
        period[at+1]=std::uint8_t(value>>8);
    };
    word(0,0xf872);word(2,0x4e1f);word(4,0x15);word(6,unsigned(raw.size()));
    for(size_t n=0;n<raw.size();++n)period[8+(n^1)]=raw[n];
    for(auto subtype:{0xau,0x10au}){
        auto header=matHeader();
        Wave wave(subtype,2,192000,3);
        require(wave.accept(header.format),"ACX rejected DD+");
        header.format.period_bytes=12288;
        header.format.dma_bytes=24576;
        unsigned samples=0;
        Decoder decoder([&](std::span<const Frame> frames){
            for(const auto& frame:frames)
                require(!frame.objects && frame.bedMask==0x104,"Carrier fabricated JOC objects");
            samples+=unsigned(frames.size());
        });
        packets(decoder,header,period,1024);
        decoder.finish();
        require(samples==1536 && decoder.decodedChannels()==2,"DD+ PCM clock or inventory");
    }
}


int main()
{
    try {
        checkDdpCarrier();
        timelineChecks();
        checks();
        return 0;
    } catch(const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
