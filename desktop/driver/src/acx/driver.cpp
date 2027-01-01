// SPARC Virtual AVR using documented KMDF/ACX DDIs.
// API construction follows Microsoft's AudioCodec sample at
// 2dc3fd3a0cc84a2933f2194e7ec0871584979071; see LICENSE.Microsoft and ../../README.md.
#include <ntddk.h>
#include <windef.h>
#define NOBITMAP
#include <mmreg.h>
#include <initguid.h>
#include <wdf.h>
#include <acx.h>
#include <ks.h>
#include <ksmedia.h>
#include "packet_state.h"
#include "format_policy.h"
#include "capture.h"
#include "init_log.h"
constexpr ULONG poolTag='xApS';
static const GUID component={0xb8372053,0x7b19,0x4634,{0x9e,0x54,0x82,0xab,0x10,0x5c,0xd2,0x18}};
struct DeviceContext { ACXCIRCUIT circuit; BOOLEAN added; CaptureState* capture; };
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(DeviceContext,DeviceCtx)
struct StreamContext {
    WDFTIMER timer; ACXSTREAM stream; KSPIN_LOCK lock;
    ACX_RTPACKET packets[2]; PMDL mdls[2]; PVOID pages[2];
    sparc_acx::PacketState state;
    ULONG block, rate, bytes, offsets[2]; BOOLEAN allocated, prepared, blocked;
    NTSTATUS notifyStatus; ULONGLONG acceptedBytes;
    CaptureState* capture; SparcFormat format; ULONGLONG traceEpoch;
};
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(StreamContext,StreamCtx)
struct TimerContext { ACXSTREAM stream; };
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(TimerContext,TimerCtx)
EVT_WDF_DRIVER_DEVICE_ADD DeviceAdd;
EVT_WDF_DEVICE_PREPARE_HARDWARE DevicePrepare;
EVT_WDF_DEVICE_RELEASE_HARDWARE DeviceRelease;
EVT_ACX_CIRCUIT_CREATE_STREAM CreateStream;
EVT_ACX_STREAM_ALLOCATE_RTPACKETS AllocatePackets;
EVT_ACX_STREAM_FREE_RTPACKETS FreePackets;
EVT_ACX_STREAM_PREPARE_HARDWARE PrepareStream;
EVT_ACX_STREAM_RELEASE_HARDWARE ReleaseStream;
EVT_ACX_STREAM_RUN RunStream;
EVT_ACX_STREAM_PAUSE PauseStream;
EVT_ACX_STREAM_GET_CURRENT_PACKET CurrentPacket;
EVT_ACX_STREAM_GET_PRESENTATION_POSITION Position;
EVT_ACX_STREAM_GET_HW_LATENCY Latency;
EVT_ACX_STREAM_SET_RENDER_PACKET SubmitPacket;
EVT_ACX_STREAM_ASSIGN_DRM_CONTENT_ID ContentRights;
EVT_WDF_TIMER Tick;
EVT_WDF_OBJECT_CONTEXT_CLEANUP StreamCleanup;
EVT_WDF_OBJECT_CONTEXT_DESTROY StreamDestroy;
EVT_WDF_OBJECT_CONTEXT_DESTROY DeviceDestroy;
#define CHECK(call) do {const auto checkedStatus=(call);if(!NT_SUCCESS(checkedStatus))return checkedStatus;}while(0)

static ULONGLONG Now(){return ULONGLONG(KeQueryPerformanceCounter(nullptr).QuadPart);}
// Preserve stream timing events for the callback contract. No audio snapshots
// or diagnostic traces are collected by the public endpoint.
static void Trace(StreamContext*,ULONG,ULONGLONG,ULONG) {}
static void ObserveTransition(StreamContext*,ULONG) {}
static void Arm(StreamContext* c,ULONGLONG now) {
    // Called under stream lock; at most one non-recursive completion per tick.
    const auto ticks=c->state.due>now?c->state.due-now:1;
    const auto hns=(ticks*10000000ull+c->state.frequency-1)/c->state.frequency;
    WdfTimerStart(c->timer,-LONGLONG(hns?hns:1));
}
void Tick(WDFTIMER timer) {
    auto stream=TimerCtx(timer)->stream;auto* c=StreamCtx(stream);
    const auto now=Now();KIRQL old;KeAcquireSpinLock(&c->lock,&old);
    if(c->state.running&&!c->state.denied&&!c->state.finished&&now>=c->state.due&&
       !c->state.ready[c->state.count%2])ObserveTransition(c,AcxTransitionMissing);
    const auto previousLate=c->state.latePeriods;
    const auto completed=c->state.complete(now);
    const auto late=c->state.latePeriods-previousLate;
    if(completed.valid)c->acceptedBytes+=completed.bytes;
    if(completed.completed){
        // Copy while this completed packet still belongs to the driver, BEFORE
        // notification or a packet-count query grants permission to reuse it.
        // Keep the stream lock until the copy/drop decision is complete.
        const auto* data=static_cast<const UCHAR*>(c->pages[completed.slot])+c->offsets[completed.slot];
        CapturePublish(c->capture,stream,data,completed.valid?completed.bytes:c->bytes,completed.index*c->bytes,now,completed.valid,late);
    }
    KeReleaseSpinLock(&c->lock,old);
    if(completed.completed){
        const auto status=AcxRtStreamNotifyPacketComplete(stream,completed.index,now);
        KeAcquireSpinLock(&c->lock,&old);c->notifyStatus=status;
        if(!NT_SUCCESS(status))c->state.running=false;
        KeReleaseSpinLock(&c->lock,old);
    }
    KeAcquireSpinLock(&c->lock,&old);
    if(c->state.running)Arm(c,Now());
    KeReleaseSpinLock(&c->lock,old);
}
NTSTATUS PauseStream(ACXSTREAM stream){
    auto* c=StreamCtx(stream);KIRQL old;KeAcquireSpinLock(&c->lock,&old);
    ObserveTransition(c,AcxTransitionPause);
    Trace(c,AcxTracePause,c->state.count,0);c->state.pause(Now());KeReleaseSpinLock(&c->lock,old);
    if(c->timer)WdfTimerStop(c->timer,TRUE);
    CaptureRunning(c->capture,stream,false);
    return STATUS_SUCCESS;
}
NTSTATUS ReleaseStream(ACXSTREAM stream){
    auto* c=StreamCtx(stream);PauseStream(stream);
    CaptureEnd(c->capture,stream);
    if(c->timer){WdfObjectDelete(c->timer);c->timer=nullptr;}
    KIRQL old;KeAcquireSpinLock(&c->lock,&old);
    c->prepared=FALSE;
    // STOP resets queue state while retaining the allocated packet geometry.
    if(c->allocated){LARGE_INTEGER hz;KeQueryPerformanceCounter(&hz);
        c->state.configure(c->bytes,c->block,c->rate,ULONGLONG(hz.QuadPart));
        if(c->blocked)c->state.protect();}
    KeReleaseSpinLock(&c->lock,old);return STATUS_SUCCESS;
}
void StreamCleanup(WDFOBJECT object){
    // ACX releases hardware and packets before stream destruction. WDF children
    // can already be deleted here; never call timer DDIs from parent cleanup.
    auto* c=StreamCtx((ACXSTREAM)object);NT_ASSERT(!c->timer&&!c->allocated);
    UNREFERENCED_PARAMETER(c);
}
void StreamDestroy(WDFOBJECT object){CaptureDereference(StreamCtx((ACXSTREAM)object)->capture);}
void DeviceDestroy(WDFOBJECT object){CaptureDereference(DeviceCtx((WDFDEVICE)object)->capture);}
NTSTATUS PrepareStream(ACXSTREAM stream){
    auto* c=StreamCtx(stream);if(c->prepared)return STATUS_SUCCESS;
    if(c->blocked)return STATUS_ACCESS_DENIED;
    if(!c->allocated)return STATUS_INVALID_DEVICE_STATE;
    WDF_TIMER_CONFIG config;WDF_TIMER_CONFIG_INIT(&config,Tick);
    config.AutomaticSerialization=FALSE;config.UseHighResolutionTimer=WdfTrue;
    WDF_OBJECT_ATTRIBUTES attributes;WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attributes,TimerContext);
    attributes.ParentObject=stream;attributes.ExecutionLevel=WdfExecutionLevelDispatch;
    CHECK(WdfTimerCreate(&config,&attributes,&c->timer));
    TimerCtx(c->timer)->stream=stream;
    c->format.period_bytes=c->bytes;c->format.dma_bytes=2*c->bytes;
    if(!CaptureBegin(c->capture,stream,c->format)){
        WdfObjectDelete(c->timer);c->timer=nullptr;return STATUS_DEVICE_NOT_READY;
    }
    // STOP/re-prepare may reuse the same ACXSTREAM with a new capture generation.
    // Do not carry a frozen first-fault observation into that new run.
    c->traceEpoch=CaptureTraceReset(c->capture);
    c->prepared=TRUE;return STATUS_SUCCESS;
}
NTSTATUS RunStream(ACXSTREAM stream){
    auto* c=StreamCtx(stream);CaptureRunning(c->capture,stream,true);KIRQL old;KeAcquireSpinLock(&c->lock,&old);
    const auto now=Now();ObserveTransition(c,AcxTransitionRun);Trace(c,AcxTraceRun,c->state.count,0);
    const bool ok=c->prepared&&c->state.run(now);
    if(ok)Arm(c,now);KeReleaseSpinLock(&c->lock,old);
    if(!ok)CaptureRunning(c->capture,stream,false);
    return ok?STATUS_SUCCESS:STATUS_INVALID_DEVICE_STATE;
}
static void FreeStorage(StreamContext* c){
    for(ULONG i=0;i<2;++i){
        if(c->mdls[i]){IoFreeMdl(c->mdls[i]);c->mdls[i]=nullptr;}
        if(c->pages[i]){ExFreePoolWithTag(c->pages[i],poolTag);c->pages[i]=nullptr;}
    }
    KIRQL old;KeAcquireSpinLock(&c->lock,&old);
    c->allocated=FALSE;c->state={};if(c->blocked)c->state.protect();
    KeReleaseSpinLock(&c->lock,old);RtlZeroMemory(c->packets,sizeof(c->packets));
}
NTSTATUS AllocatePackets(ACXSTREAM stream,ULONG count,ULONG bytes,PACX_RTPACKET* output){
    *output=nullptr;auto* c=StreamCtx(stream);
    // This comparison explicitly supports event-driven two-packet streams only.
    if(count!=2)return STATUS_NOT_SUPPORTED;
    if(c->allocated||c->prepared)return STATUS_INVALID_DEVICE_STATE;
    if(c->blocked)return STATUS_ACCESS_DENIED;
    LARGE_INTEGER hz;KeQueryPerformanceCounter(&hz);
    if(!c->state.configure(bytes,c->block,c->rate,ULONGLONG(hz.QuadPart)))return STATUS_INVALID_PARAMETER;
    const ULONG pageBytes=(bytes+PAGE_SIZE-1)&~(PAGE_SIZE-1);
    for(ULONG i=0;i<2;++i){
        c->pages[i]=ExAllocatePool2(POOL_FLAG_NON_PAGED,pageBytes,poolTag);
        if(!c->pages[i]){FreeStorage(c);return STATUS_INSUFFICIENT_RESOURCES;}
        c->mdls[i]=IoAllocateMdl(c->pages[i],pageBytes,FALSE,FALSE,nullptr);
        if(!c->mdls[i]){FreeStorage(c);return STATUS_INSUFFICIENT_RESOURCES;}
        MmBuildMdlForNonPagedPool(c->mdls[i]);
        ACX_RTPACKET_INIT(&c->packets[i]);
        WDF_MEMORY_DESCRIPTOR_INIT_MDL(&c->packets[i].RtPacketBuffer,c->mdls[i],pageBytes);
        c->offsets[i]=i?0:pageBytes-bytes;
        c->packets[i].RtPacketOffset=c->offsets[i];c->packets[i].RtPacketSize=bytes;
    }
    c->bytes=bytes;c->allocated=TRUE;*output=c->packets;return STATUS_SUCCESS;
}
void FreePackets(ACXSTREAM stream,PACX_RTPACKET packets,ULONG count){
    auto* c=StreamCtx(stream);NT_ASSERT(packets==c->packets&&count==2);
    UNREFERENCED_PARAMETER(packets);UNREFERENCED_PARAMETER(count);
    // Follow the framework FreeRtPackets ownership callback; never unmap client VAs.
    PauseStream(stream);FreeStorage(c);
}
NTSTATUS SubmitPacket(ACXSTREAM stream,ULONG packet,ULONG flags,ULONG tail){
    if(flags&~KSSTREAM_HEADER_OPTIONSF_ENDOFSTREAM)return STATUS_INVALID_PARAMETER;
    auto* c=StreamCtx(stream);KIRQL old;KeAcquireSpinLock(&c->lock,&old);
    const auto result=c->state.submit(packet,(flags&KSSTREAM_HEADER_OPTIONSF_ENDOFSTREAM)!=0,tail);
    Trace(c,AcxTraceSubmit,packet,ULONG(result));
    KeReleaseSpinLock(&c->lock,old);
    using R=sparc_acx::Submit;
    switch(result){case R::ok:return STATUS_SUCCESS;case R::invalid:return STATUS_INVALID_PARAMETER;
        case R::late:case R::duplicate:return STATUS_DATA_LATE_ERROR;
        case R::ahead:return STATUS_DATA_OVERRUN;default:return STATUS_INVALID_DEVICE_STATE;}
}
NTSTATUS CurrentPacket(ACXSTREAM stream,PULONG packet){
    auto* c=StreamCtx(stream);KIRQL old;KeAcquireSpinLock(&c->lock,&old);
    *packet=ULONG(c->state.count);KeReleaseSpinLock(&c->lock,old);return STATUS_SUCCESS;
}
NTSTATUS Position(ACXSTREAM stream,PULONGLONG blocks,PULONGLONG qpc){
    auto* c=StreamCtx(stream);KIRQL old;KeAcquireSpinLock(&c->lock,&old);
    *qpc=Now();*blocks=c->state.position(*qpc);KeReleaseSpinLock(&c->lock,old);return STATUS_SUCCESS;
}
NTSTATUS Latency(ACXSTREAM,ULONG* fifo,ULONG* delay){*fifo=0;*delay=0;return STATUS_SUCCESS;}
NTSTATUS ContentRights(ACXSTREAM stream,ULONG id,PACXDRMRIGHTS rights){
    UNREFERENCED_PARAMETER(id);
    if(!rights)return STATUS_INVALID_PARAMETER;
    if(rights->CopyProtect||rights->DigitalOutputDisable){
        auto* c=StreamCtx(stream);CaptureProtect(c->capture,stream);KIRQL old;KeAcquireSpinLock(&c->lock,&old);
        c->blocked=TRUE;c->state.protect();KeReleaseSpinLock(&c->lock,old);
        if(c->timer)WdfTimerStop(c->timer,TRUE);
        return STATUS_ACCESS_DENIED;
    }
    return STATUS_SUCCESS;
}
NTSTATUS CreateStream(WDFDEVICE device,ACXCIRCUIT circuit,ACXPIN pin,PACXSTREAM_INIT init,
                     ACXDATAFORMAT format,const GUID* mode,ACXOBJECTBAG args){
    UNREFERENCED_PARAMETER(args);
    if(AcxPinGetType(pin)!=AcxPinTypeSink||!mode||
       !IsEqualGUID(*mode,AUDIO_SIGNALPROCESSINGMODE_RAW))
        return STATUS_NOT_SUPPORTED;
    auto* ks=static_cast<PKSDATAFORMAT>(AcxDataFormatGetKsDataFormat(format));
    if(!ks||ks->FormatSize<sizeof(KSDATAFORMAT)+sizeof(WAVEFORMATEXTENSIBLE))return STATUS_INVALID_PARAMETER;
    SparcFormat accepted{};SparcGuid subtype{};
    RtlCopyMemory(&subtype,&ks->SubFormat,sizeof(subtype));
    if(!IsEqualGUID(ks->MajorFormat,KSDATAFORMAT_TYPE_AUDIO)||
       !IsEqualGUID(ks->Specifier,KSDATAFORMAT_SPECIFIER_WAVEFORMATEX)||
       !sparc_acx::acceptWave(reinterpret_cast<const uint8_t*>(ks+1),
           ks->FormatSize-ULONG(sizeof(KSDATAFORMAT)),subtype,accepted))
        return STATUS_NO_MATCH;
    ACX_STREAM_CALLBACKS callbacks;ACX_STREAM_CALLBACKS_INIT(&callbacks);
    callbacks.EvtAcxStreamPrepareHardware=PrepareStream;callbacks.EvtAcxStreamReleaseHardware=ReleaseStream;
    callbacks.EvtAcxStreamRun=RunStream;callbacks.EvtAcxStreamPause=PauseStream;
    callbacks.EvtAcxStreamAssignDrmContentId=ContentRights;
    CHECK(AcxStreamInitAssignAcxStreamCallbacks(init,&callbacks));
    ACX_RT_STREAM_CALLBACKS rt;ACX_RT_STREAM_CALLBACKS_INIT(&rt);
    rt.EvtAcxStreamAllocateRtPackets=AllocatePackets;rt.EvtAcxStreamFreeRtPackets=FreePackets;
    rt.EvtAcxStreamSetRenderPacket=SubmitPacket;rt.EvtAcxStreamGetCurrentPacket=CurrentPacket;
    rt.EvtAcxStreamGetPresentationPosition=Position;rt.EvtAcxStreamGetHwLatency=Latency;
    CHECK(AcxStreamInitAssignAcxRtStreamCallbacks(init,&rt));
    AcxStreamInitSetAcxRtStreamSupportsNotifications(init);
    WDF_OBJECT_ATTRIBUTES attributes;WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attributes,StreamContext);
    attributes.EvtCleanupCallback=StreamCleanup;attributes.EvtDestroyCallback=StreamDestroy;attributes.SynchronizationScope=WdfSynchronizationScopeNone;
    attributes.ExecutionLevel=WdfExecutionLevelPassive;
    ACXSTREAM stream;CHECK(AcxRtStreamCreate(device,circuit,&attributes,&init,&stream));
    auto* c=StreamCtx(stream);c->stream=stream;c->block=accepted.block_align;c->rate=accepted.carrier_rate;
    KeInitializeSpinLock(&c->lock);
    c->capture=DeviceCtx(device)->capture;CaptureReference(c->capture);
    c->format=accepted;
    return STATUS_SUCCESS;
}
static NTSTATUS RegisterEncodedFormat(WDFDEVICE device,ACXDATAFORMATLIST raw,
        ACXDATAFORMAT* known,ULONG& knownCount,ACXDATAFORMAT format,ULONG stage){
    // Compare through ACX's own equality contract, not a guessed subset of WFX.
    // Every known object is already registered in the RAW list. The new equal
    // object is unregistered, so deleting just that redundant object is safe.
    for(ULONG i=0;i<knownCount;++i){
        if(AcxDataFormatIsEqual(known[i],format)){
            WdfObjectDelete(format);return STATUS_SUCCESS;
        }
    }
    if(knownCount>=18)return STATUS_INSUFFICIENT_RESOURCES;
    auto status=AcxDataFormatListAddDataFormat(raw,format);
    if(!NT_SUCCESS(status))return InitFailure(WdfDeviceGetDriver(device),stage+2,status);
    known[knownCount++]=format;return STATUS_SUCCESS;
}
static NTSTATUS AddFormats(WDFDEVICE device,ACXCIRCUIT circuit,ACXPIN pin){
    // Transport endpoint: advertise RAW only, matching the SysVAD HDMI path.
    // A separate DEFAULT mode changes Windows spatial-effect construction.
    // RAW does not preclude normal shared-mode clients; verify their fallback.
    ACXDATAFORMATLIST raw=AcxPinGetRawDataFormatList(pin);
    WDF_OBJECT_ATTRIBUTES attributes;WDF_OBJECT_ATTRIBUTES_INIT(&attributes);attributes.ParentObject=circuit;
    const WORD channels[]={2,6,8};const DWORD masks[]={3,0x60f,0x63f};
    for(ULONG i=0;i<3;++i)for(ULONG kind=0;kind<2;++kind){
        KSDATAFORMAT_WAVEFORMATEXTENSIBLE blob{};
        blob.DataFormat.FormatSize=sizeof(blob);blob.DataFormat.MajorFormat=KSDATAFORMAT_TYPE_AUDIO;
        blob.DataFormat.SubFormat=kind?KSDATAFORMAT_SUBTYPE_IEEE_FLOAT:KSDATAFORMAT_SUBTYPE_PCM;
        blob.DataFormat.Specifier=KSDATAFORMAT_SPECIFIER_WAVEFORMATEX;
        auto& w=blob.WaveFormatExt;w.Format.wFormatTag=WAVE_FORMAT_EXTENSIBLE;
        w.Format.nChannels=channels[i];w.Format.nSamplesPerSec=48000;w.Format.wBitsPerSample=kind?32:16;
        w.Format.nBlockAlign=WORD(channels[i]*(w.Format.wBitsPerSample/8));
        w.Format.nAvgBytesPerSec=48000*w.Format.nBlockAlign;w.Format.cbSize=22;
        w.Samples.wValidBitsPerSample=w.Format.wBitsPerSample;w.dwChannelMask=masks[i];w.SubFormat=blob.DataFormat.SubFormat;
        blob.DataFormat.SampleSize=w.Format.nBlockAlign;
        ACX_DATAFORMAT_CONFIG config;ACX_DATAFORMAT_CONFIG_INIT_KS(&config,&blob);
        ACXDATAFORMAT format;CHECK(AcxDataFormatCreate(device,&attributes,&config,&format));
        CHECK(AcxDataFormatListAddDataFormat(raw,format));
        if(i==0&&kind==0){CHECK(AcxDataFormatListAssignDefaultDataFormat(raw,format));}
    }
    ULONG candidate=0,knownCount=0;ACXDATAFORMAT known[18]{};
    const auto addEncoded=[&](const GUID& subtype,WORD channels,DWORD rate,DWORD mask,bool extended)->NTSTATUS{
        struct Blob {KSDATAFORMAT ks;WAVEFORMATEXTENSIBLE_IEC61937 wave;} blob{};
        static_assert(FIELD_OFFSET(Blob,wave)==sizeof(KSDATAFORMAT),"KS/WFX offset");
        auto& w=blob.wave.FormatExt;
        w.Format.wFormatTag=WAVE_FORMAT_EXTENSIBLE;w.Format.nChannels=channels;w.Format.nSamplesPerSec=rate;
        w.Format.wBitsPerSample=16;w.Format.nBlockAlign=WORD(channels*2);
        w.Format.nAvgBytesPerSec=rate*w.Format.nBlockAlign;w.Format.cbSize=extended?34:22;
        w.Samples.wValidBitsPerSample=16;w.dwChannelMask=mask;w.SubFormat=subtype;
        blob.wave.dwEncodedSamplesPerSec=48000;blob.wave.dwEncodedChannelCount=channels==2?6:8;
        blob.ks.FormatSize=ULONG(sizeof(KSDATAFORMAT))+sizeof(WAVEFORMATEX)+w.Format.cbSize;
        blob.ks.MajorFormat=KSDATAFORMAT_TYPE_AUDIO;blob.ks.SubFormat=subtype;
        blob.ks.Specifier=KSDATAFORMAT_SPECIFIER_WAVEFORMATEX;blob.ks.SampleSize=0; // Variable-size encoded samples, as in official SysVAD.
        // Preserve the exact 40/52-byte variant; do not advertise padded sizeof(Blob).
        ACX_DATAFORMAT_CONFIG config;ACX_DATAFORMAT_CONFIG_INIT_KS(&config,&blob);
        // Stage50000+candidate*10+operation: create1/raw-list2.
        const ULONG stage=50000+candidate++*10;
        ACXDATAFORMAT format=nullptr;
        const auto status=AcxDataFormatCreate(device,&attributes,&config,&format);
        if(!NT_SUCCESS(status))return InitFailure(WdfDeviceGetDriver(device),stage+1,status);
        return RegisterEncodedFormat(device,raw,known,knownCount,format,stage);
    };
    // IEC 61937 carriers. MAT 1 object count is programme-dependent,
    // so do not advertise a fixed decoded channel count for TrueHD.
    GUID encoded=KSDATAFORMAT_SUBTYPE_IEC61937_DOLBY_MAT21;
    encoded.Data1=0x0c;
    CHECK(addEncoded(encoded,8,192000,0x63f,false));
    for(ULONG extension=0;extension<2;++extension){
        encoded.Data1=0x0a;
        CHECK(addEncoded(encoded,2,192000,3,extension!=0));
        encoded.Data1=0x10a;
        CHECK(addEncoded(encoded,2,192000,3,extension!=0));
    }
    for(ULONG extension=0;extension<2;++extension)
        CHECK(addEncoded(KSDATAFORMAT_SUBTYPE_IEC61937_DOLBY_MAT21,8,192000,0x63f,extension!=0));
    return STATUS_SUCCESS;
}
static NTSTATUS CreateCircuit(WDFDEVICE device){
    auto* init=AcxCircuitInitAllocate(device);if(!init)return STATUS_INSUFFICIENT_RESOURCES;
    UNICODE_STRING name=RTL_CONSTANT_STRING(L"SPARCACXRender");
    AcxCircuitInitSetComponentId(init,&component);AcxCircuitInitSetCircuitType(init,AcxCircuitTypeRender);
    auto status=AcxCircuitInitAssignName(init,&name);
    if(NT_SUCCESS(status))status=AcxCircuitInitAssignAcxCreateStreamCallback(init,CreateStream);
    if(!NT_SUCCESS(status)){AcxCircuitInitFree(init);return status;}
    WDF_OBJECT_ATTRIBUTES attributes;WDF_OBJECT_ATTRIBUTES_INIT(&attributes);
    ACXCIRCUIT circuit;status=AcxCircuitCreate(device,&attributes,&init,&circuit);
    if(!NT_SUCCESS(status)){if(init)AcxCircuitInitFree(init);return status;}
    const auto buildPins=[&]()->NTSTATUS {
    ACXPIN pins[2];ACX_PIN_CONFIG config;ACX_PIN_CONFIG_INIT(&config);
    config.Type=AcxPinTypeSink;config.Communication=AcxPinCommunicationSink;config.Category=&KSCATEGORY_AUDIO;config.MaxStreams=1;
    WDF_OBJECT_ATTRIBUTES_INIT(&attributes);attributes.ParentObject=circuit;
    CHECK(AcxPinCreate(circuit,&attributes,&config,&pins[0]));
    ACX_PIN_CONFIG_INIT(&config);config.Type=AcxPinTypeSource;config.Communication=AcxPinCommunicationNone;config.Category=&KSNODETYPE_HDMI_INTERFACE;
    CHECK(AcxPinCreate(circuit,&attributes,&config,&pins[1]));
    ACX_JACK_CONFIG jackConfig;ACX_JACK_CONFIG_INIT(&jackConfig);
    jackConfig.Description.ChannelMapping=0x63f;jackConfig.Description.ConnectionType=AcxConnTypeOtherDigital;
    jackConfig.Description.GeoLocation=AcxGeoLocHDMI;jackConfig.Description.GenLocation=AcxGenLocPrimaryBox;
    jackConfig.Description.PortConnection=AcxPortConnIntegratedDevice;
    attributes.ParentObject=pins[1];ACXJACK jack;CHECK(AcxJackCreate(pins[1],&attributes,&jackConfig,&jack));
    CHECK(AcxPinAddJacks(pins[1],&jack,1));CHECK(AddFormats(device,circuit,pins[0]));
    return AcxCircuitAddPins(circuit,pins,2);
    };
    status=buildPins();
    if(!NT_SUCCESS(status)){WdfObjectDelete(circuit);return status;}
    DeviceCtx(device)->circuit=circuit;return STATUS_SUCCESS;
}
NTSTATUS DevicePrepare(WDFDEVICE device,WDFCMRESLIST raw,WDFCMRESLIST translated){
    UNREFERENCED_PARAMETER(raw);UNREFERENCED_PARAMETER(translated);
    auto* c=DeviceCtx(device);if(c->added)return STATUS_SUCCESS;
    if(!c->circuit)CHECK(CreateCircuit(device));
    CHECK(AcxDeviceAddCircuit(device,c->circuit));c->added=TRUE;
    CaptureParentOnline(c->capture,true);return STATUS_SUCCESS;
}
NTSTATUS DeviceRelease(WDFDEVICE device,WDFCMRESLIST translated){
    UNREFERENCED_PARAMETER(translated);auto* c=DeviceCtx(device);
    CaptureParentOnline(c->capture,false);
    if(c->added){
        // RemoveCircuit deletes the object. Never re-add its stale handle.
        auto circuit=c->circuit;c->circuit=nullptr;c->added=FALSE;
        return AcxDeviceRemoveCircuit(device,circuit);
    }
    return STATUS_SUCCESS;
}
NTSTATUS DeviceAdd(WDFDRIVER driver,PWDFDEVICE_INIT init){
    // Source line identifies the failed initialization step in System events.
#define INIT_CHECK(call) do {const auto r=(call);if(!NT_SUCCESS(r))return InitFailure(driver,__LINE__,r);}while(0)
    ACX_DEVICEINIT_CONFIG acxInit;ACX_DEVICEINIT_CONFIG_INIT(&acxInit);INIT_CHECK(AcxDeviceInitInitialize(init,&acxInit));
    WDF_PNPPOWER_EVENT_CALLBACKS pnp;WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnp);
    pnp.EvtDevicePrepareHardware=DevicePrepare;pnp.EvtDeviceReleaseHardware=DeviceRelease;WdfDeviceInitSetPnpPowerEventCallbacks(init,&pnp);
    WDF_OBJECT_ATTRIBUTES attributes;WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attributes,DeviceContext);
    attributes.EvtDestroyCallback=DeviceDestroy;
    WDFDEVICE device;INIT_CHECK(WdfDeviceCreate(&init,&attributes,&device));
    ACX_DEVICE_CONFIG config;ACX_DEVICE_CONFIG_INIT(&config);INIT_CHECK(AcxDeviceInitialize(device,&config));
    auto* c=DeviceCtx(device);c->capture=CaptureCreate();
    if(!c->capture)return InitFailure(driver,__LINE__,STATUS_INSUFFICIENT_RESOURCES);
    INIT_CHECK(CaptureCreateChild(device,c->capture));
    INIT_CHECK(CreateCircuit(device));
#undef INIT_CHECK
    return STATUS_SUCCESS;
}
extern "C" DRIVER_INITIALIZE DriverEntry;
extern "C" NTSTATUS DriverEntry(PDRIVER_OBJECT object,PUNICODE_STRING registry){
    WDF_DRIVER_CONFIG config;WDF_DRIVER_CONFIG_INIT(&config,DeviceAdd);
    WDFDRIVER driver;CHECK(WdfDriverCreate(object,registry,WDF_NO_OBJECT_ATTRIBUTES,&config,&driver));
    ACX_DRIVER_CONFIG acx;ACX_DRIVER_CONFIG_INIT(&acx);return AcxDriverInitialize(driver,&acx);
}
