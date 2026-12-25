#pragma once
#include "MimoPluginHost.h"
#include "PreparedBusStage.h"
#include "PreparedOutputMatrices.h"
#include "Spatialization/MimoConvolver.h"
#include "Spatialization/SpatialConfiguration.h"
#include "Routing/RoutingModel.h"
#include "Spatialization/SpatialBrirExport.h"
#include "Audio/Engine/RuntimePeakMonitor.h"
#include "Audio/Engine/RmsCoefficients.h"
#include "SceneRuntime.h"
#include "Spatialization/TrackedStereoXtc.h"

namespace xtc::spatial
{
// Resolve again from the same role bindings on archive replay.
std::array<int,2> sceneEarOutputs(const SpatialConfiguration&,const std::vector<OutputChannelConfig>&);

// Worker-only, routing-independent source admission. Uses the same selected
// effective originals and source edits as playback, without composing the matrix or
// preparing devices, plugins, room synthesis or output stages.
juce::String preflightSourceOrirMimoAdmission(const SpatialConfiguration&,
    const std::function<bool()>& cancelled = {});
inline bool sceneEndpointIdentity(const SpatialConfiguration& c,const OutputMatrixFilters& f,int outputs)
{
    for(const auto* paths:{&f.c,&f.d})
    {
        if(paths->size()!=(size_t)outputs)return false;
        for(int i=0;i<outputs;++i){const auto& p=(*paths)[(size_t)i];if(p.input!=i||p.output!=i||p.taps.size()!=1||p.taps[0]!=1)return false;}
    }
    for(const auto* routes:{&c.spatialToVirtual,&c.virtualToHardware})
    {
        if(routes->size()!=(size_t)outputs)return false;
        for(int i=0;i<outputs;++i){const auto& r=(*routes)[(size_t)i];if(r.input!=i||r.output!=i||r.gain!=1||r.impulseFile.isNotEmpty())return false;}
    }
    return true;
}
struct SpatialStageDiagnostics
{
    int state=0,latencySamples=0;
    double processMs=0;
    float peakDb=-160;
};
struct PreparedBrirSourceCache;
struct SpatialImpulsePreview;
struct SpatialGraphDesign
{
    SpatialConfiguration configuration;
    bool sceneGraph=false;
    SpatialLayout sceneBasis;
    std::vector<SceneSource> sceneSources;
    // A complete Scene-basis -> endpoint transfer lives in outputs for sceneGraph.
    // Component banks are preparation-only; exact archives store the composed result.
    std::array<std::vector<MimoConvolver::Path>,3> fieldComponents;
    // Derived display cache of true FL room -> ears, before XTC/output shaping.
    // Optional bounded metadata companion; older archives may lack this stage.
    std::shared_ptr<const SpatialImpulsePreview> roomImpulsePreview;
    juce::String decoderReferenceFingerprint;
    std::shared_ptr<const RmsFirBank> physicalXtc;
    juce::String physicalXtcHash;
    // Nonlinear pre-H*C stage for the exact fixed virtual Stereo parent C.
    std::shared_ptr<const ::xtc::MonoCorrectionProfile> monoProfile;
    std::array<std::vector<float>,4> monoParentW4;
    double monoReferenceGainLinear=1.0;
    int matrixInputs=0,virtualChannels=0,physicalOutputs=0;
    int referenceDelaySamples=0;
    int appliedBrirTrimSamples=0,appliedTargetTrimSamples=0;
    std::array<int,2> virtualXtcTrim{}; // Worker-only cross-pose compatibility.
    int suggestedBrirTrimSamples=0,suggestedTargetTrimSamples=0;
    // The Scene copies this target independently of its optional source cache and room bank.
    struct TargetReference { int processing=0,brirLead=0; } targetReferenceSamples;
    int roomReferenceSamples=0;
    bool hasGainEstimate=false;
    double recommendedGainDb=0.0,appliedGainDb=0.0;
    double estimatedPeakGainDb=0.0; // Sampled response before applied gain; separate from loudness.
    std::vector<MimoConvolver::Path> upmix, binaural, outputs;
    std::shared_ptr<const OutputMatrixFilters> outputFilters;
    // Offline-only canonical ear transfer before Auto Gain. Not serialized:
    // older/exact archives regenerate before using the final EQ/gain cache.
    std::shared_ptr<const std::vector<MimoConvolver::Path>> rawGainTransfer;
    int archiveVersion = 0; // Loader provenance; legacy archives retain their enable policy.
    std::vector<OutputChannelConfig> outputBindings;
    std::array<std::vector<PostEqBiquad>,3> postEqFilters;
    std::shared_ptr<const SpatialBrirExportData> brirReview; // Immutable offline-only snapshot, never read by process().
    std::shared_ptr<const PreparedBrirSourceCache> preparedSource; // Offline-only; archives omit it.
    std::shared_ptr<const TrackedBrirFieldDesign> trackedField;
    std::shared_ptr<const TrackedStereoXtcDesign> trackedStereo;
    std::shared_ptr<const MeasuredYawDesign> measuredYaw;
    std::array<int,2> trackedEars{-1,-1};
    juce::String report,error;
    std::uint64_t routingRevision=0;
    explicit operator bool() const noexcept {return error.isEmpty()&&matrixInputs>0&&virtualChannels>0&&physicalOutputs>0;}
};
SpatialGraphDesign designSpatialGraph(const SpatialConfiguration&,const RoutingState&,
                                      const std::function<bool()>& cancelled={},bool recordingLatencyOnly=false,
                                      std::shared_ptr<const RmsFirBank> physicalXtc={},
                                      std::shared_ptr<const PreparedBrirSourceCache> sourceCache={});
// Shared install/archive admission. Never treats absent active data as Off.
bool validateMonoGraphAdmission(const SpatialGraphDesign&,juce::String& error);
// Internal preparation adapter for retained BRIR conditioning; never installed
// as the new native playback plan by itself.
SpatialGraphDesign designSpatialBasis(const SpatialConfiguration&,const RoutingState&,
                                      const std::function<bool()>& cancelled={},bool recordingLatencyOnly=false,
                                      bool estimateLegacyGain=true,
                                      std::shared_ptr<const PreparedBrirSourceCache> sourceCache={},bool sourcePreparationOnly=false,
                                      DecoderReferenceContext=DecoderReferenceContext::inactive);
SpatialGraphDesign designUnifiedSceneGraph(const SpatialConfiguration&,const RoutingState&,
                                      const std::function<bool()>&,std::shared_ptr<const RmsFirBank>,
                                      std::shared_ptr<const PreparedBrirSourceCache> sourceCache={});
bool canReuseSpatialRoom (const SpatialGraphDesign&, const SpatialConfiguration&, const RoutingState&);
// Rebind a canonical old raw archive without redesigning its stored filters.
bool migrateRawOutputRouting(SpatialGraphDesign&);
SpatialGraphDesign redesignSpatialPostEq (const SpatialGraphDesign&, const SpatialConfiguration&,
                                         const RoutingState&, const std::function<bool()>& cancelled = {});
class SpatialGraph final
{
public:
    bool prepare(SpatialGraphDesign,int blockSize,std::unique_ptr<MimoPluginHost>,juce::String& error);
    bool process(const juce::AudioBuffer<float>& inputs,int samples,const avr::Frame* external=nullptr) noexcept;
    bool enqueueScenePose(const ScenePoseEvent& event) noexcept {return sceneRuntime&&sceneRuntime->enqueue(event);}
    bool enqueuePhysicalListener(const ListenerRotation& r,std::shared_ptr<const RmsFirBank> cell) noexcept
    {return sceneRuntime&&sceneRuntime->enqueuePhysicalListener(r,std::move(cell));}
    bool enqueueListener(const ListenerRotation& r)noexcept{return sceneRuntime&&sceneRuntime->enqueueListener(r);}
    bool enqueueListenerPose(const ListenerPose& p)noexcept{return sceneRuntime&&sceneRuntime->enqueueListenerPose(p);}
    bool enqueueMeasuredYaw(double yaw,bool enabled=true)noexcept{return sceneRuntime&&sceneRuntime->enqueueMeasuredYaw(yaw,enabled);}
    TrackedBrirField::TrackingStats trackingStats()const noexcept{return sceneRuntime?sceneRuntime->trackingStats():TrackedBrirField::TrackingStats{};}
    juce::String trackingDetail()const{return sceneRuntime?sceneRuntime->trackingDetail():juce::String{};}
    // Process owner only, or while stopped. Do not query mutable worker totals from UI.
    MimoConvolver::ExecutionStats sceneExecutionStats() const noexcept{return sceneRuntime?sceneRuntime->executionStats():MimoConvolver::ExecutionStats{};}
    void reset();
    bool matchesOutputs(const std::vector<OutputChannelConfig>&) const noexcept;
    const juce::AudioBuffer<float>& output() const noexcept {return physical;}
    const juce::AudioBuffer<float>& upmixOutput() const noexcept {return virtualBus;}
    const juce::AudioBuffer<float>& originalInputs() const noexcept {return delayedInputs;}
    const SpatialGraphDesign& design() const noexcept {return description;}
    SpatialConfiguration playbackConfiguration() const
    { auto c=description.configuration;c.upmixBypassed=upmixBypassRequested.load();return c; }
    void setUpmixBypassed(bool bypassed) noexcept {upmixBypassRequested.store(bypassed);}
    int capacity() const noexcept {return blockCapacity;}
    int warmupSamples() const noexcept {return warmup;}
    int displayedLatencySamples() const noexcept {return latency+description.targetReferenceSamples.brirLead;}
    // The legacy speaker route also uses this getter to gate auxiliary playback.
    int latencySamples() const noexcept
    {return !description.sceneGraph&&rendererUsesXtc(description.configuration)?latency:displayedLatencySamples();}
    const std::array<int,2>& earOutputIndices() const noexcept {return earOutputs;}
    const std::array<SpatialStageDiagnostics,4>& stageDiagnostics() const noexcept {return stages;}
    int upmixLatencySamples() const noexcept {return inputBus.isPrepared()?inputBus.latencySamples():upmix.latencySamples()+(plugin?plugin->latencySamples():0);}
    bool hasFault() const noexcept {return fault;}
    MimoPluginHost* pluginHost() const noexcept {return inputBus.isPrepared()?inputBus.pluginHost():plugin.get();}
    std::shared_ptr<PreparedOutputMatrices> preparedOutputMatrices() const noexcept {return outputMatrices;}
    RuntimePeakSnapshot outputPeak() const noexcept {return peakMonitor.snapshot();}
    void resetOutputPeak() noexcept {peakMonitor.requestReset();}
private:
    SpatialGraphDesign description;
    std::unique_ptr<SceneRuntime> sceneRuntime;
    MimoConvolver upmix,binaural,outputMatrix;
    PreparedBusStage inputBus;
    std::unique_ptr<MimoPluginHost> plugin;
    std::shared_ptr<PreparedOutputMatrices> outputMatrices;
    std::vector<PluginInputRoute> pluginInputRoutes;
    juce::AudioBuffer<float> pluginInput,pluginOutput,virtualBus,earBus,physical;
    std::array<const float*,32> inputPointers{};
    std::array<SpatialEqCascade,32> postEq;
    bool directSpeakers = false;
    RuntimePeakMonitor peakMonitor;
    std::array<bool,32> monitoredOutputs{};
    std::array<int,2> earOutputs{{-1,-1}};
    std::array<SpatialStageDiagnostics,4> stages{};
    juce::AudioBuffer<float> auxiliaryDelay, delayedInputs;
    juce::AudioBuffer<float> upmixDryDelay;
    std::atomic<bool> upmixBypassRequested{false};
    float upmixDryMix=0;
    int upmixDryPosition=0;
    int auxiliaryPosition=0;
    int blockCapacity=0,warmup=0,latency=0;
    bool fault=false;
};
}
