#pragma once
#include "atomic_cursor.h"
#include <string.h>
// One serialized producer and one serialized consumer. Each published slot is
// immutable until the consumer releases it. Lifecycle reset requires both sides
// quiescent. The producer never waits for a reader; full drops new, not unread data.
// Allocation occurs before streaming; no I/O/allocation/wait in push/capture.
struct SparcPacketQueue {
    SparcPacket slots[SPARC_AVR_SLOTS];
    SparcAtomicCursor read_cursor, write_cursor;
    uint32_t pending_flags, loss_flags;
    uint64_t sequence, dropped_packets, dropped_bytes;
    void reset() {
        read_cursor.store(0); write_cursor.store(0); loss_flags=0;
        pending_flags = SparcDiscontinuity;
        sequence = dropped_packets = dropped_bytes = 0;
    }
    void drop(uint64_t bytes, uint32_t flags) {
        ++sequence; ++dropped_packets; dropped_bytes += bytes;
        pending_flags |= flags | SparcDiscontinuity; loss_flags |= flags;
    }
    bool push(SparcPacketHeader h, const void* bytes, uint32_t size) {
        if (size == 0) return true;
        if (size > SPARC_AVR_PAYLOAD) { drop(size,SparcClockGap); return false; }
        const auto write=write_cursor.load();
        if (uint32_t(write-read_cursor.load()) >= SPARC_AVR_SLOTS) {
            drop(size, SparcOverrun | SparcQueueFull); return false;
        }
        auto& s = slots[write % SPARC_AVR_SLOTS];
        h.magic = SPARC_AVR_MAGIC; h.version = SPARC_AVR_VERSION;
        h.header_bytes = sizeof(h); h.payload_bytes = size;
        h.sequence = sequence++; h.flags |= pending_flags;
        h.dropped_packets = dropped_packets; h.dropped_bytes = dropped_bytes;
        s.header = h; memcpy(s.payload, bytes, size); pending_flags = 0;
        write_cursor.store(write+1); return true;
    }
    // count() is exact with the producer quiescent/gated; it is not a reservation.
    uint32_t count() const { const auto read=read_cursor.load(); return write_cursor.load()-read; }
    const SparcPacket* front() const {
        const auto read=read_cursor.load();
        if (read==write_cursor.load()) return nullptr;
        return &slots[read % SPARC_AVR_SLOTS];
    }
    // The sole consumer calls consume only after finishing its front() lease.
    void consume() { read_cursor.store(read_cursor.load()+1); }
    uint32_t pop(void* out, uint32_t capacity) {
        const auto* s=front();
        if (!s) return 0;
        const uint32_t n=uint32_t(sizeof(s->header))+s->header.payload_bytes;
        if (capacity<n) return 0;
        memcpy(out,s,n); consume(); return n;
    }
    bool capture(SparcPacketHeader h, const uint8_t* dma, uint32_t dmaBytes, uint64_t bytes) {
        if (!bytes) return true;
        const auto align=h.format.block_align;
        if (!dma || !dmaBytes || dmaBytes>SPARC_AVR_DMA_LIMIT || bytes>dmaBytes ||
            !align || align>64 || dmaBytes%align || bytes%align || h.byte_position%align) {
            drop(bytes,SparcClockGap); return false;
        }
        const uint32_t limit=SPARC_AVR_PAYLOAD/align*align;
        // Bounded by prepared capacity; no allocation, waiting or resampling.
        while(bytes) {
            const uint32_t offset=uint32_t(h.byte_position%dmaBytes);
            uint32_t n=uint32_t(bytes);
            if(n>dmaBytes-offset) n=dmaBytes-offset;
            if(n>limit) n=limit;
            push(h,dma+offset,n); h.byte_position+=n; bytes-=n;
        }
        return true; // capture interval valid; queue overflow is separately counted
    }
};
