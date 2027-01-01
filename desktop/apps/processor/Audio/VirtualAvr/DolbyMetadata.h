#pragma once
#include <array>
#include <cstdint>
#include "TrueHdDecoder.h"

namespace xtc::avr {
struct TrueHdMetadata {
    std::uint8_t version=0,dialnorm=0,policy=0,hmacUnverified=0;
    std::uint8_t codecData=255; // Absent=255. Code8 is an explicitly selected experimental diagnostic profile.
    std::array<std::uint8_t,16> channelMeaning{};
    TrueHdProgramme programme{};
    bool operator==(const TrueHdMetadata&)const=default;
};
inline bool validTrueHdMetadata(const TrueHdMetadata& m)noexcept {
    return m.version==1&&m.dialnorm>=1&&m.dialnorm<=31&&m.policy==3&&m.hmacUnverified<=1&&(m.codecData==255||m.codecData==0||m.codecData==8)
        &&m.channelMeaning[1]==m.dialnorm&&m.channelMeaning[3]>=1&&m.channelMeaning[3]<=15&&m.channelMeaning[4]==1&&m.channelMeaning[5]==1;
}
// Channel-programme metadata is separate from object trims and user volume.
// policy bits: 1 dialnorm applied, 2 DRC disabled, 4 compr present.
struct BedMetadata {
    std::uint8_t codec=0,acmod=0,bsmod=255,dialnorm=31,compr=255;
    std::array<std::uint8_t,6> downmix{255,255,255,255,255,255};
    std::uint8_t policy=3;
    bool operator==(const BedMetadata&) const=default;
    bool hasDownmix() const noexcept {for(auto code:downmix)if(code!=255)return true;return false;}
};
static_assert(sizeof(BedMetadata)==12);
inline bool validBedMetadata(const BedMetadata& m) noexcept {
    if(m.codec<1||m.codec>2||m.acmod<1||m.acmod>7||m.dialnorm>31
       ||(m.bsmod!=255&&m.bsmod>7)||(m.policy&3)!=3||(m.policy&~7))return false;
    for(auto code:m.downmix)if(code!=255&&code>31)return false;
    return true;
}
// Receiver/renderer contract v2. Preserve raw controls, including absent vs
// default vs disabled. These are neither per-object gain nor output volume.
struct TrimConfig {
    std::uint8_t mode=0,presence=0;
    std::array<std::uint8_t,5> codes{}; // centre, surround, height, top/bottom, listener
    std::uint8_t reserved=0;
    bool operator==(const TrimConfig&) const=default;
};
struct TrimState {
    std::uint32_t wire=0,warp=0,global=0,disabledObjects=0;
    std::array<TrimConfig,9> configs{};
    bool operator==(const TrimState&) const=default;
};
static_assert(sizeof(TrimConfig)==8 && sizeof(TrimState)==88);

inline bool validTrim(const TrimState& t) noexcept {
    if(t.wire>2 || t.warp>(t.wire==2?3u:1u) || t.global>2 || t.disabledObjects>65535)return false;
    if(t.wire==0 && (t.warp||t.global||t.disabledObjects))return false;
    for(const auto& c:t.configs){
        if(c.mode>2 || c.presence>31 || c.reserved || (t.global!=2 && c.mode))return false;
        if(c.mode!=2 && c.presence)return false;
        for(unsigned i=0;i<5;++i){
            if(c.codes[i]>(i<3?15:31) || (!(c.presence&(1u<<i))&&c.codes[i]))return false;
            if((i==1||i==2) && (c.presence&(1u<<i)) && c.codes[i]<4)return false;
        }
    }
    return true;
}
enum class DolbyRenderTarget { speakers, directBinaural };
// SpeakerTrim owns applicability using the prepared output layout. A target
// flag alone cannot select one of the nine layout-dependent configurations.
}
