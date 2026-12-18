#pragma once
#include "../../include/sparc_avr/packet_queue.h"
// Producer mutations are serialized. Reset/protect/online also exclude reader.
// A reader holds an immutable queue front lease until its copy is complete.
namespace sparc_acx {
struct CaptureCore {
    SparcPacketQueue queue;
    SparcFormat format;
    const void* owner;
    uint64_t generation, frequency, underruns, clockGaps;
    bool online, active, protectedContent;
    void initialize(uint64_t hz) {
        queue.reset();format={};owner=nullptr;generation=0;frequency=hz;
        underruns=clockGaps=0;online=active=protectedContent=false;
    }
    void availability(bool value) {
        if(online==value)return;
        online=value;queue.reset();++generation;
        // Keep the stream's protection latch across child power transitions.
    }
    bool begin(const void* stream,const SparcFormat& accepted) {
        if(!online||!stream||owner)return false;
        if(!accepted.block_align||accepted.block_align>64||
           !accepted.period_bytes||accepted.period_bytes>262144||
           accepted.period_bytes%accepted.block_align||
           accepted.dma_bytes!=2*accepted.period_bytes||
           accepted.wave_bytes>sizeof(accepted.wave))return false;
        owner=stream;format=accepted;++generation;queue.reset();
        underruns=clockGaps=0;active=protectedContent=false;return true;
    }
    void running(const void* stream,bool value) {
        if(owner==stream)active=value&&!protectedContent;
    }
    void end(const void* stream) {
        if(owner==stream){owner=nullptr;active=false;}
        // Keep completed packets readable after Stop; next begin purges them.
    }
    void protect(const void* stream) {
        if(owner!=stream)return;
        protectedContent=true;active=false;queue.reset();
        queue.loss_flags=queue.pending_flags=SparcProtected|SparcDiscontinuity;
    }
    void loss(uint64_t bytes,uint64_t missingUnderruns=0,uint64_t late=0) {
        underruns+=missingUnderruns;clockGaps+=late;
        uint32_t flags=SparcOverrun|SparcControlContention;
        if(missingUnderruns)flags|=SparcUnderrun;
        if(late)flags|=SparcClockGap;
        if(bytes)queue.drop(bytes,flags);
        else if(missingUnderruns||late){queue.pending_flags|=flags|SparcDiscontinuity;queue.loss_flags|=flags;}
    }
    void publish(const void* stream,const void* data,uint32_t bytes,
                 uint64_t position,uint64_t qpc,bool valid,uint64_t late) {
        if(!online||!active||protectedContent||owner!=stream)return;
        if(late){clockGaps+=late;queue.pending_flags|=SparcClockGap|SparcDiscontinuity;queue.loss_flags|=SparcClockGap;}
        if(!valid){++underruns;queue.drop(format.period_bytes,SparcUnderrun);return;}
        if(!bytes)return; // Zero-tail EOS carries no payload.
        if(!data||bytes>format.period_bytes||bytes%format.block_align||position%format.block_align){
            ++clockGaps;queue.drop(bytes,SparcClockGap);return;
        }
        SparcPacketHeader header{};
        header.generation=generation;header.qpc=qpc;header.qpc_frequency=frequency;
        header.format=format;header.byte_position=position;
        const auto* source=static_cast<const uint8_t*>(data);
        const uint32_t chunk=SPARC_AVR_PAYLOAD/format.block_align*format.block_align;
        // Bounded by accepted period capacity, including formats not dividing 64KiB.
        while(bytes){
            const auto n=bytes<chunk?bytes:chunk;
            queue.push(header,source,n);source+=n;bytes-=n;header.byte_position+=n;
        }
    }
    SparcStatus status() const {
        SparcStatus s{};s.magic=SPARC_AVR_MAGIC;s.version=SPARC_AVR_VERSION;s.struct_bytes=sizeof(s);
        s.active=active&&online&&!protectedContent;s.generation=generation;s.next_sequence=queue.sequence;
        s.dropped_packets=queue.dropped_packets;s.dropped_bytes=queue.dropped_bytes;
        s.underruns=underruns;s.clock_gaps=clockGaps;s.queued_packets=queue.count();
        s.capacity_packets=SPARC_AVR_SLOTS;s.protected_content=protectedContent;
        s.loss_flags=queue.loss_flags;s.format=format;return s;
    }
};
}
