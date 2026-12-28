#include "AvrDecode.h"
#include "Mat21Receiver.h"
#include "TransportState.h"
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <utility>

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

}

Frame mapFrame (const float* source, unsigned channels, unsigned mask)
{
    if (! source || ! channels || channels > 8 || (mask & ~supportedBedMask) || std::popcount (mask) != channels)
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
    if (f.wave_bytes == 52)
    {
        std::uint32_t content = 0, decoded = 0;
        std::memcpy(&content, w + 40, 4);
        std::memcpy(&decoded, w + 44, 4);
        if (f.transport == SparcPcm || content != f.content_rate) return false;
        if (f.transport == SparcMat21 && (content != 48000 || !decoded || decoded > sceneChannels)) return false;
    }
    return word (w) == 0xfffe && word (w + 2) == f.channels && rate == f.carrier_rate
        && word (w + 12) == f.block_align && word (w + 14) == f.bits
        && word (w + 16) + 18u == f.wave_bytes && word (w + 18) == f.valid_bits
        && mask == f.channel_mask && std::memcmp (&sub, &f.subformat, sizeof sub) == 0;
}

struct Decoder::Impl
{
    PcmSink sink;
    EpochSink onEpoch;
    std::unique_ptr<mat2::Receiver> mat21Probe;
    std::vector<Frame> frames;
    SparcPacketHeader previous{};
    bool havePrevious=false;
    unsigned channels=0,mask=0;
    std::uint32_t dynamicMask=0;
    std::uint64_t gaps=0;
    void clear()
    {
        mat21Probe.reset();
        havePrevious=false;
        channels=mask=dynamicMask=0;
    }
};

Decoder::Decoder(PcmSink sink, EpochSink onEpoch) : impl(std::make_unique<Impl>())
{
    impl->sink=std::move(sink);
    impl->onEpoch=std::move(onEpoch);
}
Decoder::~Decoder() = default;
void Decoder::reset() { impl->clear(); }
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
}
unsigned Decoder::decodedChannels() const noexcept { return impl->channels; }
std::size_t Decoder::pendingCarrierBytes() const noexcept { return impl->mat21Probe ? impl->mat21Probe->pending() : 0; }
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
        // this segment still fail above.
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
    if (f.transport != SparcPcm)
        rejectPacket(f.transport == SparcMat21
            ? "MAT 2.1 muted. Enable experimental playback for this session or select PCM."
            : "Unsupported carrier. This build accepts PCM and explicitly enabled MAT 2.1 only.");
    try
    {
        if (f.carrier_rate != 48000 || f.content_rate != 48000 || f.valid_bits != f.bits || f.block_align != f.channels * (f.bits / 8)
            || ! ((f.bits == 16 && pcmGuid (f.subformat, 1)) || (f.bits == 32 && pcmGuid (f.subformat, 3))))
            throw std::runtime_error ("Unsupported negotiated PCM format.");
        if (! f.channels || f.channels > 8) throw std::runtime_error ("PCM channel capacity exceeded.");
        p.channels = f.channels; p.mask = f.channel_mask;
        p.frames.resize (bytes.size() / f.block_align); std::array<float, 8> source {};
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
        p.previous = h; p.havePrevious = true;
    }
    catch (...)
    {
        reset();
        throw;
    }
}
}
