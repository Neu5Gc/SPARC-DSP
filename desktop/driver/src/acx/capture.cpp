// Documented KMDF raw child PDO: no ACX/KS dispatch interception or user mappings.
#include <ntddk.h>
#include <wdf.h>
#include <wdmsec.h>
#include "capture.h"
#include "capture_core.h"
#include "init_log.h"
constexpr ULONG captureTag='cApS';
static const GUID rawClass={0x521d76a6,0xf508,0x4209,{0xb4,0x7b,0x43,0x12,0xc1,0xb9,0x32,0x70}};
static const GUID rawInterface={0x977d5218,0x5881,0x40db,{0xa8,0xed,0x36,0x86,0x58,0x0e,0xa1,0xbb}};
struct CaptureState {
    volatile LONG references, online, protectedLatch;
    volatile LONG64 missedBytes, missedUnderruns, missedLate, traceMissed, transitionMissed;
    FAST_MUTEX reader;
    KSPIN_LOCK producer, traceLock;
    AcxTraceBuffer trace;
    AcxTransitionBuffer transition;
    bool parentOnline, childOnline;
    sparc_acx::CaptureCore core;
};
struct ChildContext {CaptureState* state;};
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(ChildContext,ChildCtx)
EVT_WDF_OBJECT_CONTEXT_DESTROY ChildDestroy;
EVT_WDF_DEVICE_D0_ENTRY ChildStart;
EVT_WDF_DEVICE_D0_EXIT ChildStop;
EVT_WDF_IO_QUEUE_IO_DEVICE_CONTROL ChildControl;
EVT_WDF_IO_QUEUE_IO_DEVICE_CONTROL PlaybackControl;
EVT_WDF_DEVICE_FILE_CREATE ChildOpen;
static LONG ReadAtomic(volatile LONG* p){return InterlockedCompareExchange(p,0,0);}
struct Gates {
    CaptureState* s;KIRQL previous;
    explicit Gates(CaptureState* state):s(state){
        ExAcquireFastMutex(&s->reader);KeAcquireSpinLock(&s->producer,&previous);
    }
    ~Gates(){KeReleaseSpinLock(&s->producer,previous);ExReleaseFastMutex(&s->reader);}
};
static void Collect(CaptureState* s){
    const auto bytes=ULONGLONG(InterlockedExchange64(&s->missedBytes,0));
    const auto underruns=ULONGLONG(InterlockedExchange64(&s->missedUnderruns,0));
    const auto late=ULONGLONG(InterlockedExchange64(&s->missedLate,0));
    s->core.loss(bytes,underruns,late);
}
static void ClearMisses(CaptureState* s){
    InterlockedExchange64(&s->missedBytes,0);InterlockedExchange64(&s->missedUnderruns,0);
    InterlockedExchange64(&s->missedLate,0);
}
static void Online(CaptureState* s){
    const bool value=s->parentOnline&&s->childOnline;
    if(s->core.online==value)return;
    InterlockedExchange(&s->online,0);
    s->core.availability(value);ClearMisses(s);
    // Expose the new epoch only after clearing its previous counters.
    InterlockedExchange(&s->online,value?1:0);
}
CaptureState* CaptureCreate(){
    auto* s=static_cast<CaptureState*>(ExAllocatePool2(POOL_FLAG_NON_PAGED,sizeof(CaptureState),captureTag));
    if(!s)return nullptr;
    s->references=1;ExInitializeFastMutex(&s->reader);KeInitializeSpinLock(&s->producer);KeInitializeSpinLock(&s->traceLock);
    LARGE_INTEGER hz;KeQueryPerformanceCounter(&hz);s->core.initialize(ULONGLONG(hz.QuadPart));return s;
}
uint64_t CaptureTraceReset(CaptureState* s){
    KIRQL old;KeAcquireSpinLock(&s->traceLock,&old);const auto epoch=s->trace.reset();s->transition.reset(epoch);
    InterlockedExchange64(&s->traceMissed,0);InterlockedExchange64(&s->transitionMissed,0);
    KeReleaseSpinLock(&s->traceLock,old);return epoch;
}
void CaptureTrace(CaptureState* s,uint64_t epoch,const AcxTraceRecord& record){
    NT_ASSERT(KeGetCurrentIrql()==DISPATCH_LEVEL);
    if(!s||ReadAtomic(&s->protectedLatch))return;
    if(!KeTryToAcquireSpinLockAtDpcLevel(&s->traceLock)){InterlockedIncrement64(&s->traceMissed);return;}
    if(!ReadAtomic(&s->protectedLatch))s->trace.add(epoch,record);
    KeReleaseSpinLockFromDpcLevel(&s->traceLock);
}
void CaptureTransition(CaptureState* s,uint64_t epoch,const AcxTransitionMetadata& metadata,const void* slot0,const void* slot1){
    NT_ASSERT(KeGetCurrentIrql()==DISPATCH_LEVEL);
    if(!s||ReadAtomic(&s->protectedLatch))return;
    if(!KeTryToAcquireSpinLockAtDpcLevel(&s->traceLock)){InterlockedIncrement64(&s->transitionMissed);return;}
    if(!ReadAtomic(&s->protectedLatch)){
        if(auto* written=s->transition.add(epoch,metadata,slot0,slot1))
            written->end_qpc=ULONGLONG(KeQueryPerformanceCounter(nullptr).QuadPart);
    }
    KeReleaseSpinLockFromDpcLevel(&s->traceLock);
}
void CaptureReference(CaptureState* s){if(s)InterlockedIncrement(&s->references);}
void CaptureDereference(CaptureState* s){
    if(s&&InterlockedDecrement(&s->references)==0)ExFreePoolWithTag(s,captureTag);
}
void CaptureParentOnline(CaptureState* s,bool value){
    if(!s)return;Gates hold(s);s->parentOnline=value;Online(s);
}
bool CaptureBegin(CaptureState* s,const void* owner,const SparcFormat& format){
    if(!s)return false;Gates hold(s);
    if(!s->core.begin(owner,format))return false;
    InterlockedExchange(&s->protectedLatch,0);ClearMisses(s);return true;
}
void CaptureRunning(CaptureState* s,const void* owner,bool value){
    if(!s)return;Gates hold(s);Collect(s);s->core.running(owner,value);
}
void CaptureEnd(CaptureState* s,const void* owner){
    if(!s)return;Gates hold(s);Collect(s);s->core.end(owner);
}
void CaptureProtect(CaptureState* s,const void* owner){
    if(!s)return;
    // Deny before waiting for the reader. A read already copying rechecks below.
    InterlockedExchange(&s->protectedLatch,1);
    KIRQL traceIrql;KeAcquireSpinLock(&s->traceLock,&traceIrql);s->transition.reset(s->trace.reset());
    KeReleaseSpinLock(&s->traceLock,traceIrql);
    Gates hold(s);Collect(s);s->core.protect(owner);
}
void CapturePublish(CaptureState* s,const void* owner,const void* data,ULONG bytes,
                    ULONGLONG position,ULONGLONG qpc,bool valid,ULONGLONG late){
    if(!s||!ReadAtomic(&s->online)||ReadAtomic(&s->protectedLatch))return;
    // Audio completion never waits on a reader/control operation.
    NT_ASSERT(KeGetCurrentIrql()==DISPATCH_LEVEL);
    if(!KeTryToAcquireSpinLockAtDpcLevel(&s->producer)){
        InterlockedAdd64(&s->missedBytes,bytes);
        if(!valid)InterlockedIncrement64(&s->missedUnderruns);
        if(late)InterlockedAdd64(&s->missedLate,LONG64(late));
        return;
    }
    Collect(s);
    if(!ReadAtomic(&s->protectedLatch))s->core.publish(owner,data,bytes,position,qpc,valid,late);
    KeReleaseSpinLockFromDpcLevel(&s->producer);
}
void ChildDestroy(WDFOBJECT object){CaptureDereference(ChildCtx((WDFDEVICE)object)->state);}
NTSTATUS ChildStart(WDFDEVICE device,WDF_POWER_DEVICE_STATE previous){
    UNREFERENCED_PARAMETER(previous);auto* s=ChildCtx(device)->state;
    Gates hold(s);s->childOnline=true;Online(s);return STATUS_SUCCESS;
}
NTSTATUS ChildStop(WDFDEVICE device,WDF_POWER_DEVICE_STATE target){
    UNREFERENCED_PARAMETER(target);auto* s=ChildCtx(device)->state;
    Gates hold(s);s->childOnline=false;Online(s);return STATUS_SUCCESS;
}
void ChildOpen(WDFDEVICE device,WDFREQUEST request,WDFFILEOBJECT file){
    const auto name=WdfFileObjectGetFileName(file);auto* s=ChildCtx(device)->state;
    // ACL is enforced by the I/O manager on the original caller. No worker token checks.
    NTSTATUS result=name&&name->Length?STATUS_OBJECT_NAME_NOT_FOUND:
        !ReadAtomic(&s->online)?STATUS_DEVICE_NOT_READY:STATUS_SUCCESS;
    WdfRequestComplete(request,result);
}
void ChildControl(WDFQUEUE queue,WDFREQUEST request,size_t output,size_t input,ULONG code){
    if(input){WdfRequestComplete(request,STATUS_INVALID_PARAMETER);return;}
    if(code!=SPARC_AVR_IOCTL_STATUS&&code!=SPARC_AVR_IOCTL_READ&&code!=SPARC_ACX_IOCTL_TRACE&&code!=SPARC_ACX_IOCTL_TRANSITION){
        WdfRequestComplete(request,STATUS_INVALID_DEVICE_REQUEST);return;
    }
    const size_t required=code==SPARC_AVR_IOCTL_STATUS?sizeof(SparcStatus):
        code==SPARC_ACX_IOCTL_TRACE?sizeof(AcxTraceSnapshot):
        code==SPARC_ACX_IOCTL_TRANSITION?sizeof(AcxTransitionSnapshot):sizeof(SparcPacket);
    if(output<required){WdfRequestComplete(request,STATUS_BUFFER_TOO_SMALL);return;}
    void* buffer=nullptr;
    auto status=WdfRequestRetrieveOutputBuffer(request,required,&buffer,nullptr);
    if(!NT_SUCCESS(status)){WdfRequestComplete(request,status);return;}
    auto* s=ChildCtx(WdfIoQueueGetDevice(queue))->state;size_t bytes=0;
    if(code==SPARC_ACX_IOCTL_TRACE||code==SPARC_ACX_IOCTL_TRANSITION){
        KIRQL old;KeAcquireSpinLock(&s->traceLock,&old);
        if(ReadAtomic(&s->protectedLatch))status=STATUS_ACCESS_DENIED;
        else if(code==SPARC_ACX_IOCTL_TRANSITION){
            s->transition.snapshot.contentions=ULONGLONG(InterlockedCompareExchange64(&s->transitionMissed,0,0));
            RtlCopyMemory(buffer,&s->transition.snapshot,sizeof(AcxTransitionSnapshot));bytes=sizeof(AcxTransitionSnapshot);
        }else {s->trace.snapshot.contentions=ULONGLONG(InterlockedCompareExchange64(&s->traceMissed,0,0));
            RtlCopyMemory(buffer,&s->trace.snapshot,sizeof(AcxTraceSnapshot));bytes=sizeof(AcxTraceSnapshot);}
        KeReleaseSpinLock(&s->traceLock,old);
        if(ReadAtomic(&s->protectedLatch)){RtlZeroMemory(buffer,bytes);bytes=0;status=STATUS_ACCESS_DENIED;}
    }else if(code==SPARC_AVR_IOCTL_STATUS){
        Gates hold(s);Collect(s);
        if(!ReadAtomic(&s->online))status=STATUS_DEVICE_NOT_READY;
        else{const auto snapshot=s->core.status();RtlCopyMemory(buffer,&snapshot,sizeof(snapshot));bytes=sizeof(snapshot);}
    }else{
        ExAcquireFastMutex(&s->reader);
        if(!ReadAtomic(&s->online))status=STATUS_DEVICE_NOT_READY;
        else if(ReadAtomic(&s->protectedLatch))status=STATUS_ACCESS_DENIED;
        else if(const auto* packet=s->core.queue.front()){
            bytes=sizeof(packet->header)+packet->header.payload_bytes;
            RtlCopyMemory(buffer,packet,bytes);s->core.queue.consume();
            if(ReadAtomic(&s->protectedLatch)){
                RtlZeroMemory(buffer,bytes);bytes=0;status=STATUS_ACCESS_DENIED;
            }
        }else status=STATUS_NO_MORE_ENTRIES;
        ExReleaseFastMutex(&s->reader);
    }
    WdfRequestCompleteWithInformation(request,status,bytes);
}
void PlaybackControl(WDFQUEUE queue,WDFREQUEST request,size_t output,size_t input,ULONG code){
    // Public readers receive status and admitted audio only.
    if(code!=SPARC_AVR_IOCTL_STATUS&&code!=SPARC_AVR_IOCTL_READ){
        WdfRequestComplete(request,STATUS_INVALID_DEVICE_REQUEST);return;
    }
    ChildControl(queue,request,output,input,code);
}
NTSTATUS CaptureCreateChild(WDFDEVICE parent,CaptureState* state){
    auto* init=WdfPdoInitAllocate(parent);
    if(!init)return InitFailure(WdfDeviceGetDriver(parent),1000+__LINE__,STATUS_INSUFFICIENT_RESOURCES);
    WDFDEVICE child=nullptr;
    // Unique SPARC setup class: never reuse MEDIA/Keyboard class security.
    ULONG stage=1000+__LINE__;
    auto status=WdfPdoInitAssignRawDevice(init,&rawClass);
    UNICODE_STRING sddl=RTL_CONSTANT_STRING(L"D:P(A;;GA;;;SY)(A;;GA;;;BA)");
    UNICODE_STRING id=RTL_CONSTANT_STRING(L"SPARCAVR\\ACXRAW");
    UNICODE_STRING instance=RTL_CONSTANT_STRING(L"Raw0");
    UNICODE_STRING description=RTL_CONSTANT_STRING(L"SPARC ACX raw diagnostic channel");
    UNICODE_STRING location=RTL_CONSTANT_STRING(L"SPARC Virtual AVR");
    const auto prepare=[&]()->NTSTATUS {
        if(!NT_SUCCESS(status))return status;
        WdfDeviceInitSetCharacteristics(init,FILE_AUTOGENERATED_DEVICE_NAME,TRUE);
        stage=1000+__LINE__;auto r=WdfDeviceInitAssignSDDLString(init,&sddl);if(!NT_SUCCESS(r))return r;
        stage=1000+__LINE__;r=WdfPdoInitAssignDeviceID(init,&id);if(!NT_SUCCESS(r))return r;
        stage=1000+__LINE__;r=WdfPdoInitAssignInstanceID(init,&instance);if(!NT_SUCCESS(r))return r;
        stage=1000+__LINE__;r=WdfPdoInitAddDeviceText(init,&description,&location,0x409);if(!NT_SUCCESS(r))return r;
        WdfPdoInitSetDefaultLocale(init,0x409);
        WdfDeviceInitSetDeviceType(init,FILE_DEVICE_UNKNOWN);
        WdfDeviceInitSetExclusive(init,TRUE);
        WdfDeviceInitSetIoType(init,WdfDeviceIoBuffered);
        WDF_FILEOBJECT_CONFIG files;WDF_FILEOBJECT_CONFIG_INIT(&files,ChildOpen,WDF_NO_EVENT_CALLBACK,WDF_NO_EVENT_CALLBACK);
        WdfDeviceInitSetFileObjectConfig(init,&files,WDF_NO_OBJECT_ATTRIBUTES);
        WDF_PNPPOWER_EVENT_CALLBACKS pnp;WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnp);
        pnp.EvtDeviceD0Entry=ChildStart;pnp.EvtDeviceD0Exit=ChildStop;
        WdfDeviceInitSetPnpPowerEventCallbacks(init,&pnp);
        WDF_OBJECT_ATTRIBUTES attributes;WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attributes,ChildContext);
        attributes.ExecutionLevel=WdfExecutionLevelPassive;attributes.SynchronizationScope=WdfSynchronizationScopeNone;
        attributes.EvtDestroyCallback=ChildDestroy;
        stage=1000+__LINE__;r=WdfDeviceCreate(&init,&attributes,&child);if(!NT_SUCCESS(r))return r;
        CaptureReference(state);ChildCtx(child)->state=state;
        WDF_DEVICE_PNP_CAPABILITIES caps;WDF_DEVICE_PNP_CAPABILITIES_INIT(&caps);
        caps.Removable=WdfFalse;caps.EjectSupported=WdfFalse;caps.SurpriseRemovalOK=WdfTrue;
        WdfDeviceSetPnpCapabilities(child,&caps);
        WDF_IO_QUEUE_CONFIG queue;WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&queue,WdfIoQueueDispatchSequential);
        queue.PowerManaged=WdfFalse;queue.EvtIoDeviceControl=PlaybackControl;
        stage=1000+__LINE__;r=WdfIoQueueCreate(child,&queue,WDF_NO_OBJECT_ATTRIBUTES,WDF_NO_HANDLE);if(!NT_SUCCESS(r))return r;
        stage=1000+__LINE__;r=WdfDeviceCreateDeviceInterface(child,&rawInterface,nullptr);if(!NT_SUCCESS(r))return r;
        // The interface becomes active when PnP starts the raw child. An
        // unnamed PDO cannot create a DOS alias before it is reported to PnP.
        return STATUS_SUCCESS;
    };
    status=prepare();
    if(NT_SUCCESS(status)){stage=1000+__LINE__;status=WdfFdoAddStaticChild(parent,child);}
    if(!NT_SUCCESS(status)){
        InitFailure(WdfDeviceGetDriver(parent),stage,status);
        if(child)WdfObjectDelete(child);else if(init)WdfDeviceInitFree(init);
    }
    // After successful AddStaticChild PnP owns deletion; no manual PDO delete.
    return status;
}
