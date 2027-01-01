#include "BedDecoder.h"
#include <bit>
#include <cmath>
#include <string>
namespace xtc::avr {
namespace {
struct BedInfo {std::uint32_t version,samples,channels,mask;std::uint64_t firstSample;BedMetadata metadata;};
static_assert(sizeof(BedInfo)==40);
extern "C" int sparc_dolby_stream_kind(const std::uint8_t*,size_t,char*,size_t);
extern "C" void* sparc_bed_create();
extern "C" void sparc_bed_destroy(void*);
extern "C" int sparc_bed_process(void*,const std::uint8_t*,size_t,float*,size_t,BedInfo*,char*,size_t);
}
DolbyStreamKind dolbyStreamKind(std::span<const std::uint8_t> bytes) {
    std::array<char,512> error{};
    const auto result=sparc_dolby_stream_kind(bytes.data(),bytes.size(),error.data(),error.size());
    if(result<1||result>3)throw std::runtime_error(std::string("Dolby stream: ")+error.data());
    return static_cast<DolbyStreamKind>(result);
}
struct BedDecoder::Impl {
    void* decoder=sparc_bed_create();PcmSink sink;EpochSink onEpoch;
    std::vector<float> pcm=std::vector<float>(1536*16);
    std::vector<Frame> frames=std::vector<Frame>(1536);
    std::uint64_t expected=0;unsigned channels=0,mask=0;
    Impl(PcmSink s,EpochSink e):sink(std::move(s)),onEpoch(std::move(e)) {
        if(!decoder)throw std::runtime_error("Cannot allocate channel decoder.");
    }
    ~Impl(){sparc_bed_destroy(decoder);}
    void process(std::span<const std::uint8_t> bytes) {
        BedInfo info{};std::array<char,512> error{};
        const auto decode=[&]{return sparc_bed_process(decoder,bytes.data(),bytes.size(),pcm.data(),pcm.size(),&info,error.data(),error.size());};
        auto result=decode();
        if(result==1){
            sparc_bed_destroy(decoder);decoder=sparc_bed_create();expected=0;
            if(!decoder)throw std::runtime_error("Cannot restart channel decoder.");
            if(onEpoch)onEpoch();result=decode();
        }
        if(result!=0)throw std::runtime_error(std::string("Dolby channel decode: ")+error.data());
        if(info.version!=1||info.samples!=1536||info.firstSample!=expected||!info.mask||(info.mask&~supportedBedMask)
           ||info.channels!=std::popcount(info.mask)||!validBedMetadata(info.metadata))
            throw std::runtime_error("Dolby channel output clock/ABI mismatch.");
        for(size_t n=0;n<frames.size();++n){
            auto& frame=frames[n];frame={};frame.bedMask=info.mask;frame.bed=info.metadata;
            for(unsigned ch=0;ch<16;++ch){
                const auto value=pcm[n*16+ch];if(!std::isfinite(value))throw std::runtime_error("Nonfinite channel PCM.");
                if((ch>=bedSpeakerBits.size()||!(info.mask&bedSpeakerBits[ch]))&&value!=0)
                    throw std::runtime_error("PCM appears outside its named channel inventory.");
                frame[ch]=value;
            }
        }
        expected+=info.samples;channels=info.channels;mask=info.mask;sink(frames);
    }
};
BedDecoder::BedDecoder(PcmSink s,EpochSink e):impl(std::make_unique<Impl>(std::move(s),std::move(e))){}
BedDecoder::~BedDecoder()=default;
void BedDecoder::push(std::span<const std::uint8_t> bytes){impl->process(bytes);}
unsigned BedDecoder::channels() const noexcept{return impl->channels;}
unsigned BedDecoder::mask() const noexcept{return impl->mask;}
}
