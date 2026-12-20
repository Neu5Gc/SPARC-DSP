#pragma once
#include "../../include/sparc_avr/protocol.h"
#include "trace.h"
#include "transition.h"
struct CaptureState;
CaptureState* CaptureCreate();
void CaptureReference(CaptureState*);
void CaptureDereference(CaptureState*);
NTSTATUS CaptureCreateChild(WDFDEVICE,CaptureState*);
void CaptureParentOnline(CaptureState*,bool);
bool CaptureBegin(CaptureState*,const void*,const SparcFormat&);
void CaptureRunning(CaptureState*,const void*,bool);
void CaptureEnd(CaptureState*,const void*);
void CaptureProtect(CaptureState*,const void*);
void CapturePublish(CaptureState*,const void*,const void*,ULONG,ULONGLONG,ULONGLONG,bool,ULONGLONG);
uint64_t CaptureTraceReset(CaptureState*);
void CaptureTrace(CaptureState*,uint64_t,const AcxTraceRecord&);
void CaptureTransition(CaptureState*,uint64_t,const AcxTransitionMetadata&,const void*,const void*);
