#pragma once
#include "../../include/sparc_avr/protocol.h"
#include <string.h>
// Separate forensic ABI. These bytes are unverified DMA observations, NEVER
// valid transport packets. Existing READ/TRACE ABI and loss accounting stay intact.
constexpr uint32_t SPARC_ACX_IOCTL_TRANSITION=0x00226010u;
constexpr uint32_t SPARC_ACX_TRANSITION_SLOT_BYTES=32768;
enum AcxTransitionEvent:uint32_t { AcxTransitionPause=1,AcxTransitionRun,AcxTransitionMissing };
struct AcxTransitionMetadata {
    uint64_t qpc,frequency,count,due,period,remaining,paused_frames,end_qpc;
    uint32_t event,running,ready_mask,packet_bytes,stored_bytes,truncated,observed,reserved;
};
struct AcxTransitionRecord {
    AcxTransitionMetadata metadata;
    uint8_t slots[2][SPARC_ACX_TRANSITION_SLOT_BYTES];
};
struct AcxTransitionSnapshot {
    uint32_t version,struct_bytes;
    uint64_t epoch,contentions;
    uint32_t first_missing,unverified_dma;
    AcxTransitionRecord records[3]; // last PAUSE, last RUN, first missing completion
};
struct AcxTransitionBuffer {
    AcxTransitionSnapshot snapshot{};
    // Only lifecycle/protection control calls reset. No large stack temporary.
    void reset(uint64_t epoch) {
        memset(&snapshot,0,sizeof(snapshot));snapshot.version=1;
        snapshot.struct_bytes=sizeof(snapshot);snapshot.epoch=epoch;snapshot.unverified_dma=1;
    }
    // Caller holds a try-acquired gate. At most two bounded copies per lifecycle
    // event; first fault freezes all three observations for post-capture reading.
    AcxTransitionMetadata* add(uint64_t epoch,const AcxTransitionMetadata& metadata,const void* slot0,const void* slot1) {
        if(epoch!=snapshot.epoch||snapshot.first_missing||!slot0||!slot1||
           !metadata.packet_bytes||metadata.packet_bytes>262144||metadata.event<1||metadata.event>3)return nullptr;
        auto& record=snapshot.records[metadata.event-1];
        const auto previousStored=record.metadata.stored_bytes;
        record.metadata=metadata;record.metadata.end_qpc=metadata.qpc;
        const uint32_t stored=metadata.packet_bytes<SPARC_ACX_TRANSITION_SLOT_BYTES?
            metadata.packet_bytes:SPARC_ACX_TRANSITION_SLOT_BYTES;
        // reset() zeroed all tails. Clear only an old observation's excess when
        // size shrinks; small PCM observations must not write an entire64KiB.
        if(previousStored>stored){
            memset(record.slots[0]+stored,0,previousStored-stored);
            memset(record.slots[1]+stored,0,previousStored-stored);
        }
        memcpy(record.slots[0],slot0,stored);memcpy(record.slots[1],slot1,stored);
        record.metadata.stored_bytes=stored;record.metadata.truncated=stored!=metadata.packet_bytes;
        record.metadata.observed=1;record.metadata.reserved=0;
        if(metadata.event==AcxTransitionMissing)snapshot.first_missing=1;
        return &record.metadata;
    }
};
inline bool AcxTransitionValid(const AcxTransitionSnapshot& s) {
    if(s.version!=1||s.struct_bytes!=sizeof(s)||!s.epoch||s.first_missing>1||s.unverified_dma!=1)return false;
    for(uint32_t i=0;i<3;++i) {
        const auto& m=s.records[i].metadata;
        if(m.observed>1)return false;
        if(!m.observed)continue;
        const auto stored=m.packet_bytes<SPARC_ACX_TRANSITION_SLOT_BYTES?m.packet_bytes:SPARC_ACX_TRANSITION_SLOT_BYTES;
        if(m.end_qpc<m.qpc||m.event!=i+1||!m.frequency||!m.period||m.running>1||m.ready_mask>3||m.reserved||
           !m.packet_bytes||m.packet_bytes>262144||m.stored_bytes!=stored||m.truncated!=(stored!=m.packet_bytes))return false;
    }
    return s.first_missing==s.records[2].metadata.observed;
}
static_assert(sizeof(AcxTransitionMetadata)==96&&sizeof(AcxTransitionSnapshot)==196928,"forensic ABI");
