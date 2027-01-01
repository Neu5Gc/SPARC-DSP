#include "TrueHdDecoder.h"
#include <algorithm>
#include <stdexcept>
#include <string>
#include <utility>
namespace xtc::avr {
namespace {
extern "C" void* sparc_truehd_create(std::uint32_t);
extern "C" void sparc_truehd_destroy(void*);
extern "C" int sparc_truehd_process(void*,const std::uint8_t*,std::size_t,std::int32_t*,std::size_t,TrueHdInfo*,char*,std::size_t);
}
struct TrueHdDecoder::Impl {
    void* decoder;Sink sink;TrueHdBlock output;
    std::uint64_t sequence=0,samples=0;bool failed=false;
    explicit Impl(Sink s,std::uint32_t presentation):decoder(sparc_truehd_create(presentation)),sink(std::move(s)) {
        if(!decoder)throw std::runtime_error("Cannot create TrueHD decoder/presentation.");
    }
    ~Impl(){sparc_truehd_destroy(decoder);}
    void push(std::span<const std::uint8_t> bytes){
        if(failed)throw std::runtime_error("TrueHD decoder failed; create a fresh parser/decoder pair.");
        try{
            std::array<char,1024> error{};output={};
            if(sparc_truehd_process(decoder,bytes.data(),bytes.size(),output.pcm[0].data(),2560,&output.info,error.data(),error.size())!=0)
                throw std::runtime_error(std::string("TrueHD: ")+error.data());
            const auto& info=output.info;
            if(info.version!=1||info.samples==0||info.samples>160||info.channels==0||info.channels>16
                ||info.sequence!=sequence||info.firstSample!=samples||info.presentation>2||info.duplicate>1||(info.boundary&~7u)
                ||std::any_of(info.programme.reserved.begin(),info.programme.reserved.end(),[](auto b){return b!=0;}))
                throw std::runtime_error("TrueHD decoder ABI/clock mismatch.");
            for(unsigned ch=0;ch<16;++ch){
                const auto label=static_cast<unsigned>(info.labels[ch]);
                if(ch<info.channels?(label<1||label>24):label!=0)throw std::runtime_error("Unknown TrueHD channel identity.");
                for(unsigned n=0;n<160;++n){
                    const auto value=output.pcm[n][ch];
                    if((n>=info.samples||ch>=info.channels)?value!=0:(value < -8388608||value>8388607))
                        throw std::runtime_error("Invalid TrueHD 24-bit PCM inventory.");
                }
            }
            ++sequence;if(!info.duplicate)samples+=info.samples;
            // Duplicate PCM is identified but not emitted twice.
            if(!info.duplicate)sink(output);
        }catch(...){failed=true;throw;}
    }
};
TrueHdDecoder::TrueHdDecoder(Sink sink,std::uint32_t presentation):impl(std::make_unique<Impl>(std::move(sink),presentation)){}
TrueHdDecoder::~TrueHdDecoder()=default;
void TrueHdDecoder::push(std::span<const std::uint8_t> bytes){impl->push(bytes);}
}
