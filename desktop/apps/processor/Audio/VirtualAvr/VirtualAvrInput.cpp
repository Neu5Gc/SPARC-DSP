#include "VirtualAvrInput.h"
#include "AvrBootstrap.h"
#include "TransportState.h"
#include "RawDeviceConnection.h"
#include <chrono>
#include <cstring>
#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#endif

namespace xtc::avr
{
namespace {
struct QueueBackpressure : std::runtime_error { using std::runtime_error::runtime_error; };
}
VirtualAvrInput::~VirtualAvrInput() { stop(); }
void VirtualAvrInput::stop()
{
    running.store(false,std::memory_order_release); stopping.store(true);
    if(worker.joinable())worker.join();
    mat21Admission.store(0);
    queue.discontinuity();
}
void VirtualAvrInput::start(double rate,bool authorize,int maximumOutputBlockSize)
{
    stop();queue.reset();
    callbackCapacityFault.store(!supportsBlockSize(maximumOutputBlockSize),std::memory_order_release);
    {std::lock_guard lock(mutex);state={};state.connecting=std::abs(rate-48000.0)<=0.1&&supportsBlockSize(maximumOutputBlockSize);}
    if(!supportsBlockSize(maximumOutputBlockSize))
    {report("Virtual AVR requires an output buffer of 1 to 8192 samples. Select a smaller buffer in Preferences.");return;}
    if(std::abs(rate-48000.0)>0.1){report("Virtual AVR needs a 48000 Hz SPARC output. Input is muted.");return;}
    stopping=false;
    worker=std::thread([this,authorize] {
        try {run(authorize);}
        catch(const std::exception& e){report(std::string("SPARC input stopped: ")+e.what());}
        catch(...){report("SPARC input stopped after an unexpected receiver failure.");}
        queue.discontinuity();running.store(false,std::memory_order_release);
        std::lock_guard lock(mutex);state.connected=state.receiving=state.connecting=false;state.dynamicMask=0;
    });
}
void VirtualAvrInput::report(const std::string& text)
{std::lock_guard lock(mutex);state.message=text;}
Diagnostics VirtualAvrInput::diagnostics() const
{
    std::lock_guard lock(mutex);auto result=state;
    result.mat21Test=mat21TestEnabled();
    result.bufferMs=queue.bufferedMs();result.underruns=queue.underruns.load();
    if(result.connected&&result.decodeRejected)
    {
        result.renderBlocked=true;
        result.renderBlockReason=result.mat21Muted()?"MAT 2.1 input muted. Select multichannel PCM and restart playback."
                                                  :"Input decode failed. Check the source format.";
    }
    result.overruns=queue.overruns.load();result.readRatio=queue.latestRatio.load();
    if(callbackCapacityFault.load(std::memory_order_acquire))
    {
        result.renderBlocked=true;
        result.renderBlockReason="Virtual AVR output buffer exceeds the prepared scene capacity (1 to 8192 samples).";
        result.message=result.renderBlockReason+" Select a smaller buffer in Preferences.";
    }
    return result;
}
bool VirtualAvrInput::acceptsCallbackSize(int samples) noexcept
{
    const bool valid=supportsBlockSize(samples);
    callbackCapacityFault.store(!valid,std::memory_order_release);
    return valid;
}
void VirtualAvrInput::read(float* const* out,int channels,int samples) noexcept
{
    pulledEpoch=0;
    if(samples<=0)return;
    if(!acceptsCallbackSize(samples))
    {
        for(int i=0;i<channels;++i)if(out&&out[i])std::fill_n(out[i],samples,0.f);
        return;
    }
    if(running.load(std::memory_order_acquire))
    {
        const auto admission=mat21Admission.load(std::memory_order_acquire);
        pulledEpoch=queue.pull(out,channels,samples,scene.data());
        // The consumer cannot wait for an IPC read, the queue producer
        // or a segment reset. Retire stale MAT before any DSP sees it.
        if(scene[0].mat.version && (!(admission&1) || admission!=mat21Request.load()
                                   || admission!=mat21Admission.load(std::memory_order_acquire)))
        {
            for(int i=0;i<channels;++i)if(out&&out[i])std::fill_n(out[i],samples,0.f);
            pulledEpoch=0;
            Frame silent{};silent.epoch=UINT64_MAX;
            std::fill_n(scene.data(),samples,silent);
        }
    }
    else
    {
        for(int i=0;i<channels;++i)if(out[i])std::fill_n(out[i],samples,0.f);
        std::fill_n(scene.data(),samples,Frame{});
    }
}
void VirtualAvrInput::run(bool authorize)
{
#ifdef _WIN32
    using Clock=std::chrono::steady_clock;
    (void)authorize;
    while(!stopping.load())
    {
        std::string error;
        report("Connecting to the installed SPARC Virtual AVR...");
        HANDLE handle=static_cast<HANDLE>(openInput(stopping,error));
        if(!handle) { report(error); return; }
        RawDeviceConnection device(handle);
        const auto registration=device.registerNotifications();
        if(registration!=CR_SUCCESS)
            throw std::runtime_error("Cannot monitor SPARC device removal (CM "+std::to_string(registration)+"). Input closed.");
        queue.discontinuity();
        LARGE_INTEGER connectedAt{},qpcFrequency{};
        QueryPerformanceCounter(&connectedAt);QueryPerformanceFrequency(&qpcFrequency);
        const ConnectionBoundary connection(connectedAt.QuadPart,qpcFrequency.QuadPart);
        {std::lock_guard lock(mutex);state.connected=true;state.connecting=false;state.decodeRejected=false;
         state.channels=state.mask=state.dynamicMask=state.transport=0;state.message="Connected; waiting for audio from Windows.";}
        auto packet=std::make_unique<SparcPacket>();
        TransportState continuity;
        bool idle=true,failedGeneration=false,reconnect=true;
        std::uint64_t matSegment=0;
        Decoder decoder([this](std::span<const Frame> pcm)
        {
            // Capacity released by an epoch change belongs to the consumer.
            // A short receiver-thread wait lets its acknowledgement arrive;
            // the audio callback never waits and the producer never overwrites it.
            const auto deadline=Clock::now()+std::chrono::milliseconds(50);
            while(!queue.hasSpace(pcm.size())&&!stopping.load()&&Clock::now()<deadline)
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            if(stopping.load()||!queue.push(pcm))
                throw QueueBackpressure("PCM consumer unavailable; input restarts on the next valid packet.");
            std::lock_guard lock(mutex);state.decodedFrames+=pcm.size();
        },[this] {
            queue.discontinuity();
            std::lock_guard lock(mutex);++state.resets;
        });
        running.store(true,std::memory_order_release);
        auto lastPacket=Clock::now(),lastStatus=lastPacket;
        const auto reset=[&] {
            const auto partial=decoder.pendingCarrierBytes();
            queue.discontinuity();decoder.reset();continuity.invalidate();idle=true;failedGeneration=false;
            std::lock_guard lock(mutex);++state.resets;state.receiving=state.decodeRejected=false;
            state.channels=state.mask=state.dynamicMask=0;state.discardedCarrierBytes+=partial;
        };
        while(!stopping.load())
        {
            if(matSegment&&matSegment!=mat21Request.load()){
                reset();matSegment=0;mat21Admission.store(0);
                report("MAT 2.1 experiment changed. Waiting for a fresh burst.");
            }
            DWORD received=0,ioError=ERROR_SUCCESS;
            if(!device.control(SPARC_AVR_IOCTL_READ,packet.get(),sizeof *packet,received,ioError))
            {
                const auto code=ioError;
                if(code!=ERROR_NO_MORE_ITEMS&&code!=ERROR_NO_DATA&&code!=ERROR_NOT_READY)
                {
                    reconnect=code!=ERROR_ACCESS_DENIED;
                    report("SPARC IPC disconnected (Windows "+std::to_string(code)+"). Check the device and read access.");
                    break;
                }
            }
            else if(received)
            {
                const auto& h=packet->header;
                if(!validatePacket(h,received))throw std::runtime_error("Invalid SPARC IPC packet.");
                if(h.flags&SparcProtected){report("Protected transport refused. Input stopped.");reconnect=false;break;}
                if(!connection.accepts(h))
                {
                    // Keep this distinct from driver drop counters and decoder errors.
                    std::lock_guard lock(mutex);state.rejectedBacklogBytes+=h.payload_bytes;continue;
                }
                const bool boundary=continuity.packet(h);
                const auto request=mat21Request.load();
                const auto enableMat=h.format.transport==SparcMat21&&(request&1)?request:0;
                if(enableMat&&(h.flags&~SparcDiscontinuity)){
                    reset();report("MAT 2.1 transport loss. Waiting for a fresh burst.");continue;
                }
                if(boundary||idle||enableMat!=matSegment)
                {
                    const auto bytesPerSecond=std::uint64_t(h.format.carrier_rate)*h.format.block_align;
                    const auto periodFrames=(std::uint64_t(h.format.period_bytes)*48000+bytesPerSecond-1)/bytesPerSecond;
                    queue.setTransportPeriodFrames(static_cast<std::uint32_t>(periodFrames));
                    const auto partial=decoder.pendingCarrierBytes();
                    queue.discontinuity();decoder.beginInputSegment(h,enableMat!=0,enableMat!=0);
                    matSegment=enableMat;
                    mat21Admission.store(matSegment,std::memory_order_release);
                    failedGeneration=false;
                    std::lock_guard lock(mutex);++state.resets;state.discardedCarrierBytes+=partial;
                    state.channels=state.mask=state.dynamicMask=0;state.receiving=state.decodeRejected=false;
                }
                idle=false;lastPacket=Clock::now();
                {
                    // Count admitted raw bytes even if decoding this packet fails.
                    // A generation reset may purge a driver's unread tail without
                    // increasing that new generation's drop counters.
                    std::lock_guard lock(mutex);
                    if(!state.packets||state.generation!=h.generation)
                    {state.generationPackets=state.generationBytes=0;state.firstBytePosition=h.byte_position;}
                    ++state.packets;++state.generationPackets;state.generationBytes+=h.payload_bytes;
                    state.nextBytePosition=h.byte_position+h.payload_bytes;
                    state.transport=h.format.transport;state.format=h.format;
                    state.generation=h.generation;state.sequence=h.sequence;state.driverDrops=h.dropped_packets;
                }
                try
                {
                    if(!failedGeneration)decoder.push(h,{packet->payload,h.payload_bytes});
                    std::lock_guard lock(mutex);
                    state.sourceEpoch=queue.sourceEpoch();
                    state.channels=decoder.decodedChannels();state.mask=decoder.decodedMask();
                    state.dynamicMask=decoder.decodedDynamicMask();state.receiving=!failedGeneration;
                    if(!failedGeneration){
                        if(h.format.transport==SparcPcm)state.message="PCM -> renderer | "+std::to_string(state.channels)+" named channels";
                        else if(h.format.transport==SparcMat10)state.message="TrueHD / MAT 1.0 experimental";
                        else if(h.format.transport==SparcDdp||h.format.transport==SparcDdpAtmos)
                            state.message=state.channels==16?"DD+ JOC experimental":"DD+";
                        else if(matSegment)state.message=state.channels==sceneChannels?"MAT 2.1 experimental: 7.1.4 + moving objects / 48 kHz."
                            :state.channels?"MAT 2.1 experimental: 7.1.4 / 48 kHz."
                            :"MAT 2.1 experimental: synchronizing.";
                    }
                }
                catch(const QueueBackpressure& e){reset();report(e.what());}
                catch(const std::exception& e)
                {
                    const auto partial=decoder.pendingCarrierBytes();
                    decoder.reset();queue.discontinuity();failedGeneration=true;
                    {std::lock_guard lock(mutex);state.receiving=false;state.decodeRejected=true;
                     state.channels=state.mask=state.dynamicMask=0;state.discardedCarrierBytes+=partial;state.message=e.what();}
                }
                continue;
            }
            const auto now=Clock::now();
            if(now-lastStatus>=std::chrono::milliseconds(10))
            {
                SparcStatus status{};received=0;lastStatus=now;
                if(!device.control(SPARC_AVR_IOCTL_STATUS,&status,sizeof status,received,ioError))
                {report("SPARC status unavailable; reconnecting without elevation.");break;}
                if(!validStatus(status,received))throw std::runtime_error("Invalid SPARC IPC status.");
                {std::lock_guard lock(mutex);state.statusGeneration=status.generation;
                    state.statusNextSequence=status.next_sequence;state.statusQueuedPackets=status.queued_packets;}
                const auto transport=continuity.status(status);
                if(transport==TransportState::State::protectedContent)
                {report("Protected transport refused. Input stopped.");reconnect=false;break;}
                if(transport==TransportState::State::gap){reset();report("Transport loss or generation change; stale audio discarded.");}
                else if(transport==TransportState::State::inactive&&!idle)
                {
                    // ABI1 reports Pause and Stop alike. Close this decode segment
                    // promptly; a same-generation Resume begins a clean segment.
                    // Complete MAT output drains before the 100 ms queue expires.
                    try
                    {
                        const auto partial=decoder.pendingCarrierBytes();
                        if(!failedGeneration)decoder.finish();
                        queue.finish();
                        {std::lock_guard lock(mutex);state.discardedCarrierBytes+=partial;state.receiving=false;state.dynamicMask=0;}
                        if(!failedGeneration)report(partial?"Paused/stopped; incomplete carrier bytes discarded; complete audio drained."
                                                           :"Paused/stopped; complete audio drained. Waiting for playback.");
                    }
                    catch(const QueueBackpressure& e){reset();report(e.what());}
                    catch(const std::exception& e){reset();failedGeneration=true;report(e.what());}
                    decoder.reset();idle=true;
                }
            }
            if(!idle&&now-lastPacket>std::chrono::milliseconds(250))
            {
                // A running transport that stalls is not an EOF. Do not flush
                // old decoder output into a queue which has already gone silent.
                reset();report("Input stalled; stale decoder state discarded. Waiting for a fresh segment.");
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        queue.discontinuity();running.store(false,std::memory_order_release);
        {std::lock_guard lock(mutex);state.connected=state.receiving=false;state.dynamicMask=0;}
        if(!reconnect)return;
        // Keep the registration alive until PnP commits or cancels its query.
        // REMOVEPENDING is terminal for this handle too; do not require COMPLETE.
        // Reopening during query-remove would obstruct the user's operation.
        if(device.waitingForRemoval())report("SPARC device removal pending; input closed. Waiting for Windows.");
        while(device.waitingForRemoval()&&!stopping.load())
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        for(int i=0;i<10&&!stopping.load();++i)std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
#else
    (void)authorize;report("Virtual AVR requires Windows.");
#endif
}
}
