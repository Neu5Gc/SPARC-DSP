// SPDX-License-Identifier: Apache-2.0
#pragma once
#include "Objects/Mat21Input.h"
#include <algorithm>
#include <cstring>

namespace game
{
using namespace sparc::objects;
struct Stereo { float l{}, r{}; };

inline bool supported(unsigned count, unsigned mask)
{
    return (count == 2 && (!mask || mask == 3)) ||
           (count == 6 && (mask == 0x3f || mask == 0x60f)) ||
           (count == 8 && mask == 0x63f);
}

// Windows 7.1 lists back before side. In 5.1 the mask selects one pair.
inline Bed unpack(const float* p, unsigned count, unsigned mask)
{
    Bed bed{};
    if (p && supported(count,mask))
    {
        std::copy_n(p, count, bed.begin());
        if (count == 8 || (count == 6 && mask == 0x3f)) { std::swap(bed[SL], bed[BL]); std::swap(bed[SR], bed[BR]); }
        for (auto& x : bed) x = std::isfinite(x) ? std::clamp(x,-4.f,4.f) : 0.f;
    }
    return bed;
}

// Generic headphone cues, not measured HRTFs. Each pair uses a different
// contralateral delay and shadow. Rear and upper pairs have distinct early taps.
class Phones
{
    std::array<Bed,128> line{};
    unsigned pos{};
    std::array<float,10> shadow{};
public:
    Stereo mix(const Bed& bed, bool spatial)
    {
        line[pos] = bed;
        Stereo out{bed[C]*.7071f + bed[LFE]*.35f,bed[C]*.7071f + bed[LFE]*.35f};
        constexpr unsigned lane[]{FL,SL,BL,TFL,TBL};
        constexpr unsigned itd[]{14,30,17,10,12};
        constexpr unsigned tap[]{0,0,43,7,27};
        constexpr float scale[]{1,.78f,.75f,.72f,.69f};
        for (unsigned pair=0; pair<5; ++pair)
            for (unsigned side=0; side<2; ++side)
            {
                const unsigned k=lane[pair]+side;
                float& nearEar = side ? out.r : out.l;
                float& farEar = side ? out.l : out.r;
                nearEar += scale[pair]*bed[k];
                if (!spatial) continue;
                float& filtered=shadow[pair*2+side];
                filtered += .38f*(line[(pos+128-itd[pair])%128][k]-filtered);
                farEar += filtered*(pair==1 ? .22f : .43f);
                if (tap[pair]) nearEar -= .20f*line[(pos+128-tap[pair])%128][k];
            }
        pos=(pos+1)%128;
        return out;
    }
};

// A small elastic queue absorbs different input and output hardware clocks.
// A single streaming worker owns all samples. No cross-thread buffer access.
class Queue
{
    static constexpr unsigned capacity=8192, target=1440;
    std::array<Stereo,capacity> ring{};
    unsigned head{}, size{};
    double phase{};
    float gain{};
    bool primed{};
    Phones phones;
public:
    void reset()
    {
        size=head=0;
        phase=gain=0;
        primed=false;
        phones={};
    }
    unsigned ready() const { return size; }
    bool add(const Bed& b, bool spatial)
    {
        if (size==capacity) { reset(); return false; }
        ring[(head+size++)%capacity]=phones.mix(b,spatial);
        return true;
    }
    Stereo pop(float volume)
    {
        if (!primed && size<target) return {};
        if (size<2) { reset(); return {}; }
        primed=true;
        const auto a=ring[head], b=ring[(head+1)%capacity];
        gain+=.008f*(.42f*std::clamp(volume,0.f,1.f)-gain);
        const auto sample=[&](float x,float y) {
            return std::clamp(std::lerp(x,y,float(phase))*gain,-.97f,.97f);
        };
        Stereo result{sample(a.l,b.l),sample(a.r,b.r)};
        phase+=1.0+std::clamp((double(size)-target)/240000.0,-.005,.005);
        const unsigned n=unsigned(phase);
        phase-=n;
        head=(head+n)%capacity;
        size-=n;
        return result;
    }
};

using Bytes=std::span<const std::uint8_t>;
inline std::uint32_t field(Bytes data,unsigned offset)
{
    std::uint32_t x;
    std::memcpy(&x,data.data()+offset,4);
    return x;
}
inline std::uint64_t wide(Bytes data,unsigned offset)
{
    return field(data,offset) | (std::uint64_t(field(data,offset+4))<<32);
}
enum class Result { waiting, playing, muted, blocked, invalid, lost, other };
inline bool envelope(Bytes data)
{
    return data.size()>=208 && field(data,0)==0x52564153 &&
           field(data,4)==1 && field(data,8)==208;
}
inline Result status(Bytes s)
{
    if (s.size()!=208 || !envelope(s) || field(s,12)>1 ||
        field(s,68)!=64 || field(s,64)>64 || (field(s,76)&~127u)) return Result::invalid;
    if (field(s,72) || (field(s,76)&16)) return Result::blocked;
    return field(s,12) ? Result::playing : Result::waiting;
}

class Receiver
{
    std::array<std::uint8_t,Mat21Input::bytes> buffer{};
    Mat21Input decoder;
    Mat21Input::Output output{};
    unsigned used{};
    std::array<std::uint8_t,208> last{};
    bool linked{};
    bool aligned{};
    static bool format(Bytes s)
    {
        constexpr std::uint8_t guid[]{12,3,0,0,234,12,16,0,128,0,0,170,0,56,155,113};
        const auto dma=field(s,112), period=field(s,116), len=field(s,136);
        return field(s,80)==3 && field(s,84)==192000 &&
            (field(s,88)==0 || field(s,88)==48000) && field(s,92)==8 &&
            field(s,96)==16 && field(s,100)==16 && field(s,104)==16 && field(s,108)==1599 &&
            dma && dma<=1048576 && period && period<=dma && !(dma%16) && !(period%16) &&
            !std::memcmp(s.data()+120,guid,16) && !field(s,140) &&
            (len==40 || len==52) && field(s,144)==0x0008fffe && field(s,148)==192000 &&
            field(s,152)==3072000 && field(s,156)==0x00100010 &&
            field(s,160)==0x00100000+len-18 && field(s,164)==1599 &&
            !std::memcmp(s.data()+168,guid,16) && (len==40 || field(s,184)==48000);
    }
public:
    void reset(Queue& q)
    {
        q.reset();
        decoder.reset();
        linked=aligned=false;
        used=0;
    }

    // Gate each packet against a fresh driver snapshot and connection clock.
    Result receive(Bytes s, Bytes packet, std::uint64_t since, std::uint64_t frequency,
                   Queue& q, bool spatial)
    {
        const auto fail=[&](Result code){reset(q);return code;};
        const auto state=status(s);
        if (state!=Result::playing) return fail(state);
        if (!envelope(packet) || packet.size()<=208 || packet.size()>208+65536 ||
            field(packet,12)!=packet.size()-208 || packet.size()%16 || field(packet,76))
            return fail(Result::invalid);
        const auto flags=field(packet,72);
        if (flags&16) return fail(Result::blocked);
        if (flags&~1u || wide(packet,16)!=wide(s,16)) return fail(Result::lost);
        if (!format(packet) || !format(s) ||
            std::memcmp(packet.data()+80,s.data()+80,128)) return fail(Result::other);
        const auto stamp=wide(packet,40);
        if (!frequency || wide(packet,48)!=frequency || stamp<since ||
            double(stamp-since)*3072000 < double(field(packet,112))*double(frequency))
            return fail(Result::waiting);
        if (flags || (linked && (wide(last,16)!=wide(packet,16) ||
            wide(last,24)+1!=wide(packet,24) ||
            wide(last,32)+field(last,12)!=wide(packet,32) || stamp<wide(last,40) ||
            wide(last,56)!=wide(packet,56) || wide(last,64)!=wide(packet,64) ||
            std::memcmp(last.data()+80,packet.data()+80,128)))) reset(q);
        std::copy_n(packet.begin(),208,last.begin());
        linked=true;
        bool produced=false;
        for (const auto byte : packet.subspan(208))
        {
            if (!aligned && used<6)
            {
                constexpr unsigned sync[]{0x72,0xf8,0x1f,0x4e,0x16,0};
                if (byte!=sync[used])
                {
                    used=0;
                    if (byte!=sync[0]) continue;
                }
            }
            buffer[used++]=byte;
            if (used!=buffer.size()) continue;
            used=0;
            if (decoder.render(buffer,Mat21Input::Access::clear,output)!=Mat21Input::Status::ok)
                return fail(Result::muted);
            aligned=produced=true;
            for (const auto& frame : output)
                if (!q.add(frame,spatial)) return fail(Result::lost);
        }
        return produced ? Result::playing : Result::waiting;
    }
};
}
