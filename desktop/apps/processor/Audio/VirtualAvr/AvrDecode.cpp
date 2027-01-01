#include "AvrDecode.h"
#include "Mat21Receiver.h"
#include "ObjectDecoder.h"
#include "BedDecoder.h"
#include "MatBursts.h"
#include "TrueHdScene.h"
#include "TransportState.h"
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <limits>
#include <string>

namespace xtc::avr
{
namespace
{
constexpr auto speakers=bedSpeakerBits;
unsigned word (const std::uint8_t* p) { return p[0] | (unsigned (p[1]) << 8); }
bool pcmGuid (const SparcGuid& g, unsigned tag)
{
    constexpr std::uint8_t tail[8] {0x80,0,0,0xaa,0,0x38,0x9b,0x71};
    return g.data1 == tag && g.data2 == 0 && g.data3 == 0x10 && std::memcmp (g.data4, tail, 8) == 0;
}
bool ddpGuid (const SparcGuid& g, unsigned transport)
{
    auto t = g; t.data2 = 0;
    return g.data2 == 0x0cea && pcmGuid (t, transport == SparcDdp ? 0x0a : 0x10a);
}
}

Frame mapFrame (const float* source, unsigned channels, unsigned mask)
{
    if (! channels || channels > 8 || (mask & ~supportedBedMask) || std::popcount (mask) != channels)
        throw std::runtime_error ("Unsupported PCM speaker mask; channel identity was not guessed.");
    Frame out {}; unsigned index = 0;
    // WAVEFORMAT channel order follows increasing mask bits, not receiver-lane order.
    for (unsigned bit=1;bit<=1024;bit<<=1)
        if(mask&bit)
        {
            const auto lane=std::size_t(std::find(speakers.begin(),speakers.end(),bit)-speakers.begin());
            auto value = source[index++];
            if (! std::isfinite (value)) throw std::runtime_error ("Non-finite decoded PCM.");
            out[lane] = value;
        }
    if(mask&256)out.bedMask=mask;
    return out;
}

bool validatePacket (const SparcPacketHeader& h, std::size_t size) noexcept
{
    const auto& f = h.format;
    if (h.magic != SPARC_AVR_MAGIC || h.version != SPARC_AVR_VERSION || h.header_bytes != sizeof h
        || h.payload_bytes == 0 || h.payload_bytes > SPARC_AVR_PAYLOAD || size != sizeof h + h.payload_bytes
        || f.reserved || h.reserved || (f.wave_bytes!=40 && f.wave_bytes!=52)
        || ! h.qpc_frequency || ! f.block_align || f.block_align>64 || h.payload_bytes % f.block_align
        || h.byte_position % f.block_align || !f.carrier_rate || (h.flags&~knownTransportFlags)
        || !f.period_bytes || f.period_bytes>262144 || f.period_bytes%f.block_align || f.dma_bytes!=2*f.period_bytes
        || f.transport<SparcPcm || f.transport>SparcAc3
        || h.byte_position > UINT64_MAX - h.payload_bytes || h.sequence == UINT64_MAX)
        return false;
    // Require metadata to agree with the actual accepted WAVEFORMATEXTENSIBLE.
    const auto* w = f.wave;
    std::uint32_t rate = 0, average=0, mask = 0; SparcGuid sub {};
    std::memcpy (&rate, w + 4, 4); std::memcpy (&average,w+8,4); std::memcpy (&mask, w + 20, 4); std::memcpy (&sub, w + 24, 16);
    if(std::uint64_t(rate)*f.block_align!=average)return false;
    if(f.wave_bytes==52){std::uint32_t content=0;std::memcpy(&content,w+40,4);if(content!=f.content_rate)return false;}
    return word (w) == 0xfffe && word (w + 2) == f.channels && rate == f.carrier_rate
        && word (w + 12) == f.block_align && word (w + 14) == f.bits
        && word (w + 16) + 18u == f.wave_bytes && word (w + 18) == f.valid_bits
        && mask == f.channel_mask && std::memcmp (&sub, &f.subformat, sizeof sub) == 0;
}

void DdpBursts::push (std::span<const std::uint8_t> data, const Sink& sink)
{
    // Small bounded accumulator, regardless of packet fragmentation. No file IO.
    const std::size_t period = ac3?6144:24576;
    for (const auto b : data)
    {
        buffered.push_back (b);
        if (! synced)
        {
            if (buffered.size() < 4) continue;
            if (word (buffered.data()) == 0xf872 && word (buffered.data() + 2) == 0x4e1f) synced = true;
            else { buffered.erase (buffered.begin()); continue; }
        }
        if (buffered.size() != period) continue;
        const auto pc=word(buffered.data()+4);
        const bool validType=ac3?((pc&0x1f)==1&&(pc&~0x701u)==0):pc==0x15;
        if (word (buffered.data()) != 0xf872 || word (buffered.data() + 2) != 0x4e1f || !validType)
            throw std::runtime_error ("Invalid Dolby IEC61937 burst header.");
        // IEC61937 type 0x15 expresses Pd in BYTES, not bits.
        const auto length=word(buffered.data()+6);
        if(ac3&&(length&15))throw std::runtime_error("Invalid AC-3 IEC61937 bit length.");
        const auto bytes = ac3?length/8:length;
        if (bytes < 6 || bytes > period - 8 || (bytes & 1))
            throw std::runtime_error ("Invalid DD+ IEC61937 payload length.");
        if (std::any_of (buffered.begin() + 8 + bytes, buffered.end(), [] (auto v) { return v != 0; }))
            throw std::runtime_error ("Nonzero DD+ burst padding.");
        std::vector<std::uint8_t> payload (bytes);
        for (unsigned i = 0; i < bytes; i += 2) { payload[i] = buffered[i + 9]; payload[i + 1] = buffered[i + 8]; }
        if (payload[0] != 0x0b || payload[1] != 0x77) throw std::runtime_error ("DD+ syncword missing.");
        sink (payload); buffered.clear();
    }
}

struct Decoder::Impl
{
    std::unique_ptr<mat2::Receiver> mat21Probe;
    PcmSink sink; EpochSink onEpoch; DdpBursts bursts;DdpBursts ac3Bursts{true};
    TrueHdDecoder::Sink trueHdSink;MatBursts mat;std::unique_ptr<TrueHdDecoder> trueHd;
    std::unique_ptr<TrueHdScene> trueHdScene;
    std::unique_ptr<ObjectDecoder> objects;
    std::unique_ptr<BedDecoder> bed;int activeKind=0;
    std::vector<Frame> frames;
    SparcPacketHeader previous {};
    bool havePrevious = false;
    unsigned channels = 0, mask = 0;
    std::uint32_t dynamicMask = 0;
    std::uint64_t gaps = 0;
    void decode (std::span<const std::uint8_t> raw,bool ac3Carrier=false)
    {
        const auto kind=dolbyStreamKind(raw);
        if((kind==DolbyStreamKind::ac3)!=ac3Carrier)throw std::runtime_error("Dolby carrier/elementary codec mismatch.");
        if(activeKind&&activeKind!=int(kind)){
            objects.reset();bed.reset();++gaps;if(onEpoch)onEpoch();
        }
        activeKind=int(kind);
        const auto epoch=[this]{++gaps;if(onEpoch)onEpoch();};
        if(kind==DolbyStreamKind::joc){
            if (! objects) objects = std::make_unique<ObjectDecoder> (sink,epoch);
            objects->push (raw); channels = 16; mask = 0;
        }else{
            if(!bed)bed=std::make_unique<BedDecoder>(sink,epoch);
            bed->push(raw);channels=bed->channels();mask=bed->mask();
        }
    }
    void clear()
    {
        mat21Probe.reset();
        objects.reset();bed.reset();trueHd.reset();trueHdScene.reset();mat.reset();activeKind=0;bursts.reset();ac3Bursts.reset();havePrevious=false;channels=mask=dynamicMask=0;
    }
    ~Impl() { clear(); }
};

Decoder::Decoder (PcmSink sink, EpochSink onEpoch, TrueHdDecoder::Sink trueHdSink) : impl (std::make_unique<Impl>())
{ impl->sink = std::move (sink); impl->onEpoch=std::move(onEpoch);impl->trueHdSink=std::move(trueHdSink); }
Decoder::~Decoder() = default;
void Decoder::reset() {
    impl->clear();
}
void Decoder::beginInputSegment(const SparcPacketHeader& h,bool allowMat21,bool allowObjects)
{
    reset();
    if(allowMat21 && h.format.transport==SparcMat21){
        impl->mat21Probe=std::make_unique<mat2::Receiver>();
        impl->mat21Probe->startLive(h.byte_position!=0,allowObjects);
    }
}
void Decoder::finish()
{
    if(impl->mat21Probe)
    {
        try
        {
            if(impl->channels)impl->mat21Probe->drain(impl->sink);
        }
        catch(...)
        {
            reset();
            if(impl->onEpoch)impl->onEpoch();
            throw;
        }
        reset();
        return;
    }
    if(impl->havePrevious&&impl->previous.format.transport==SparcMat10){impl->mat.finish();return;}
    if (impl->objects) { impl->objects->finish(); return; }
}
unsigned Decoder::decodedChannels() const noexcept { return impl->channels; }
std::size_t Decoder::pendingCarrierBytes() const noexcept { return impl->mat21Probe ? impl->mat21Probe->pending() : impl->bursts.pending()+impl->ac3Bursts.pending()+impl->mat.pendingCarrierBytes(); }
std::size_t Decoder::pendingAccessUnitBytes() const noexcept {return impl->mat.pendingAccessUnitBytes();}
unsigned Decoder::decodedMask() const noexcept { return impl->mask; }
std::uint32_t Decoder::decodedDynamicMask() const noexcept { return impl->dynamicMask; }
std::uint64_t Decoder::discontinuities() const noexcept { return impl->gaps; }
void Decoder::push (const SparcPacketHeader& h, std::span<const std::uint8_t> bytes)
{
    auto& p = *impl; const auto& f = h.format;
    const auto rejectPacket=[&](const char* why){
        const bool mat=bool(p.mat21Probe);
        reset();
        if(mat&&p.onEpoch)p.onEpoch();
        throw std::runtime_error(why);
    };
    if (! validatePacket (h, sizeof h + bytes.size())) rejectPacket("Invalid Virtual AVR IPC packet.");
    if (h.flags & SparcProtected) rejectPacket("Protected transport refused.");
    const bool change = p.havePrevious && (h.generation != p.previous.generation || h.sequence != p.previous.sequence + 1
        || h.byte_position != p.previous.byte_position + p.previous.payload_bytes
        || std::memcmp (&f, &p.previous.format, sizeof f) != 0 || h.qpc_frequency != p.previous.qpc_frequency
        || h.qpc < p.previous.qpc || h.dropped_packets != p.previous.dropped_packets || h.dropped_bytes != p.previous.dropped_bytes
        || h.flags != 0);
    if(p.mat21Probe)
    {
        constexpr SparcGuid guid{0x30c,0x0cea,0x10,{0x80,0,0,0xaa,0,0x38,0x9b,0x71}};
        // Live counters are cumulative across loss. The transport owner
        // starts a new epoch before accepting a new baseline. Changes inside
        // this segment still fail above; a reference replay must be lossless.
        if(change || (h.flags & ~SparcDiscontinuity)
            || f.transport!=SparcMat21 || f.carrier_rate!=192000 || f.channels!=8 || f.block_align!=16
            || (f.content_rate && f.content_rate!=48000) || f.bits!=16 || f.valid_bits!=16
            || f.channel_mask!=0x63f || std::memcmp(&f.subformat,&guid,sizeof guid))
        {
            if(change)++p.gaps;
            reset();
            if(p.onEpoch)p.onEpoch();
            throw std::runtime_error("MAT 2.1 replay lost continuity or format; restart at a verified burst.");
        }
        p.previous=h;p.havePrevious=true;
        try
        {
            p.mat21Probe->push(bytes,[&](std::span<const Frame> decoded){
                p.sink(decoded);
                p.dynamicMask=0;
                for(const auto& frame:decoded)p.dynamicMask|=frame.mat.dynamicMask;
                p.channels=p.dynamicMask?sceneChannels:matStaticChannels;
            });
        }
        catch(...)
        {
            reset();
            if(p.onEpoch)p.onEpoch();
            throw;
        }
        return;
    }
    if (change) { ++p.gaps; p.clear(); }
    p.previous = h; p.havePrevious = true;
    if (f.transport == SparcPcm)
    {
        if (f.carrier_rate != 48000 || f.content_rate != 48000 || f.valid_bits != f.bits || f.block_align != f.channels * (f.bits / 8)
            || ! ((f.bits == 16 && pcmGuid (f.subformat, 1)) || (f.bits == 32 && pcmGuid (f.subformat, 3))))
            throw std::runtime_error ("Unsupported negotiated PCM format.");
        p.channels = f.channels; p.mask = f.channel_mask;
        p.frames.resize (bytes.size() / f.block_align); std::array<float, 8> source {};
        if (! f.channels || f.channels > 8) throw std::runtime_error ("PCM channel capacity exceeded.");
        for (std::size_t i = 0; i < p.frames.size(); ++i)
        {
            for (unsigned ch = 0; ch < f.channels; ++ch)
            {
                const auto offset = i * f.block_align + ch * (f.bits / 8);
                if (f.bits == 16) { std::int16_t s; std::memcpy (&s, bytes.data() + offset, 2); source[ch] = s / 32768.0f; }
                else std::memcpy (&source[ch], bytes.data() + offset, 4);
            }
            p.frames[i] = mapFrame (source.data(), f.channels, f.channel_mask);
            p.frames[i].pcmChannels=(std::uint8_t)f.channels; // Only the negotiated raw-PCM transport qualifies for Stereo XTC.
        }
        p.sink (p.frames);
    }
    else if (f.transport == SparcDdp || f.transport == SparcDdpAtmos)
    {
        if (! ddpGuid (f.subformat, f.transport) || f.carrier_rate != 192000 || f.channels != 2 || f.bits != 16 || f.valid_bits != 16
            || f.block_align != 4 || f.channel_mask != 3 || (f.content_rate != 0 && f.content_rate != 48000))
            throw std::runtime_error ("Unsupported DD+ carrier.");
        p.bursts.push (bytes, [&] (auto raw) {p.decode(raw);});
    }
    else if(f.transport==SparcAc3)
    {
        if(!pcmGuid(f.subformat,0x92)||f.carrier_rate!=48000||f.channels!=2
           ||f.bits!=16||f.valid_bits!=16||f.block_align!=4||(f.content_rate!=0&&f.content_rate!=48000))
            throw std::runtime_error("Unsupported AC-3 carrier.");
        p.ac3Bursts.push(bytes,[&](auto raw){p.decode(raw,true);});
    }
    else if(f.transport==SparcMat10)
    {
        auto guid=f.subformat;guid.data2=0;
        if(f.subformat.data2!=0x0cea||!pcmGuid(guid,0x0c)||f.carrier_rate!=192000||f.channels!=8
            ||f.bits!=16||f.valid_bits!=16||f.block_align!=16||(f.channel_mask!=0xff&&f.channel_mask!=0x63f)
            ||(f.content_rate!=0&&f.content_rate!=48000&&f.content_rate!=96000&&f.content_rate!=192000))
            throw std::runtime_error("Unsupported MAT1/TrueHD negotiated carrier.");
        if(!p.trueHdSink&&f.content_rate&&f.content_rate!=48000)throw std::runtime_error("TrueHD Atmos scene input requires48k content.");
        if(f.wave_bytes==52){
            std::uint32_t count=0;std::memcpy(&count,f.wave+44,4);
            if(!count||count>16||!f.content_rate)throw std::runtime_error("Unsupported MAT1 decoded-content descriptor.");
        }
        if(p.trueHdSink&&!p.trueHd)p.trueHd=std::make_unique<TrueHdDecoder>([&p](const auto& block){
            const auto rate=p.previous.format.content_rate;
            if(rate&&rate!=block.info.rate)throw std::runtime_error("TrueHD source rate disagrees with negotiated content rate.");
            if(p.previous.format.wave_bytes==52){
                std::uint32_t count=0;std::memcpy(&count,p.previous.format.wave+44,4);
                if(count!=block.info.channels)throw std::runtime_error("TrueHD channel count disagrees with negotiated content descriptor.");
            }
            p.channels=block.info.channels;p.mask=0;p.trueHdSink(block);
        });
        if(!p.trueHdSink&&!p.trueHdScene)p.trueHdScene=std::make_unique<TrueHdScene>([&p](auto frames){
            if(p.previous.format.wave_bytes==52&&!frames.empty()){
                std::uint32_t count=0;std::memcpy(&count,p.previous.format.wave+44,4);
                if(count!=unsigned(frames.front().trueHd.channelMeaning[3])+1)
                    throw std::runtime_error("TrueHD object count disagrees with negotiated content descriptor.");
            }
            p.sink(frames);
        },[&p]{++p.gaps;if(p.onEpoch)p.onEpoch();});
        p.mat.push(bytes,[&](auto au){
            if(p.trueHdSink)p.trueHd->push(au);
            else{p.trueHdScene->push(au);p.channels=p.trueHdScene->channels();p.mask=0;}
        });
    }
    else throw std::runtime_error ("MAT2 input muted. Static MAT 2.1 requires explicit experimental playback. Select multichannel PCM and restart playback.");
}
}
