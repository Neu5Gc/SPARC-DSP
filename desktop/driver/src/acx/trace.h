#pragma once
#include "../../include/sparc_avr/protocol.h"
// Comparison diagnostics only, same read ACL as raw IPC. No pointers on the wire.
constexpr uint32_t SPARC_ACX_IOCTL_TRACE=0x0022600cu;
enum AcxTraceEvent:uint32_t { AcxTracePrepare=1,AcxTraceSubmit,AcxTraceRun,AcxTracePause };
struct AcxTraceRecord {
 uint64_t qpc,count,packet;
 uint32_t event,value,running,ready_mask;
 uint8_t sample[32];
};
struct AcxTraceSnapshot {
 uint32_t version,count;uint64_t epoch,omitted,contentions;
 AcxTraceRecord records[64];
};
struct AcxTraceBuffer {
 AcxTraceSnapshot snapshot{};
 uint64_t reset(){const auto next=snapshot.epoch+1;snapshot={};snapshot.version=1;snapshot.epoch=next;return next;}
 void add(uint64_t epoch,const AcxTraceRecord& record){
  if(epoch!=snapshot.epoch)return;
  if(snapshot.count==64){++snapshot.omitted;return;}
  snapshot.records[snapshot.count++]=record;
 }
};
static_assert(sizeof(AcxTraceRecord)==72&&sizeof(AcxTraceSnapshot)==4640,"trace ABI");
