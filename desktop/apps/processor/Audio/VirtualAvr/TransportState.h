#pragma once
#include "Protocol.h"
#include <cstring>

namespace xtc::avr
{
inline constexpr unsigned knownTransportFlags = SparcDiscontinuity|SparcOverrun|SparcUnderrun
    |SparcClockGap|SparcProtected|SparcControlContention|SparcQueueFull;
inline bool validStatus(const SparcStatus& s, size_t size) noexcept
{
    return size==sizeof s && s.magic==SPARC_AVR_MAGIC && s.version==SPARC_AVR_VERSION
        && s.struct_bytes==sizeof s && s.active<=1 && s.protected_content<=1
        && s.capacity_packets==SPARC_AVR_SLOTS && s.queued_packets<=s.capacity_packets
        && !(s.loss_flags&~knownTransportFlags);
}
// Only connection admission uses wall-clock age. Steady-state packet ordering
// remains a sample/byte timeline and does not depend on scheduling jitter.
class ConnectionBoundary
{
public:
    ConnectionBoundary(std::uint64_t now,std::uint64_t frequency):floor(now),frequency(frequency){}
    bool accepts(const SparcPacketHeader& h) const noexcept
    {
        if(h.qpc_frequency!=frequency || h.qpc<floor)return false;
        const auto bytesPerSecond=std::uint64_t(h.format.carrier_rate)*h.format.block_align;
        if(!bytesPerSecond)return false;
        // Split packets can share one interval-end QPC. Use the complete DMA
        // bound, not one payload chunk, so every admitted byte is newer than
        // this connection. A decoder then finds the next complete burst.
        const long double interval=static_cast<long double>(h.format.dma_bytes)*frequency/bytesPerSecond;
        return static_cast<long double>(h.qpc-floor)>=interval;
    }
private:
    std::uint64_t floor,frequency;
};
// Receiver-thread history. Status is sampled after READ reports an empty queue.
// Loss at the end of a stream must be visible even without a following packet.
class TransportState
{
public:
    enum class State { running, inactive, gap, protectedContent };
    bool packet(const SparcPacketHeader& h) noexcept
    {
        const bool gap=!havePacket || invalidated || h.generation!=previous.generation
            || h.sequence!=previous.sequence+1 || h.byte_position!=previous.byte_position+previous.payload_bytes
            || std::memcmp(&h.format,&previous.format,sizeof h.format)!=0
            || h.qpc_frequency!=previous.qpc_frequency || h.qpc<previous.qpc
            || h.dropped_packets!=previous.dropped_packets || h.dropped_bytes!=previous.dropped_bytes || h.flags;
        previous=h;havePacket=true;invalidated=false;return gap;
    }
    State status(const SparcStatus& s) noexcept
    {
        if(s.protected_content || (s.loss_flags&SparcProtected))return State::protectedContent;
        const bool counters=haveStatus && s.generation==lastStatus.generation
            ? (s.underruns!=lastStatus.underruns || s.clock_gaps!=lastStatus.clock_gaps
                || s.dropped_packets!=lastStatus.dropped_packets || s.dropped_bytes!=lastStatus.dropped_bytes
                || s.loss_flags!=lastStatus.loss_flags)
            : s.underruns!=0 || s.clock_gaps!=0;
        const bool gap=havePacket && (s.generation!=previous.generation
            || (!s.queued_packets && (s.next_sequence!=previous.sequence+1
                || s.dropped_packets!=previous.dropped_packets || s.dropped_bytes!=previous.dropped_bytes || counters)));
        // A nonempty snapshot may describe a loss after its last queued packet.
        // Do not acknowledge its counters until those packets have been drained.
        if(!s.queued_packets){lastStatus=s;haveStatus=true;}
        if(gap){havePacket=false;invalidated=true;return State::gap;}
        return !s.active&&!s.queued_packets?State::inactive:State::running;
    }
    void invalidate() noexcept { invalidated=true; }
private:
    SparcPacketHeader previous{};
    SparcStatus lastStatus{};
    bool havePacket=false,haveStatus=false,invalidated=false;
};
}
