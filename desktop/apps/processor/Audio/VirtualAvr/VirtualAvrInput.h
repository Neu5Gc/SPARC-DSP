#pragma once
#include "PcmQueue.h"
#include <mutex>
#include <string>
#include <thread>

namespace xtc::avr
{
struct Diagnostics
{
    bool connected = false, receiving = false, connecting=false, renderBlocked=false;
    std::string renderBlockReason;
    unsigned transport = 0, channels = 0, mask = 0;
    std::uint64_t sourceEpoch = 0;
    std::uint32_t dynamicMask = 0; // Receiver diagnostics only. Never used for rendering.
    std::uint64_t packets = 0, decodedFrames = 0, resets = 0, underruns = 0, overruns = 0;
    std::uint64_t generation=0, sequence=0, driverDrops=0, discardedCarrierBytes=0;
    std::uint64_t generationPackets=0, generationBytes=0, firstBytePosition=0, nextBytePosition=0;
    std::uint64_t statusGeneration=0, statusNextSequence=0, statusQueuedPackets=0, rejectedBacklogBytes=0;
    SparcFormat format{};
    double bufferMs = 0, readRatio=1;
    std::string message = "SPARC input connects automatically when selected.";
    bool decodeRejected = false,mat21Test=false;
    bool mat21Muted() const noexcept {return connected&&decodeRejected&&transport==SparcMat21;}
};
class VirtualAvrInput
{
public:
    static constexpr int maximumBlockSize = PcmQueue::maximumBlockSize;
    static constexpr bool supportsBlockSize(int samples) noexcept
    { return samples > 0 && samples <= maximumBlockSize; }
    ~VirtualAvrInput();
    // Lifecycle caller pauses audio callbacks around start/reset; stop precedes
    // the callback lock. UAC is requested only by an explicit Connect action.
    void start (double outputRate, bool authorize = false,
                int maximumOutputBlockSize = maximumBlockSize);
    void stop();
    // Callback-safe admission shared by PCM and all scene metadata consumers.
    bool acceptsCallbackSize(int samples) noexcept;
    void read (float* const*, int channels, int samples) noexcept;
    Diagnostics diagnostics() const;
    // Deliberately per engine instance. Never restored from a project.
    void setMat21Test(bool enable) noexcept {
        auto revision=mat21Request.load();
        while(bool(revision&1)!=enable&&!mat21Request.compare_exchange_weak(revision,revision+1)){}
    }
    bool mat21TestEnabled() const noexcept {return bool(mat21Request.load()&1);}
    // Audio thread only, after read(). Not the scene renderer's epoch.
    std::uint64_t meterEpoch() const noexcept { return pulledEpoch; }
    const Frame* sceneSamples() const noexcept { return scene.data(); }
private:
    friend struct VirtualAvrInputTestAccess;
    void run (bool authorize);
    void report (const std::string&);
    PcmQueue queue;
    std::uint64_t pulledEpoch = 0;
    std::vector<Frame> scene = std::vector<Frame> (maximumBlockSize);
    std::thread worker;
    std::atomic<bool> stopping {false}, running {false};
    std::atomic<bool> callbackCapacityFault {false};
    // An odd request enables one session. Re-enabling never revives
    // a previously buffered session, even if the producer was asleep.
    std::atomic<std::uint64_t> mat21Request {0},mat21Admission {0};
    mutable std::mutex mutex;
    Diagnostics state;
};
}
