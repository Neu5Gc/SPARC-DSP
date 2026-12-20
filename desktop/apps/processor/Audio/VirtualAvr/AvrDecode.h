#pragma once
#include "Protocol.h"
#include "SceneFrames.h"

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <stdexcept>
#include <vector>

namespace xtc::avr
{
// Control/receiver-thread decoder. Never called by an audio callback.
// PCM uses FL FR FC LFE BL BR SL SR and optional BC. MAT preserves object lanes.
using PcmSink = std::function<void (std::span<const Frame>)>;
using EpochSink = std::function<void ()>;
Frame mapFrame (const float* source, unsigned channels, unsigned mask);
bool validatePacket (const SparcPacketHeader&, std::size_t receivedBytes) noexcept;

class Decoder
{
public:
    explicit Decoder(PcmSink, EpochSink = {});
    ~Decoder();
    Decoder (const Decoder&) = delete;
    Decoder& operator= (const Decoder&) = delete;
    void reset();
    // Receiver thread only, after retiring the old queue epoch. Explicitly
    // arm MAT for this segment only. Other transports stay unchanged.
    void beginInputSegment(const SparcPacketHeader&,bool allowMat21,bool allowObjects=false);
    void finish(); // Drain complete encoded frames; never invent a partial burst.
    void push (const SparcPacketHeader&, std::span<const std::uint8_t>);
    unsigned decodedChannels() const noexcept;
    unsigned decodedMask() const noexcept;
    // Union of active metadata slots in the last complete MAT output block.
    // Not a count of authored objects, nor a measurement of audible energy.
    std::uint32_t decodedDynamicMask() const noexcept;
    std::uint64_t discontinuities() const noexcept;
    std::size_t pendingCarrierBytes() const noexcept;
private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};
}
