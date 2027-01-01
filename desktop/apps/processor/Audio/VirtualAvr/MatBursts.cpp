#include "MatBursts.h"
#include <algorithm>
#include <array>
#include <stdexcept>

namespace xtc::avr {
namespace {
// Published MAT1 wire constants, independently implemented deframing.
// See third_party/truehd/SPARC_NOTES.md for source and acceptance boundaries.
constexpr std::array<std::uint8_t,20> start {0x07,0x9e,0,3,0x84,1,1,1,0x80,0,0x56,0xa5,0x3b,0xf4,0x81,0x83,0x49,0x80,0x77,0xe0};
constexpr std::array<std::uint8_t,12> middle {0xc3,0xc1,0x42,0x49,0x3b,0xfa,0x82,0x83,0x49,0x80,0x77,0xe0};
constexpr std::array<std::uint8_t,16> end {0xc3,0xc2,0xc0,0xc4,0,0,0,0,0,0,0,0,0,0,0x97,0x11};
unsigned le16(const std::uint8_t* p){return p[0]|(unsigned(p[1])<<8);}
}
void MatBursts::reset() noexcept {
    carrier.clear();elementary.clear();expected=0;carrierLocked=majorLocked=failed=false;
}
void MatBursts::finish() const {
    if(failed)throw std::runtime_error("MAT1 state is poisoned; reset required.");
    if(!carrier.empty()||!elementary.empty())throw std::runtime_error("Truncated MAT1 carrier/access unit at explicit EOF.");
}
void MatBursts::payload(std::span<const std::uint8_t> bytes,const Sink& sink){
    for(auto value:bytes){
        elementary.push_back(value);
        if(!majorLocked){
            if(elementary.size()<8)continue;
            const auto* p=elementary.data();
            const auto length=(((unsigned(p[0])<<8)|p[1])&0xfff)*2;
            if(p[4]==0xf8&&p[5]==0x72&&p[6]==0x6f&&p[7]==0xba&&length>=32&&length<=8190){
                majorLocked=true;expected=length;
            }else{
                // AU headers are word aligned, including after all MAT codes.
                elementary.erase(elementary.begin(),elementary.begin()+2);continue;
            }
        }
        if(!expected){
            if(elementary.size()<2)continue;
            if(elementary[0]==0&&elementary[1]==0){elementary.clear();continue;}
            expected=(((unsigned(elementary[0])<<8)|elementary[1])&0xfff)*2;
            if(expected<8||expected>8190)throw std::runtime_error("Invalid MAT1 TrueHD access-unit length.");
        }
        if(elementary.size()==expected){sink(elementary);elementary.clear();expected=0;}
    }
}
void MatBursts::burst(const Sink& sink){
    if(le16(carrier.data())!=0xf872||le16(carrier.data()+2)!=0x4e1f
        ||le16(carrier.data()+4)!=0x16||le16(carrier.data()+6)!=61424)
        throw std::runtime_error("Invalid MAT1 IEC61937 header/type/byte length; MAT2 is not MAT1.");
    if(std::any_of(carrier.begin()+61432,carrier.end(),[](auto byte){return byte!=0;}))
        throw std::runtime_error("Nonzero MAT1 IEC61937 tail padding.");
    // Wire words are little endian; the MAT payload and TrueHD are big endian.
    for(std::size_t i=8;i<61432;i+=2)std::swap(carrier[i],carrier[i+1]);
    const auto* p=carrier.data()+8;
    if(!std::equal(start.begin(),start.end(),p)||!std::equal(middle.begin(),middle.end(),p+30708)
        ||!std::equal(end.begin(),end.end(),p+61408))
        throw std::runtime_error("MAT1 fixed code mismatch; payload was not decoded.");
    // Validate the entire burst before emitting any AU from it. A partial AU
    // may cross the middle marker or continue in the following MAT burst.
    payload({p+20,30708-20},sink);
    payload({p+30720,61408-30720},sink);
    // Before the initial major sync, zero padding is not an incomplete AU.
    if(!majorLocked&&std::all_of(elementary.begin(),elementary.end(),[](auto b){return b==0;}))elementary.clear();
}
void MatBursts::push(std::span<const std::uint8_t> bytes,const Sink& sink){
    if(failed)throw std::runtime_error("MAT1 state is poisoned; reset required.");
    try{
        for(auto value:bytes){
            carrier.push_back(value);
            if(!carrierLocked){
                if(carrier.size()<4)continue;
                if(le16(carrier.data())==0xf872&&le16(carrier.data()+2)==0x4e1f)carrierLocked=true;
                else{carrier.erase(carrier.begin());continue;}
            }
            if(carrier.size()==61440){burst(sink);carrier.clear();}
        }
    }catch(...){failed=true;throw;}
}
}
