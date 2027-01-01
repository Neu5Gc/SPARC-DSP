#pragma once
#include "AvrDecode.h"
#include "TrueHdDecoder.h"
namespace xtc::avr {
// reserved carries codec-data presence/value:0 absent,0x100 present0,0x108
// observed8 (explicit experimental profile only). Unknown values are refused.
struct TrueHdMetadataPacket {std::uint32_t offset,length,sampleOffset,reserved;};
struct TrueHdAtmosInfo {
    TrueHdInfo base;
    std::array<std::uint8_t,16> extra;
    std::uint32_t packets,bytes,hmacUnverified,reserved;
};
static_assert(sizeof(TrueHdAtmosInfo)==176&&sizeof(TrueHdMetadataPacket)==16);
struct TrueHdObjectBlock {
    TrueHdAtmosInfo info{};
    std::array<std::array<std::int32_t,16>,160> pcm{};
    std::array<TrueHdMetadataPacket,8> packets{};
    std::array<std::uint8_t,8190> metadata{};
};
// Receiver-thread native presentation3 -> strict OAMD -> existing Scene frames.
// LFE + dynamic points only, 48k; unsupported bed/ISF/render semantics fail.
class TrueHdScene {
public:
    enum class Profile { strict, observedCodecData8 }; // Experimental diagnostics only; the public app uses strict.
    explicit TrueHdScene(PcmSink,EpochSink={},Profile=Profile::strict);
    ~TrueHdScene();
    void push(std::span<const std::uint8_t> accessUnit);
    // Codec-neutral typed boundary; also used for independently authored PCM/OAMD
    // regression signals. It validates inventory, clock and all metadata.
    void accept(const TrueHdObjectBlock&);
    unsigned channels()const noexcept;
private:
    struct Impl;std::unique_ptr<Impl> impl;
};
}
