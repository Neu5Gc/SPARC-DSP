#pragma once
#include "LiveSources.h"
#include "NextGenSpatial.h"
#include "Spatialization/Scene.h"
#include "Spatialization/MimoConvolver.h"
#include <atomic>
#include "Spatialization/TrackedBrirField.h"
#include "Spatialization/TrackedStereoXtc.h"
#include "MeasuredYawRenderer.h"
#include "Xtc/Processing/MonoCorrection.h"
#include "../VirtualAvr/SceneFrames.h"
#include "../VirtualAvr/SpeakerTrim.h"

namespace xtc::spatial
{
class SceneRuntime
{
public:
    LiveSources liveSources; // audio thread only
    // Non-owning, lifetime bounded by the parent graph.
    NextGenSpatial* nextGen=nullptr;
    bool prepare(const std::vector<SceneSource>&,const SpatialLayout&,int inputs,int outputs,int block,
                 const std::vector<MimoConvolver::Path>&,juce::String&,
                 avr::DolbyRenderTarget=avr::DolbyRenderTarget::speakers,
                 std::shared_ptr<const TrackedBrirFieldDesign> tracked={},std::array<int,2> ears={-1,-1},bool pcmOnly=false,bool stereoOnly=false,
                 std::shared_ptr<const TrackedStereoXtcDesign> stereo={},
                 std::shared_ptr<const xtc::MonoCorrectionProfile> monoProfile={},
                 std::shared_ptr<const MeasuredYawDesign> measured={});
    bool process(const juce::AudioBuffer<float>&,juce::AudioBuffer<float>&,int samples,const avr::Frame* external=nullptr) noexcept;
    // Single control-thread producer; audio callback is the single consumer.
    // A full queue is reported, never blocks and never replaces unconsumed events.
    bool enqueue(const ScenePoseEvent&) noexcept;
    bool enqueueMeasuredYaw(double degrees,bool enabled=true)noexcept{return measuredYaw&&measuredYaw->enqueue(degrees,enabled);}
    bool enqueueListener(const ListenerRotation& r)noexcept{return enqueueListenerPose({r});}
    bool enqueuePhysicalListener(const ListenerRotation& r,std::shared_ptr<const RmsFirBank> cell) noexcept
    {return tracked&&tracked->enqueueListener(r,std::move(cell));}
    bool enqueueListenerPose(const ListenerPose& p)noexcept{return trackedStereo?trackedStereo->enqueue(p):tracked&&tracked->enqueueListener(p.rotation);}
    TrackedBrirField::TrackingStats trackingStats()const noexcept
    {
        if(measuredYaw){const auto s=measuredYaw->stats();return {s.requested,s.requested,s.applied,s.rejected,s.failures};}
        if(trackedStereo){const auto s=trackedStereo->stats();return {s.requested,s.prepared,s.applied,s.rejected,s.failures};}
        return tracked?tracked->trackingStats():TrackedBrirField::TrackingStats{};
    }
    juce::String trackingDetail()const{return trackedStereo?trackedStereo->detail():juce::String{};}
    void reset() noexcept;
    MimoConvolver::ExecutionStats executionStats() const noexcept{return tracked?tracked->executionStats():convolver.executionStats();}
    int latencySamples() const noexcept{return measuredYaw?measuredYaw->latencySamples():mono.latencySamples()+(trackedStereo?trackedStereo->latencySamples():tracked?tracked->latencySamples():convolver.latencySamples());}
    int warmupSamples() const noexcept{return measuredYaw?measuredYaw->warmupSamples():mono.warmupSamples()+(trackedStereo?trackedStereo->warmupSamples():tracked?tracked->warmupSamples():convolver.latencySamples()+convolver.resources().longestImpulse);}
    // Existing per-runtime payload scope; not a Graph/transition/allocator total.
    size_t memoryBytes() const noexcept
    {
        return (measuredYaw?measuredYaw->memoryBytes():trackedStereo?trackedStereo->memoryBytes():tracked?tracked->memoryBytes():convolver.resources().allocatedBytes)
            +(size_t)basisBuffer.getNumChannels()*basisBuffer.getNumSamples()*sizeof(float)
            +(size_t)trackedEars.getNumChannels()*trackedEars.getNumSamples()*sizeof(float)
            +mono.memoryBytes()+monoSharedBytes+(size_t)monoSource.getNumChannels()*monoSource.getNumSamples()*sizeof(float)
            +(size_t)stereoSource.getNumChannels()*stereoSource.getNumSamples()*sizeof(float);
    }
    std::int64_t sampleTime() const noexcept{return publishedSample.load();}
    std::uint64_t inputEpochRevision() const noexcept{return epochRevision;}
private:
    friend struct SceneRuntimeMemoryTestAccess;
    struct Voice
    {
        int input=0;SceneSourceKind kind=SceneSourceKind::bed;float maximumGain=1;
        ScenePanner::Gains initial{},current{},target{},step{};
        ScenePose initialPose{},pose{};
        float displayGain=1;
        int remaining=0;
    };
    struct Event {int voice=0;std::int64_t sample=-1;ScenePanner::Gains gains{};ScenePose pose{};float gain=1;};
    std::array<ScenePose,32> pcmPose{},matPose{};
    ScenePanner panner;
    std::array<ScenePanner::Gains,avr::sceneChannels> externalGains{};
    std::array<ScenePanner::Gains,avr::matStaticChannels> matStaticGains{};
    avr::SpeakerTrim speakerTrim;
    avr::TrimState externalTrim{};
    std::array<float,16> externalTrimGains{};
    std::array<ScenePanner::Gains,9> pcmGains{};
    unsigned directBedMask=0;
    std::array<avr::ObjectPoint,avr::sceneChannels> externalPoints{};
    bool externalMat=false;
    std::uint32_t externalMatKnown=0;
    bool externalKnown=false;
    bool pcmOnly=false;
    bool stereoOnly=false;
    std::array<int,2> stereoInputs{-1,-1},stereoPorts{-1,-1};
    std::array<float,2> stereoInputGains{1,1};
    avr::DolbyRenderTarget metadataTarget=avr::DolbyRenderTarget::speakers;
    bool externalStream=false;
    std::uint64_t externalEpoch=0,epochRevision=0;
    std::array<float,32> lastOutput{},transitionStart{};
    int inputTransition=0;
    std::array<int,32> directionalIndices{};
    std::array<Voice,32> voices{};
    std::array<Event,128> queue{};
    std::atomic<unsigned> write{0},read{0};
    std::atomic<std::int64_t> publishedSample{0};
    std::int64_t position=0,lastQueued=-1;
    int voiceCount=0,inputCount=0,outputCount=0,basisCount=0,lfe=-1,capacity=0;
    MimoConvolver convolver;
    xtc::MonoCorrection mono;
    juce::AudioBuffer<float> monoSource;
    juce::AudioBuffer<float> stereoSource;
    bool monoEnabled=false;
    size_t monoSharedBytes=0;
    std::unique_ptr<TrackedBrirField> tracked;
    std::unique_ptr<TrackedStereoXtc> trackedStereo;
    std::unique_ptr<MeasuredYawRenderer> measuredYaw;
    std::array<int,2> trackedOutputs{-1,-1};
    juce::AudioBuffer<float> trackedEars;
    juce::AudioBuffer<float> basisBuffer;
    ScenePanner::Gains gainsFor(const SceneSource&) const noexcept;
    bool finishOutput(bool ok,juce::AudioBuffer<float>&,int samples) noexcept;
    bool render(juce::AudioBuffer<float>&,int samples)noexcept;
};
}
