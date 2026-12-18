#include "transition.h"
#include "packet_state.h"
#include <memory>
#include <stdexcept>
#include <iostream>
#include <vector>
void need(bool v,const char* why){if(!v)throw std::runtime_error(why);}
int main(){try{
    auto b=std::make_unique<AcxTransitionBuffer>();b->reset(7);
    std::vector<uint8_t> left(262144,0x12),right(262144,0x34);
    AcxTransitionMetadata m{};m.frequency=10000000;m.period=100000;m.packet_bytes=30720;
    m.count=44;m.ready_mask=1;m.event=AcxTransitionPause;m.qpc=11;
    b->add(7,m,left.data(),right.data());
    m.event=AcxTransitionRun;m.qpc=22;right[30000]=0xab;b->add(7,m,left.data(),right.data());
    m.event=AcxTransitionMissing;m.count=45;m.qpc=33;m.running=1;right[30000]=0xcd;
    b->add(7,m,left.data(),right.data());
    const auto& s=b->snapshot;
    need(AcxTransitionValid(s)&&s.first_missing==1&&s.unverified_dma==1,"forensic metadata");
    need(s.records[0].metadata.count==44&&s.records[1].metadata.count==44&&s.records[2].metadata.count==45,"pause/run/fault counters");
    need(s.records[0].slots[1][30000]==0x34&&s.records[1].slots[1][30000]==0xab&&s.records[2].slots[1][30000]==0xcd,"both full MAT slots observed at each phase");
    need(s.records[2].slots[0][30000]==0x12&&s.records[2].slots[1][32767]==0&&!s.records[2].metadata.truncated,"full 30720-byte slot, zero tail");
    m.qpc=99;right[30000]=0xef;for(auto event:{AcxTransitionPause,AcxTransitionRun,AcxTransitionMissing}){
        m.event=event;b->add(7,m,left.data(),right.data());
    }
    need(s.records[2].metadata.qpc==33&&s.records[2].slots[1][30000]==0xcd&&s.records[0].metadata.qpc==11,"later events must not erase first fault context");
    b->reset(8);need(!s.first_missing&&s.records[2].slots[1][30000]==0,"purge all forensic payload");
    b->add(7,m,left.data(),right.data());need(!s.records[2].metadata.observed,"stale epoch rejected");
    m.packet_bytes=262144;m.event=AcxTransitionRun;b->add(8,m,left.data(),right.data());
    need(AcxTransitionValid(s)&&s.records[1].metadata.stored_bytes==32768&&s.records[1].metadata.truncated,"bounded larger-period truncation is explicit");
    m.packet_bytes=64;b->add(8,m,left.data(),right.data());
    need(s.records[1].slots[1][30000]==0&&AcxTransitionValid(s),"short overwrite purges old tail");
    b->snapshot.records[1].metadata.stored_bytes=65;need(!AcxTransitionValid(s),"malformed wire size rejected");
    b->reset(9);m.event=99;b->add(9,m,left.data(),right.data());need(!s.first_missing&&!s.records[0].metadata.observed,"invalid event rejected");
    // Reproduce observed missing45 without making unsubmitted DMA valid.
    sparc_acx::PacketState p;need(p.configure(30720,16,192000,10000000),"packet setup");
    p.started=true;p.count=44;p.ready[0]=true;p.lengths[0]=30720;
    need(p.run(100)&&p.complete(100100).valid,"resume44");
    need(p.submit(46,false,0)==sparc_acx::Submit::ok,"observed submit46");
    const auto before=p.count;auto missing=p.complete(200100);
    need(before==45&&missing.completed&&!missing.valid&&missing.index==45&&p.underruns==1,"no forgiveness or synthesized payload");
    std::cout<<"PASS first-fault freeze, both DMA slots, epoch/purge, bounds/truncation, malformed wire and unchanged missing45 loss\n";return 0;
}catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}}
