#pragma once
#include "SphericalHrtfBank.h"
#include "DirectionalField.h"
#include "RetargetableBrirConvolver.h"
#include "RmsFirBank.h"
#include "SparseDirectHrtf.h"
#include <atomic>
#include <limits>
#include <thread>

namespace xtc::spatial
{
// Factorized full-direction bank. Long source -> WORLD arrival responses are
// shared; 2,522 short head-relative HRIRs are stored once. Source interpolation
// has 24 directional emission ports (not 2,522 independent source channels).
struct TrackedBrirFieldDesign
{
    SpatialLayout sources,arrivals;
    std::shared_ptr<const SphericalHrtfBank> hrtf;
    // Selected fixed Direct policy, retained sparsely instead of replacing its
    // low-frequency time support with the short angular timing window.
    std::shared_ptr<const SparseDirectHrtf> measuredDirect;
    // Optional physical actuator C seed. decoder() remains an EAR-only offline
    // transfer; only the live decoder composes this post-ear matrix.
    std::shared_ptr<const RmsFirBank> physicalXtc;
    std::vector<MimoConvolver::Path> room;
    std::vector<MimoConvolver::Path> late,lateInjection;
    std::vector<std::array<double,3>> lateColour; // empty: exact old identity policy
    std::vector<float> lfeFilter{1};
    juce::String report,error;
    juce::String lateRecipeFingerprint; // new explicit Late policy only; old archives remain empty
    int support=0;
    double hrtfBuildMs=0,roomBuildMs=0,lateBuildMs=0;
    explicit operator bool()const noexcept{return error.isEmpty()&&(hrtf||measuredDirect)&&!room.empty();}
    static std::shared_ptr<const TrackedBrirFieldDesign> create(const std::vector<StereoBrir>&,
        ContinuousHrtfField::Settings,const PerceptualFieldSettings&,juce::String&,
        const std::function<bool()>& cancel={},std::shared_ptr<const LearnedHrtfModel> model={},
        const std::vector<StereoBrir>* retainedDirect=nullptr,bool physicalStereoAnchors=false);
    int decoderSupport()const noexcept{return measuredDirect?measuredDirect->support():hrtf->support();}
    int referenceSample()const noexcept{return measuredDirect?measuredDirect->referenceSample():ContinuousHrtfField::centreSample;}
    std::vector<RetargetableBrirConvolver::Response> decoder(const ListenerRotation&)const;
    static void geometry(SpatialLayout& sources,SpatialLayout& arrivals,const std::vector<StereoBrir>& measured={});
    static void arrivalGeometry(const SpatialLayout& sources,SpatialLayout& arrivals);
};
class TrackedBrirField final
{
public:
    TrackedBrirField();
    ~TrackedBrirField();
    bool prepare(std::shared_ptr<const TrackedBrirFieldDesign>,int maximumBlock,juce::String&,bool worker=true);
    // Single control producer. Loss of tracking holds the last valid pose.
    // Exact repeated rotations (including q/-q) retain the accepted generation;
    // a terminal failed generation remains retryable. No angular deadband.
    bool enqueueListener(const ListenerRotation&)noexcept;
    // Control only: complete same-family cell and rotation are one generation.
    // The host owns bank-family provenance; all four supports must match seed.
    bool enqueueListener(const ListenerRotation&,std::shared_ptr<const RmsFirBank>)noexcept;
    bool process(const float*const* sources,float*const* ears,int samples)noexcept;
    // Explicit offline diagnostic on the process-owning thread only. No clocks
    // are queried when its thread-local target is null (normal playback).
    // Caller retains the target until restoring the previous pointer; this does
    // not enable timing on a device/worker thread or mutate the DSP design.
    struct OfflineTiming
    {
        bool captured=false,completed=false;
        int samples=0,decoderPartitions=0,decoderSupport=0;
        size_t decoderBytes=0,roomBytes=0,lateBytes=0,lfeBytes=0;
        double lfeMs=0,sendMs=0,roomMs=0,lateMs=0,alignmentMs=0,decoderMs=0,totalMs=0;
        std::uint64_t headPartitionsBefore=0,headPartitionsAfter=0,transitionsBefore=0,transitionsAfter=0;
        std::uint32_t sourceNonzeroMask=0,arrivalNonzeroMask=0;
    };
    static OfflineTiming* exchangeThreadTimingTarget(OfflineTiming*)noexcept;
    void reset()noexcept;
    int latencySamples()const noexcept{return std::max(room.latencySamples(),late.latencySamples())+head.latencySamples();}
    int warmupSamples()const noexcept{return latencySamples()+(design?design->support+design->decoderSupport()+physicalSupportExtra:0);}
    size_t memoryBytes()const noexcept;
    enum MemoryBasis : std::uint32_t
    {
        dspEstimate=1u, logicalBufferPayload=2u, vectorCapacityPayload=4u,
        fixedStoragePayload=8u, conservativeTextEstimate=16u, bankEstimate=32u
    };
    enum MemoryUnknown : std::uint32_t
    {
        allocatorStorage=1u, jucePrivateStorage=2u, runtimeObjectMetadata=4u,
        designObjectAndTextMetadata=8u, bankObjectAndTextMetadata=16u
    };
    enum MemoryExcluded : std::uint32_t
    {
        preparationTransient=1u, queryTransient=2u, osThreadResources=4u,
        externalSceneGraphOwners=8u
    };
    struct MemoryComponent
    {
        const void* identity=nullptr;
        size_t accountedPayloadBytes=0;
        std::uint32_t basis=0,unknown=0;
        bool overflow=false;
        bool add(size_t bytes)noexcept
        {
            if(overflow)return false;
            if(bytes>std::numeric_limits<size_t>::max()-accountedPayloadBytes)
            {overflow=true;return false;}
            accountedPayloadBytes+=bytes;return true;
        }
        bool addElements(size_t count,size_t elementBytes)noexcept
        {
            if(elementBytes&&count>std::numeric_limits<size_t>::max()/elementBytes)
            {overflow=true;return false;}
            return add(count*elementBytes);
        }
    };
    struct RetainedMemoryReport
    {
        MemoryComponent runtime,sharedDesign,sharedBank;
        std::uint32_t excluded=preparationTransient|queryTransient|osThreadResources|externalSceneGraphOwners;
        bool poolPrepared=false;
        std::uint32_t unknownMask()const noexcept
        {return runtime.unknown|sharedDesign.unknown|sharedBank.unknown;}
        // A valid subtotal can still be PARTIAL: inspect unknownMask/excluded.
        // On overflow leave the caller's value untouched, never wrap/succeed.
        bool accountedPayload(size_t& bytes)const noexcept
        {
            if(runtime.overflow||sharedDesign.overflow||sharedBank.overflow)return false;
            MemoryComponent sum;
            if(!sum.add(runtime.accountedPayloadBytes)||!sum.add(sharedDesign.accountedPayloadBytes)
                ||!sum.add(sharedBank.accountedPayloadBytes))return false;
            bytes=sum.accountedPayloadBytes;return true;
        }
    };
    // CONTROL observation only. Caller holds stable ownership, with no concurrent
    // prepare/destruction/design mutation. No allocation, locks or worker access;
    // pool bytes are its immutable prepared count. Identities do not own lifetimes.
    // This separate PARTIAL report does not change memoryBytes/admission policy.
    RetainedMemoryReport retainedMemoryReport()const noexcept;
    MimoConvolver::ExecutionStats executionStats()const noexcept{auto a=room.executionStats(),b=late.executionStats();return {a.submitted+b.submitted,a.completed+b.completed,a.consumed+b.consumed,a.fallback+b.fallback,a.workers+b.workers};}
    // requested counts accepted distinct/retried filter generations, not pose packets.
    struct TrackingStats
    {
        std::uint64_t requested=0,prepared=0,applied=0,rejected=0,failures=0;
        // Request IDs, independent of transition counts and skipped poses.
        std::uint64_t committedGeneration=0,appliedGeneration=0;
    };
    TrackingStats trackingStats()const noexcept
    {
        return {requested.load(),prepared.load(),applied.load(),rejected.load(),failures.load(),
                head.committedLiveGeneration(),head.appliedLiveGeneration()};
    }
    std::uint64_t preparedFilterGeneration()const noexcept{return publishedGeneration.load(std::memory_order_acquire);}
private:
    friend struct TrackedBrirFieldTestAccess;
    // Policy3 only: private prepared contexts/children, never shared design scratch.
    // Retire on the lifecycle owner after ingress/audio access is quiescent.
    struct QueryPool;
    std::unique_ptr<QueryPool> queryPool;
    void prepareCalibratedQueryPool();
    const std::vector<RetargetableBrirConvolver::Response>* decodeCalibrated(
        const ListenerRotation&,std::uint64_t generation);
    std::array<std::uint64_t,3> calibratedQueryStats()const noexcept;
    void recordTerminalFailure(std::uint64_t generation)noexcept;
    std::shared_ptr<const TrackedBrirFieldDesign> design;
    MimoConvolver room,late,lfeTail;
    RetargetableBrirConvolver head;
    juce::AudioBuffer<float> arrivals;
    juce::AudioBuffer<float> filtered,lateInput,lfeTailOutput;
    juce::AudioBuffer<float> lateColoured;
    std::array<PerceptualLateColour,25> lateColour;
    juce::AudioBuffer<float> alignmentDelay;
    int alignmentPosition=0;
    std::vector<float> lfeHistory;
    int lfePosition=0;
    std::array<float,MimoConvolver::partitionSize> lfeTailDelay{};
    int lfeTailDelaySamples=0,lfeTailDelayPosition=0;
    std::array<ListenerRotation,64> poses{};
    // Shared ownership is touched only by ingress/worker/lifecycle, never audio.
    std::array<std::shared_ptr<const RmsFirBank>,64> cells{};
    std::array<std::uint64_t,64> poseGenerations{};
    std::atomic<unsigned> read{0},write{0};
    std::atomic<bool> stop{false};
    std::atomic<std::uint64_t> requested{0},prepared{0},applied{0},rejected{0},failures{0};
    // Only the single ingress producer reads/writes this accepted-pose cache.
    // reset clears excitation, not this retained filter configuration.
    ListenerRotation acceptedPose;
    std::shared_ptr<const RmsFirBank> acceptedCell;
    int physicalSupportExtra=0;
    std::uint64_t acceptedGeneration=0;
    bool hasAcceptedPose=false;
    std::atomic<std::uint64_t> failedGeneration{0}; // Terminal worker result only.
    std::atomic<std::uint64_t> publishedGeneration{0};
    std::thread worker;
};
}
