#pragma once
#include "AvrDecode.h"
namespace xtc::avr {
enum class DolbyStreamKind { ac3=1, eac3=2, joc=3 };
DolbyStreamKind dolbyStreamKind(std::span<const std::uint8_t>);
class BedDecoder {
public:
    explicit BedDecoder(PcmSink,EpochSink={});
    ~BedDecoder();
    void push(std::span<const std::uint8_t>);
    unsigned channels() const noexcept;
    unsigned mask() const noexcept;
private:
    struct Impl;std::unique_ptr<Impl> impl;
};
}
