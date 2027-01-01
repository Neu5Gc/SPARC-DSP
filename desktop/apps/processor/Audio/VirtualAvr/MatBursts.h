#pragma once
#include <cstdint>
#include <functional>
#include <span>
#include <vector>

namespace xtc::avr {
// MAT 1.0 / TrueHD only. MAT 2.x PCM/object packets use a different grammar.
// Receiver thread, bounded storage. Output is one complete big-endian FBA AU.
class MatBursts {
public:
    using Sink=std::function<void(std::span<const std::uint8_t>)>;
    void push(std::span<const std::uint8_t>,const Sink&);
    void finish() const;
    void reset() noexcept;
    std::size_t pendingCarrierBytes() const noexcept {return carrier.size();}
    std::size_t pendingAccessUnitBytes() const noexcept {return elementary.size();}
private:
    void payload(std::span<const std::uint8_t>,const Sink&);
    void burst(const Sink&);
    std::vector<std::uint8_t> carrier,elementary;
    std::size_t expected=0;
    bool carrierLocked=false,majorLocked=false,failed=false;
};
}
