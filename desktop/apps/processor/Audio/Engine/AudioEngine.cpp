#include "Persistence/UxLabProfile.h"
#include "AudioEngine.h"
#include "Spatialization/CausalTrackingHrtf.h"
#include "PlaybackOutputLevels.h"
#include "Audio/ProjectAudioDevices.h"
#include "Audio/VirtualAvr/OutputSafety.h"
#include "Audio/Spatial/FixedRmsCalibration.h"
#include "Xtc/XtcModeIds.h"
#include "Xtc/Processing/FdrpCentreDesign.h"

#include <algorithm>
#include <cmath>
#include <juce_cryptography/juce_cryptography.h>

namespace xtc
{
namespace
{
constexpr double requiredOutputSampleRateHz = 48000.0;

bool isRequiredOutputSampleRate (double sampleRate) noexcept
{
    return std::isfinite (sampleRate)
        && sampleRate == requiredOutputSampleRateHz;
}

float sanitiseRealtimeSample (float sample, int& nonFiniteCount) noexcept
{
    if (std::isfinite (sample))
        return sample;

    ++nonFiniteCount;
    return 0.0f;
}

float peakDbForBuffer (const juce::AudioBuffer<float>& buffer, int samples = -1) noexcept
{
    auto peak = 0.0f;
    for (int channel = 0; channel < buffer.getNumChannels(); ++channel)
    {
        const auto range = juce::FloatVectorOperations::findMinAndMax (buffer.getReadPointer (channel),
                                                                       samples < 0 ? buffer.getNumSamples() : samples);
        peak = juce::jmax (peak, std::abs (range.getStart()), std::abs (range.getEnd()));
    }

    return juce::Decibels::gainToDecibels (peak, -160.0f);
}

bool hasPreparedCapacity (const juce::AudioBuffer<float>& buffer,
                          int requiredChannels,
                          int requiredSamples) noexcept
{
    return requiredChannels >= 0
        && requiredSamples >= 0
        && buffer.getNumChannels() >= requiredChannels
        && buffer.getNumSamples() >= requiredSamples;
}

bool convolutionConfigsMatch (const InputConvolutionConfig& left,
                              const InputConvolutionConfig& right) noexcept
{
    return left.mode == right.mode
        && left.filePath == right.filePath
        && left.sourceChannelIndex == right.sourceChannelIndex;
}

bool peqConfigsMatch (const PeqBandConfig& left,
                      const PeqBandConfig& right) noexcept
{
    return left.enabled == right.enabled
        && left.type == right.type
        && left.frequencyHz == right.frequencyHz
        && left.gainDb == right.gainDb
        && left.q == right.q;
}

bool channelDspConfigsMatch (const ChannelDspConfig& left,
                             const ChannelDspConfig& right) noexcept
{
    if (left.gainDb != right.gainDb
        || left.delayMs != right.delayMs
        || left.peqBands.size() != right.peqBands.size()
        || left.trSlope.enabled != right.trSlope.enabled
        || left.trSlope.pivotFrequencyHz
               != right.trSlope.pivotFrequencyHz
        || left.trSlope.slopeDbPerOct != right.trSlope.slopeDbPerOct
        || left.trSlope.maxBoostDb != right.trSlope.maxBoostDb
        || left.trSlope.minCutDb != right.trSlope.minCutDb
        || left.trCompressor != right.trCompressor
        || left.trDeviceGainDb != right.trDeviceGainDb)
        return false;

    return std::equal (left.peqBands.begin(), left.peqBands.end(),
                       right.peqBands.begin(), peqConfigsMatch);
}

bool outputChannelConfigsMatch (const OutputChannelConfig& left,
                                const OutputChannelConfig& right) noexcept
{
    return left.source == right.source
        && sameRenderedEndpoint(left,right)
        && channelDspConfigsMatch (left.dsp, right.dsp)
        && convolutionConfigsMatch (left.convolution, right.convolution)
        && left.speakerCalibration==right.speakerCalibration && left.trCalibration==right.trCalibration;
}

bool nonOutputRuntimeConfigsMatch (const CompiledRoutingPlan& left,
                                   const CompiledRoutingPlan& right) noexcept
{
    if (left.activeInputCount != right.activeInputCount
        || left.inputPreampDb != right.inputPreampDb
        || left.inputTone != right.inputTone
        || left.inputChannels.size() != right.inputChannels.size())
        return false;

    return true;
}

int savedPhysicalInputChannelRequirement (const juce::XmlElement& state)
{
    const auto hasInputDevice = state.getStringAttribute ("audioInputDeviceName").isNotEmpty()
                             || state.getStringAttribute ("audioDeviceName").isNotEmpty();
    if (! hasInputDevice)
        return 0;

    if (state.hasAttribute ("audioDeviceInChans"))
    {
        juce::BigInteger channels;
        channels.parseString (state.getStringAttribute ("audioDeviceInChans"), 2);
        return channels.countNumberOfSetBits();
    }

    // Older SPARC states saved the input device name but were initialised with
    // zero requested inputs, so JUCE reopened the endpoint with no active input
    // channels. Binaural measurement uses the first two channels by default.
    return 2;
}
}

struct AudioEngine::RoutingFrontEndRuntime
{
    bool prepare (const CompiledRoutingPlan& plan,
                  double sampleRate,
                  int maximumBlockSize,
                  juce::String& error)
    {
        inputStage.prepare (sampleRate, maximumBlockSize,
                            plan.inputChannels.size());
        inputStage.setInputPreampDb (plan.inputPreampDb);
        // A fresh 32-channel JUCE input working view allocates a pointer table.
        // Keep two 16-lane views and a single preallocated 32-lane Scene bus.
        if (plan.activeInputCount == 16)
        {
            upper.prepare (sampleRate, maximumBlockSize, 16);
            upper.setInputPreampDb (plan.inputPreampDb);
            if (!upper.prepareTone (plan.inputTone, error)) return false;
        }
        return inputStage.prepareTone (plan.inputTone, error);
    }

    void reset()
    {
        inputStage.reset();
        upper.reset();
    }

    void render (const juce::AudioBuffer<float>& input,
                 juce::AudioBuffer<float>& bus, bool applyProgrammeTone)
    {
        inputStage.render (input, bus, applyProgrammeTone);
    }

    void renderUpper (juce::AudioBuffer<float>& input, juce::AudioBuffer<float>& bus,
                      int samples, bool applyTone)
    {
        juce::AudioBuffer<float> src(input.getArrayOfWritePointers()+16,16,samples);
        juce::AudioBuffer<float> dst(bus.getArrayOfWritePointers()+16,16,samples);
        dst.clear();
        upper.render(src,dst,applyTone);
    }
    void resetHistory() { inputStage.resetToneHistory(); upper.resetToneHistory(); }
    InputStageProcessor inputStage, upper;
};

bool AudioEngine::selectListeningMode(ListeningMode,const StereoPipeline::Beat::Bank& bank,bool tracking)
{
    // Bank certification runs before this short, control-thread publication.
    const juce::ScopedLock lock(deviceManager.getAudioCallbackLock());
    const bool fixed=bool(bank);
    if(fixed && !stereoPipeline->installMaster(bank))return false;
    if(!setNextGenStereo({StereoPipeline::Space::off,fixed}))return false;
    trackSeat.store(tracking);
    useStaticSeat.store(fixed);
    return true;
}

void AudioEngine::setNextGenDspSettings(NextGenDspSettings s) noexcept
{
    nextGenBits.store(s.bits());
}
NextGenDspSettings AudioEngine::getNextGenDspSettings() const noexcept
{
    const auto v=nextGenBits.load();
    return {bool(v&1),bool(v&2),bool(v&4),bool(v&8)};
}
NextGenSigma AudioEngine::getNextGenSigma() const noexcept
{
    const auto v=nextGenSigma.load();
    return {float((v>>8)&0xfffffff)*.001f,float(v>>36)*.001f,unsigned(v&255)};
}
void AudioEngine::receiveNextGenPose(const head_tracking::RobustPoseInput& input,double end) noexcept
{
    if(!getNextGenDspSettings().robustPoseTracker)return;
    if(!std::isfinite(end))return;
    if(end<=lastPoseTime||end-lastPoseTime>.65)poseTracker.reset();
    lastPoseTime=end;
    (void)poseTracker.process(input,end);
}
void AudioEngine::receiveListener(const spatial::ListenerPose& p) noexcept
{
    lastListener=p.rotation; // Serialized by the existing device callback lock.
    if(!getNextGenDspSettings().robustPoseTracker)return;
    const auto f=p.rotation.apply({1,0,0}), l=p.rotation.apply({0,1,0}), u=p.rotation.apply({0,0,1});
    head_tracking::RobustPoseInput input;
    input.cameraSeconds=juce::Time::getMillisecondCounterHiRes()*.001;
    input.camera={100*p.position[1],100*p.position[2],100*p.position[0],
        juce::radiansToDegrees(std::atan2(f[1],f[0])),
        juce::radiansToDegrees(std::atan2(f[2],std::hypot(f[0],f[1]))),
        juce::radiansToDegrees(std::atan2(l[2],u[2]))};
    receiveNextGenPose(input,input.cameraSeconds);
}
void AudioEngine::beginNextGenBlock(double now,bool measurement) noexcept
{
    using Snap=head_tracking::PoseUncertaintySnapshot;
    callbackSettings=measurement?NextGenDspSettings::bypass():getNextGenDspSettings();
    (void)poseTracker.poll(callbackPose);
    if(!callbackSettings.robustPoseTracker)callbackPose={};
    if(!callbackPose.sequence||!(now>=callbackPose.timeSeconds&&now-callbackPose.timeSeconds<=.075))
        callbackPose.flags|=Snap::stale|Snap::invalid;
    const auto pack=[](double v){return std::uint64_t(std::clamp(std::isfinite(v)?v*1000+.5:268435455.,0.,268435455.));};
    nextGenSigma.store((pack(callbackPose.sigmaRotationDegrees)<<36)
        |(pack(callbackPose.sigmaPositionMillimetres)<<8)|(callbackPose.flags&255u));
    const auto& p=callbackPose.pose;
    const auto rotation=(callbackPose.flags&Snap::invalid)?lastListener:
        spatial::ListenerRotation::fromDegrees(p.yawDegrees,p.pitchDegrees,p.rollDegrees);
    for(auto* graph:{spatialGraph.get(),previousSpatialGraph.get()})
        if(graph)graph->configureNextGen(callbackSettings.dualPathUpmixer,callbackSettings.fine32DynamicRenderer,
            graph->design().physicalXtc&&!trackSeat.load()?spatial::ListenerRotation{}:rotation,measurement);
}

// Only the control timer starts/collects jobs. A retired graph never receives
// a bank built for a replacement and the audio thread never owns a future.
void AudioEngine::serviceFine32()
{
    if(fineBuild.valid())
    {
        if(fineBuild.wait_for(std::chrono::seconds(0))!=std::future_status::ready)return;
        const auto bank=fineBuild.get();
        if(auto graph=fineTarget.lock())
        {
            const juce::ScopedLock lock(deviceManager.getAudioCallbackLock());
            graph->installFine32(bank);
        }
    }
    if(!getNextGenDspSettings().fine32DynamicRenderer||!juce::SystemStats::hasAVX2()||!juce::SystemStats::hasFMA3())return;
    auto graph=getSpatialGraph();
    if(!graph||graph==fineTarget.lock())return;
    const auto& design=graph->design();
    if(!design.trackedField||!design.trackedField->hrtf||design.physicalXtc||design.trackedField->physicalXtc)return;
    fineTarget=graph;
    auto build=[this,source=design.trackedField->hrtf]()
    {
        using Bank=spatial::Fine32PackedBank;
        try
        {
            spatial::CausalTrackingHrtf context;
            return Bank::create([&](double az,double el,Bank::Response& r)
            {
                if(cancelFine.load())return false;
                const auto q=source->query(az,el,context);
                if(!q||!std::isfinite(q.itdSamples)||std::abs(q.itdSamples)>80)return false;
                for(int e=0;e<2;++e)
                {
                    // Preserve fractional ITD in the body. Move integer delay
                    // out of the 512-centred response, keeping 64 pre-samples.
                    const int shift=int(std::round((e?.5:-.5)*q.itdSamples));
                    const int start=spatial::ContinuousHrtfField::centreSample-64+shift;
                    const auto& h=q.response.ears[e];
                    if(int(h.size())<start+Bank::taps)return false;
                    std::copy_n(h.data()+start,Bank::taps,r.h[e]);
                    r.delay[e]=float(62+shift);
                }
                return true;
            });
        }
        catch(...){return std::shared_ptr<const Bank>{};}
    };
    try { fineBuild=std::async(std::launch::async,std::move(build)); }
    catch(...) { /* No worker available. Keep the original renderer. */ }
}

AudioEngine::AudioEngine()
    : frontEndRuntime (
          std::make_unique<RoutingFrontEndRuntime>()),
      outputChainProcessor (formatManager)
{
    poseTracker.prepare();
    for(auto& gain:playbackOutputGains)gain.store(1.f);
    formatManager.registerBasicFormats();
    measurementSession.attachToExternalDeviceManager (deviceManager);
    measurementSession.processorPresetTransactionProvider = [this] { return isSystemPresetTransactionActive() || isSpatialModeTransitionActive(); };
    measurementSession.processorOutputTopologyProvider = [this] { return getOutputTopologyIdentifier(); };
    measurementSession.processorOutputSourceProvider = [this](int output) { return juce::isPositiveAndBelow(output,(int)routingState.outputChannels.size()) ? routingState.outputChannels[(size_t)output].source : OutputSourceSelect::off; };
    measurementSession.processorAppliedRevisionProvider = [this] { return getOutputPlantRevision(); };
    measurementSession.processorResponseCalibrationIdentityProvider=[this]{return getPhysicalResponseCalibrationIdentity();};
    measurementSession.processorMaximumOutputDelayMsProvider = [this] {
        double delay = 0.0; for (const auto& output : routingState.outputChannels) delay = std::max(delay, output.dsp.delayMs); return delay + getCommonOutputPresentationMs();
    };
}

struct AudioEngine::RmsJobState
{
    std::shared_ptr<spatial::SpatialGraph> graph;
    std::shared_ptr<spatial::PreparedOutputMatrices> matrices;
    std::shared_ptr<const spatial::RmsFirBank> xtc;
    std::vector<OutputChannelConfig> outputs;
    std::vector<std::shared_ptr<const spatial::RmsOutputFir>> firs, calibrationFirs;
    spatial::MimoRmsReference matrix;
    std::uint64_t revision=0;
    std::atomic<bool> cancelled{false},ready{false};
    spatial::FixedRmsResult result;
};

struct AudioEngine::SpatialGraphCalibration
{
    std::shared_ptr<spatial::SpatialGraph> source;
    std::shared_ptr<spatial::PreparedOutputMatrices> sourceMatrices;
    std::shared_ptr<RmsJobState> job;
    std::uint64_t routingRevision=0;
    std::atomic<bool> started{false}; // One worker only; a prepared/installed job remains immutable.
};

std::shared_ptr<AudioEngine::SpatialGraphCalibration> AudioEngine::captureSpatialGraphCalibration(
    const std::shared_ptr<spatial::SpatialGraph>& source,std::uint64_t revision,juce::String& error)
{
    auto snapshot=std::make_shared<SpatialGraphCalibration>();snapshot->job=std::make_shared<RmsJobState>();
    const juce::ScopedLock lock(deviceManager.getAudioCallbackLock());
    if(!source||source!=spatialGraph||!spatialEnabled.load()||revision!=routingPlanRevision.load()||source->hasFault()
        ||measurementSession.isMeasurementWorkflowBusy()||callbackSampleRate.load()!=48000)
    {error="Playback changed before headphone EQ calibration. Apply again.";return {};}
    const auto& d=source->design();
    if(!d.sceneGraph||!d.configuration.fixedRmsGain||d.configuration.spatialBypassed
        ||d.configuration.destination!=spatial::RenderDestination::headphones)
    {error="Continuous headphone EQ calibration requires the current headphone Scene.";return {};}
    if(spatialModePhase!=SpatialModePhase::idle||staticFilterTransitionActive||previousSpatialGraph
        ||outputMatrixRuntime.transitionActive()||outputChainProcessor.hasPendingRuntimeTransitions()
        ||spatialWarmup>0||spatialGraphMix<1.f||preparedRmsGainSamples>0||fixedRmsCurrent!=fixedRmsTarget
        ||!rmsInstalled||rmsGraph!=source.get()||!rmsJob||!rmsJob->ready.load(std::memory_order_acquire)
        ||rmsJob->graph!=source||rmsJob->revision!=outputPlantRevision.load()||rmsJob->result.error.isNotEmpty()
        ||rmsRoutingRevision!=outputPlantRevision.load())
    {error="A playback transition is still completing. Apply again shortly.";return {};}
    snapshot->sourceMatrices=outputMatrixRuntime.accepted(false);
    if(!snapshot->sourceMatrices||snapshot->sourceMatrices.get()!=rmsMatrices||snapshot->sourceMatrices!=rmsJob->matrices
        ||!spatial::sceneEndpointIdentity(d.configuration,*snapshot->sourceMatrices->filters(),d.physicalOutputs))
    {error="Headphone EQ calibration requires unchanged identity endpoint routing.";return {};}
    snapshot->source=source;snapshot->routingRevision=revision;
    auto& job=*snapshot->job;job.revision=outputPlantRevision.load();
    job.outputs=routingState.outputChannels;job.firs=outputChainProcessor.rmsCoefficients();job.calibrationFirs=outputChainProcessor.calibrationRmsCoefficients();
    if(const auto* matrix=outputChainProcessor.matrixCorrection())
    {job.matrix.artifact=matrix->artifact;job.matrix.inputs=matrix->inputs;job.matrix.outputs=matrix->outputs;}
    error.clear();return snapshot;
}

bool AudioEngine::prepareSpatialGraphCalibration(const std::shared_ptr<SpatialGraphCalibration>& snapshot,
    const std::shared_ptr<spatial::SpatialGraph>& candidate,juce::String& error,const std::function<bool()>& shouldPrepare)
{
    if(!snapshot||!snapshot->job||snapshot->started.exchange(true))
    {error="Headphone EQ calibration token has already been used.";return false;}
    if(!snapshot||!snapshot->source||!candidate||!candidate->design().sceneGraph
        ||candidate->design().configuration.spatialBypassed
        ||candidate->design().configuration.enabled!=snapshot->source->design().configuration.enabled
        ||candidate->design().physicalXtc!=snapshot->source->design().physicalXtc
        ||(shouldPrepare&&!shouldPrepare()))
    {error="Headphone EQ calibration was superseded.";return false;}
    RoutingState routing;routing.outputChannels=snapshot->job->outputs;
    if(!spatial::canReuseSpatialRoom(snapshot->source->design(),candidate->design().configuration,routing))
    {error="Continuous calibration accepts headphone EQ-only changes.";return false;}
    const auto matrices=candidate->preparedOutputMatrices();
    if(!matrices||!spatial::sceneEndpointIdentity(candidate->design().configuration,*matrices->filters(),candidate->design().physicalOutputs))
    {error="Headphone EQ calibration requires identity endpoint routing.";return false;}
    auto& job=*snapshot->job;job.graph=candidate;job.matrices=matrices;
    job.result=spatial::calculateFixedRms(candidate->design(),*matrices->filters(),nullptr,
        job.outputs,job.firs,job.cancelled,job.matrix.artifact?&job.matrix:nullptr,job.calibrationFirs);
    if(job.result.error.isNotEmpty()){error=job.result.error;return false;}
    if(shouldPrepare&&!shouldPrepare()){error="Headphone EQ calibration was superseded.";return false;}
    job.ready.store(true,std::memory_order_release);error.clear();return true;
}

bool AudioEngine::physicalSpeakerXtcInSignalPath() const noexcept
{
    const bool spatialAudible=spatialEnabled.load()||spatialEnableMix>0.f;
    if(spatialAudible&&spatialGraph&&spatialGraph->design().physicalXtc)return true;
    if(spatialAudible&&spatialGraphMix<1.f&&previousSpatialGraph&&previousSpatialGraph->design().physicalXtc)return true;
    return spatialAudible&&speakerModeSelected.load()&&(!spatialGraph||!spatialGraph->design().sceneGraph)
        &&staticStftProcessor->hasFilters()&&(!xtcBypassed.load()||!staticXtcBypassSettled.load());
}
AudioEngine::MatrixCorrectionStatus AudioEngine::matrixCorrectionStatus()
{
    const juce::ScopedLock lock(deviceManager.getAudioCallbackLock());MatrixCorrectionStatus result;
    result.warmup=outputChainProcessor.correctionWarmupSamples();
    result.physicalXtcConflict=physicalSpeakerXtcInSignalPath();
    if(const auto* matrix=outputChainProcessor.matrixCorrection())
    {result.active=true;result.fault=result.physicalXtcConflict||matrix->fault||matrix->processor.hasFault()||!matrix->matches(compiledRoutingPlan.outputChannels)
        ||matrix->maximumBlock<callbackMaximumBlockSize.load()||callbackSampleRate.load()!=48000;
        result.warmup=std::max(result.warmup,matrix->warmup);result.latency=matrix->alignmentSamples();result.hash=matrixCorrectionHash;}
    return result;
}
bool AudioEngine::installMatrixCorrection(std::unique_ptr<OutputMimoRuntime>& next,const juce::String& hash,
    std::uint64_t expectedRoutingRevision,juce::String& error)
{
    std::unique_ptr<OutputMimoRuntime> retired;
    juce::String nextHash=hash;
    {
        const juce::ScopedLock lock(deviceManager.getAudioCallbackLock());
        if(getRoutingRevision()!=expectedRoutingRevision||!isPlaybackOutputHoldSettled()
            ||measurementSession.isMeasurementWorkflowBusy())
        {error="Output settings changed or media has not finished fading out.";return false;}
        if(next&&(callbackSampleRate.load()!=48000||next->maximumBlock<callbackMaximumBlockSize.load()
            ||!next->matches(compiledRoutingPlan.outputChannels)||next->fault))
        {error="Prepared matrix does not match the current output device/layout.";return false;}
        if(next&&physicalSpeakerXtcInSignalPath())
        {error="Disable physical speaker XTC before using matrix correction. This XTC was not designed for the matrix-corrected acoustic plant.";return false;}
        retired=outputChainProcessor.exchangeMimo(next);std::swap(matrixCorrectionHash,nextHash);
        rmsInstalled=false;outputPlantRevision.fetch_add(1);inputCeilingReady.store(false);
    }
    // Retired convolution workers are joined here, with the callback unlocked.
    retired.reset();error.clear();sendChangeMessage();return true;
}

void AudioEngine::serviceFixedRmsCalibration()
{
    std::shared_ptr<spatial::SpatialGraph> graph;
    std::shared_ptr<spatial::PreparedOutputMatrices> matrices;
    std::shared_ptr<const spatial::RmsFirBank> xtc;
    std::uint64_t revision=0;
    {
        const juce::ScopedLock lock(deviceManager.getAudioCallbackLock());
        if(spatialModePhase!=SpatialModePhase::idle||staticFilterTransitionActive||outputMatrixRuntime.transitionActive()
            ||outputChainProcessor.hasPendingRuntimeTransitions()||spatialWarmup>0||spatialGraphMix<1.f)
        {
            fixedRmsPreparationPending=spatialGraph&&spatialGraph->design().configuration.fixedRmsGain&&!spatialGraph->design().configuration.spatialBypassed&&spatialEnabled.load();
            return;
        }
        graph=spatialGraph;matrices=outputMatrixRuntime.accepted(false);revision=outputPlantRevision.load();
        if(graph&&!graph->design().sceneGraph&&isSpeakerModeActive()&&!xtcBypassed.load()&&staticStftProcessor->hasFilters())xtc=staticStftProcessor->rmsReferenceCoefficients();
    }
    if(!graph||!graph->design().configuration.fixedRmsGain||graph->design().configuration.spatialBypassed||!spatialEnabled.load()||!matrices)
    {fixedRmsPreparationPending=false;inputCeilingReady.store(false);inputCeilingDb.store(12.0);if(rmsJob)rmsJob->cancelled.store(true);rmsJob.reset();fixedRmsStatus="Fixed RMS: inactive (legacy / bypass)";return;}
    const bool same=rmsJob&&rmsJob->graph==graph&&rmsJob->matrices==matrices&&rmsJob->xtc==xtc&&rmsJob->revision==revision;
    if(!same)
    {
        fixedRmsPreparationPending=true;
        inputCeilingReady.store(false); // Previous configuration is no longer a current estimate.
        if(rmsJob)rmsJob->cancelled.store(true);
        auto next=std::make_shared<RmsJobState>();next->graph=graph;next->matrices=matrices;next->xtc=xtc;next->revision=revision;
        {
            const juce::ScopedLock lock(deviceManager.getAudioCallbackLock());
            if(revision!=outputPlantRevision.load()||graph!=spatialGraph)return;
            next->outputs=routingState.outputChannels;next->firs=outputChainProcessor.rmsCoefficients();next->calibrationFirs=outputChainProcessor.calibrationRmsCoefficients();rmsInstalled=false;
            if(const auto* matrix=outputChainProcessor.matrixCorrection())
            {next->matrix.artifact=matrix->artifact;next->matrix.inputs=matrix->inputs;next->matrix.outputs=matrix->outputs;}
        }
        rmsJob=next;fixedRmsStatus="Fixed makeup: preparing changed filters; all programme outputs wait";
        rmsPool.addJob([next]{next->result=spatial::calculateFixedRms(next->graph->design(),*next->matrices->filters(),next->xtc.get(),next->outputs,next->firs,next->cancelled,next->matrix.artifact?&next->matrix:nullptr,next->calibrationFirs);next->ready.store(true,std::memory_order_release);});
        return;
    }
    if(!rmsJob->ready.load(std::memory_order_acquire)){fixedRmsPreparationPending=true;return;}
    fixedRmsPreparationPending=false;
    if(rmsJob->result.error.isNotEmpty()){inputCeilingReady.store(false);fixedRmsStatus="Fixed RMS / input ceiling unavailable: "+rmsJob->result.error;return;}
    {
        const juce::ScopedLock lock(deviceManager.getAudioCallbackLock());
        if(revision!=outputPlantRevision.load()||graph!=spatialGraph||matrices!=outputMatrixRuntime.accepted(false))return;
        if(!rmsInstalled||rmsGraph!=graph.get()||rmsMatrices!=matrices.get()||rmsRoutingRevision!=revision)preparedRmsGainSamples=0;
        rmsGraph=graph.get();rmsMatrices=matrices.get();rmsXtc=xtc.get();rmsRoutingRevision=revision;
        rmsTransitionMatrices=nullptr;
        fixedRmsTarget=juce::Decibels::decibelsToGain((float)rmsJob->result.gainDb);rmsInstalled=true;
        inputCeilingDb.store(rmsJob->result.inputCeilingDb);recommendedInputDb.store(rmsJob->result.recommendedInputDb);inputCeilingReady.store(true);
        // Calibration restores reference RMS; its coherent sinusoidal bound is
        // diagnostic, not an input-volume policy. Preserve the user's gain.
        // Real programme peaks are observed before the existing output guard.
    }
    fixedRmsStatus="Fixed makeup: "+juce::String(rmsJob->result.gainDb,2)+" dB (common gain including TR; TR excluded from reference estimate)"
        +(rmsJob->result.limited?" | gain limit reached":"");
}

AudioEngine::~AudioEngine()
{
    cancelFine.store(true);
    if(fineBuild.valid())fineBuild.wait();
    if(rmsJob)rmsJob->cancelled.store(true);
    rmsPool.removeAllJobs(true,5000);
    stopTimer();
    deviceRecovery.stop();
    cancelPendingUpdate();
    measurementSession.cancelMeasurementCapture();
    loopbackCapture.stop();
    virtualAvrInput.stop();
    for (const auto& sink : auxOutputSinks)
        if (sink != nullptr)
            sink->setEnabled (false);

    deviceManager.removeAudioCallback (this);
}

bool AudioEngine::initialise (juce::String& error,
                              const juce::String& savedDeviceStateXml,
                              const std::vector<juce::String>& savedAuxOutputDeviceStateXmls,
                              int auxOutputDeviceCountToRestore)
{
    if (ux_lab::isReviewMode()) {error=ux_lab::disconnectedReason();return false;}
    auto initialiseWithWindowsAudioFallback = [&]() -> juce::String
    {
        auto initialiseError = deviceManager.initialise (0, 256, nullptr, true, {}, nullptr);

        if (initialiseError.isNotEmpty())
            return initialiseError;

        auto& deviceTypes = deviceManager.getAvailableDeviceTypes();

        for (auto* deviceType : deviceTypes)
        {
            if (deviceType == nullptr)
                continue;

            deviceType->scanForDevices();

            if (deviceType->getTypeName().containsIgnoreCase ("Windows Audio"))
                deviceManager.setCurrentAudioDeviceType (deviceType->getTypeName(), true);
        }

        return {};
    };

    juce::String initialiseError;
    bool explicitlyDisconnected=false;

    if (savedDeviceStateXml.isNotEmpty())
    {
        if (auto savedState = juce::parseXML (savedDeviceStateXml))
        {
            explicitlyDisconnected=savedState->getStringAttribute("audioInputDeviceName").isEmpty()
                &&savedState->getStringAttribute("audioOutputDeviceName",savedState->getStringAttribute("audioDeviceName")).isEmpty();
            // ASIO buffer size is shared with the driver's control panel. Do
            // not overwrite a newer external choice with last session's size.
            // Zero asks JUCE to use the current driver-preferred buffer.
            if(savedState->getStringAttribute("deviceType").equalsIgnoreCase("ASIO"))
                savedState->setAttribute("audioDeviceBufferSize",0);
            initialiseError = deviceManager.initialise (savedPhysicalInputChannelRequirement (*savedState),
                                                        explicitlyDisconnected?0:256,
                                                        savedState.get(),
                                                        false,
                                                        {},
                                                        nullptr);
        }
        else
            initialiseError = "Saved audio device state could not be parsed.";
    }

    if (savedDeviceStateXml.isEmpty())
        initialiseError = initialiseWithWindowsAudioFallback();

    // Initial callback registration and auxiliary restoration are one setup
    // transaction. Starting recovery earlier makes deviceStarting() gate the
    // topology preparation below, leaving stale runtime/buffer dimensions when
    // the UI immediately restores its routing and loopback input.
    const auto restoreAuxiliaryDevices = [&]
    {
        // Retain auxiliary intent even when the primary cannot open yet.
        // Otherwise later recovery could accept and save a truncated route.
        const auto auxCountToRestore = juce::jmax (auxOutputDeviceCountToRestore,
                                              (int) savedAuxOutputDeviceStateXmls.size());
        for (int index = 0; index < auxCountToRestore; ++index)
        {
            const auto savedAuxState = juce::isPositiveAndBelow (index, (int) savedAuxOutputDeviceStateXmls.size())
                ? savedAuxOutputDeviceStateXmls[(size_t) index]
                : juce::String();

            addAuxOutputDevice (savedAuxState, savedAuxState.isNotEmpty());
        }
    };

    const auto startRecovery = [this]
    {
        deviceRecovery.start();
        confirmedPrimaryOutputChannels.store (deviceRecovery.getRequestedOutputChannelCount());
        startTimer (500);
    };

    if (initialiseError.isNotEmpty())
    {
        error = initialiseError;
        deviceManager.addAudioCallback (this);
        startRecovery();
        restoreAuxiliaryDevices();
        return false;
    }

    if(explicitlyDisconnected)
    {
        juce::AudioDeviceManager::AudioDeviceSetup empty;
        empty.sampleRate=48000.0;empty.bufferSize=128;
        empty.useDefaultInputChannels=empty.useDefaultOutputChannels=false;
        error=deviceManager.setAudioDeviceSetup(empty,true);
        deviceManager.addAudioCallback(this);startRecovery();restoreAuxiliaryDevices();
        return error.isEmpty();
    }
    if (! applyRequiredOutputSampleRate (error))
    {
        // Keep lifecycle notifications connected while the rate guard mutes
        // this device, so a later supported selection recovers without restart.
        deviceManager.addAudioCallback (this);
        startRecovery();
        restoreAuxiliaryDevices();
        return false;
    }

    confirmedPrimaryOutputChannels.store (getActiveChannelCount (false));
    ensureRoutingStateMatchesCurrentDevice();
    deviceManager.addAudioCallback (this);

    restoreAuxiliaryDevices();

    startRecovery();
    return true;
}


bool AudioEngine::requestDeviceRecovery()
{
    if (measurementSession.isMeasurementWorkflowBusy()) return false;
    manualRecoveryPending = true;
    startTimer (1);
    return true;
}

juce::String AudioEngine::getDeviceRecoveryStatus() const
{
    juce::String text = "Primary: " + deviceRecovery.getStatus();
    for (size_t i = 0; i < auxOutputSinks.size(); ++i)
        if (auxOutputSinks[i] != nullptr)
            text << "\nOutput " << (int) i + 2 << ": " << auxOutputSinks[i]->getDeviceRecoveryStatus();
    if (isUsingWasapiInput())
    {
        const auto diagnostics = loopbackCapture.getDiagnostics();
        text << "\nLoopback: " << (diagnostics.running ? "Connected" : "Waiting / retrying");
        if (diagnostics.lastError.isNotEmpty()) text << " (" << diagnostics.lastError << ")";
    }
    return text;
}

bool AudioEngine::isRoutingRestoreReady() noexcept
{
    if (! deviceRecovery.isAudioAllowed()
        || ! audioDeviceRunning.load (std::memory_order_acquire)
        || ! requiredOutputSampleRateActive.load (std::memory_order_acquire)
        || (getRoutingRestoreGeneration() & 1u) != 0u)
        return false;
    for (const auto& sink : auxOutputSinks)
        if (sink != nullptr && sink->isEnabled() && sink->hasDeviceRecoveryTarget()
            && ! sink->isDeviceRecoveryReady())
            return false;
    // The capture producer publishes its channel count after opening the format.
    // Do not truncate a saved multichannel source using the temporary stereo default.
    if (isUsingWasapiInput() && loopbackCapture.getCapturedChannelCount() <= 0)
        return false;
    const juce::ScopedLock lock (deviceManager.getAudioCallbackLock());
    return fadingFrontEndRuntime == nullptr
        && ! outputChainProcessor.hasPendingRuntimeTransitions();
}

void AudioEngine::audioDeviceError (const juce::String&)
{
    deviceRecovery.deviceError();
}

void AudioEngine::timerCallback()
{
    serviceFine32();
    serviceFixedRmsCalibration();
    reclaimSpatialTransition();
    {
        const juce::ScopedLock lock(deviceManager.getAudioCallbackLock());
        startTimer(spatialModePhase == SpatialModePhase::idle ? 500 : 10);
    }
    const auto now = juce::Time::getMillisecondCounterHiRes();
    const auto mayReopen = ! measurementSession.isMeasurementWorkflowBusy();
    const auto manual = manualRecoveryPending && mayReopen;
    manualRecoveryPending = false;
    auto changed = deviceRecovery.service (now, mayReopen, manual);
    bool unavailable = ! deviceRecovery.isAudioAllowed();
    if (changed)
        confirmedPrimaryOutputChannels.store (getActiveChannelCount (false), std::memory_order_release);
    for (const auto& sink : auxOutputSinks)
    {
        if (sink == nullptr || ! sink->isEnabled()) continue;
        changed = sink->serviceDeviceRecovery (now, mayReopen && deviceRecovery.isAudioAllowed(), manual) || changed;
        unavailable = unavailable || (sink->hasDeviceRecoveryTarget() && ! sink->isDeviceRecoveryReady());
    }
    if (unavailable && measurementSession.isMeasurementCaptureActive())
        measurementSession.failMeasurementForDeviceLoss();
    if (changed)
    {
        handleOutputDeviceConfigurationChanged();
        sendChangeMessage();
    }
    refreshOutputTransport();
    if (getInputSourceMode()==ProcessorInputSourceMode::filePlayer && mayReopen
        && player.channels()>0 && deviceRecovery.isAudioAllowed())
        ensureRoutingStateMatchesCurrentDevice();
    if (! isUsingWasapiInput())
    {
        nextLoopbackRecoveryMs = 0.0;
        loopbackRecoveryAttempts = 0;
        return;
    }
    if (! mayReopen || ! deviceRecovery.isAudioAllowed()) return;
    const auto loopback = loopbackCapture.getDiagnostics();
    if (loopback.running && ! manual)
    {
        // The producer publishes its format after start(). Reconcile capacity
        // here even when Mix is hidden; UI visibility must not truncate input.
        if(loopback.sourceChannels>0&&(int)getRoutingState().inputChannels.size()!=loopback.sourceChannels)
        {ensureRoutingStateMatchesCurrentDevice();sendChangeMessage();}
        nextLoopbackRecoveryMs = 0.0; loopbackRecoveryAttempts = 0;
        return;
    }
    if (manual || (nextLoopbackRecoveryMs > 0.0 && now >= nextLoopbackRecoveryMs))
    {
        // This routine joins before taking the primary callback lock.
        restartLoopbackCaptureForCurrentDevice();
        ++loopbackRecoveryAttempts;
        nextLoopbackRecoveryMs = now + juce::jmin (10000.0, 1000.0 * std::pow (2.0, juce::jmin (loopbackRecoveryAttempts, 4)));
        sendChangeMessage();
    }
    else if (nextLoopbackRecoveryMs == 0.0)
        nextLoopbackRecoveryMs = now + 1000.0;
}

juce::AudioDeviceManager& AudioEngine::getDeviceManager() noexcept
{
    return deviceManager;
}

juce::AudioDeviceManager& AudioEngine::getAuxOutputDeviceManager (int index) noexcept
{
    jassert (juce::isPositiveAndBelow (index, (int) auxOutputSinks.size()));
    return auxOutputSinks[(size_t) juce::jlimit (0, juce::jmax (0, (int) auxOutputSinks.size() - 1), index)]->getDeviceManager();
}

juce::AudioFormatManager& AudioEngine::getFormatManager() noexcept
{
    return formatManager;
}

MeasurementAudioEngine& AudioEngine::getMeasurementSession() noexcept
{
    return measurementSession;
}

std::vector<LoopbackCaptureDevice> AudioEngine::getAvailableSystemLoopbackDevices()
{
    return WasapiLoopbackCapture::enumerateDevices();
}

std::vector<LoopbackCaptureDevice> AudioEngine::getAvailablePhysicalCaptureDevices()
{return WasapiLoopbackCapture::enumerateDevices(WasapiSourceKind::physicalCapture);}
juce::String AudioEngine::getPhysicalCaptureDeviceId() const {return physicalCaptureDeviceId;}
void AudioEngine::restoreInputDeviceSelections(juce::String loopback,juce::String capture)
{
    const juce::ScopedLock lock(deviceManager.getAudioCallbackLock());
    using std::swap;swap(loopbackCaptureDeviceId,loopback);swap(physicalCaptureDeviceId,capture);
}

void AudioEngine::setInputSourceMode (ProcessorInputSourceMode mode, const juce::String& loopbackDeviceId,bool authorizeAvr)
{
    if (measurementSession.isMeasurementWorkflowBusy()) return;
    if(getInputSourceMode()==mode
        &&(mode!=ProcessorInputSourceMode::wasapiSystemLoopback||getLoopbackDeviceId()==loopbackDeviceId)
        &&(mode!=ProcessorInputSourceMode::wasapiPhysicalInput||getPhysicalCaptureDeviceId()==loopbackDeviceId))return;
    if (getInputSourceMode()==ProcessorInputSourceMode::filePlayer) player.stop();
    auto nextPhysicalDeviceId=mode==ProcessorInputSourceMode::wasapiPhysicalInput?loopbackDeviceId:getPhysicalCaptureDeviceId();
    auto nextLoopbackDeviceId = mode==ProcessorInputSourceMode::wasapiSystemLoopback?loopbackDeviceId:getLoopbackDeviceId();
    {
        const juce::ScopedLock lock (deviceManager.getAudioCallbackLock());
        inputPeaks.clear();
        if (getInputSourceMode()==ProcessorInputSourceMode::filePlayer) player.discardTail();
        inputSourceMode.store ((int) mode, std::memory_order_release);
        using std::swap;
        swap (loopbackCaptureDeviceId, nextLoopbackDeviceId);
        swap (physicalCaptureDeviceId,nextPhysicalDeviceId);
    }

    restartLoopbackCaptureForCurrentDevice(authorizeAvr&&mode==ProcessorInputSourceMode::virtualAvr);
    ensureRoutingStateMatchesCurrentDevice();
    sendChangeMessage();
}

void AudioEngine::setLoopbackTargetLatencyMs (double latencyMs)
{
    loopbackTargetLatencyMs.store (juce::jlimit (5.0, 40.0, latencyMs), std::memory_order_release);

    if (isUsingWasapiInput())
        restartLoopbackCaptureForCurrentDevice();

    sendChangeMessage();
}

ProcessorInputSourceMode AudioEngine::getInputSourceMode() const noexcept
{
    return (ProcessorInputSourceMode) inputSourceMode.load (std::memory_order_acquire);
}

juce::String AudioEngine::getLoopbackDeviceId() const
{
    return loopbackCaptureDeviceId;
}

LoopbackCaptureDiagnostics AudioEngine::getLoopbackCaptureDiagnostics() const
{
    return loopbackCapture.getDiagnostics();
}

std::shared_ptr<AudioEngine::PreparedStaticFilterInstall>
AudioEngine::prepareStaticFilterInstall (const DesignedFilterSet& filters) const
{
    if (! filters.isValid()||!isFdrpCentrePlaybackSupported(filters))
        return {};

    auto geometryRevision = std::uint64_t {};
    auto sampleRate = 48000.0;
    auto maximumBlockSize = 512;
    for (;;)
    {
        geometryRevision = xtcProcessorGeometryRevision.load (
            std::memory_order_acquire);
        if ((geometryRevision & 1u) != 0u)
            continue;
        sampleRate = callbackSampleRate.load (std::memory_order_acquire);
        maximumBlockSize = callbackMaximumBlockSize.load (
            std::memory_order_acquire);
        if (geometryRevision == xtcProcessorGeometryRevision.load (
                                    std::memory_order_acquire))
            break;
    }

    auto prepared = std::make_shared<PreparedStaticFilterInstall>();
    prepared->processor = std::make_unique<StaticStftProcessor>();
    prepared->processor->loadFilters (filters);
    prepared->useRmsReference(prepared->processor->rmsCoefficients());
    prepared->processor->setBypassed (
        xtcBypassed.load (std::memory_order_acquire));
    prepared->processor->prepare (sampleRate, maximumBlockSize);
    prepared->geometryRevision = geometryRevision;
    prepared->hasRecommendedXtcInputGain =
        filters.hasRecommendedXtcInputGain
        && std::isfinite (filters.recommendedXtcInputGainDb);
    prepared->recommendedXtcInputGainDb =
        prepared->hasRecommendedXtcInputGain
            ? (float) filters.recommendedXtcInputGainDb
            : 0.0f;
    return prepared->isValid() ? std::move (prepared) : nullptr;
}

std::shared_ptr<const spatial::RmsFirBank> AudioEngine::getRendererXtcCoefficients()
{
    const juce::ScopedLock lock(deviceManager.getAudioCallbackLock());
    return staticStftProcessor?staticStftProcessor->rmsCoefficients():nullptr;
}
bool AudioEngine::enqueueScenePose(const spatial::ScenePoseEvent& event)
{
    // A single metadata producer is serialized with lifecycle/reset. The audio
    // callback reads a bounded event queue, never takes a new lock here.
    const juce::ScopedLock lock(deviceManager.getAudioCallbackLock());
    return spatialGraph&&spatialGraph->enqueueScenePose(event);
}
bool AudioEngine::enqueueSceneListener(const spatial::ListenerRotation& rotation)
{
    if(!rotation.valid())return false;
    const juce::ScopedLock lock(deviceManager.getAudioCallbackLock());
    receiveListener({rotation});
    const auto listener=spatialGraph&&spatialGraph->design().physicalXtc&&!trackSeat.load()
        ?spatial::ListenerRotation{}:rotation;
    const bool accepted=spatialGraph&&spatialGraph->enqueueListener(listener);
    if(previousSpatialGraph)previousSpatialGraph->enqueueListener(rotation);
    return accepted;
}
bool AudioEngine::enqueueScenePhysicalListener(const std::shared_ptr<spatial::SpatialGraph>& graph,
    const spatial::ListenerRotation& rotation,std::shared_ptr<const spatial::RmsFirBank> cell)
{
    if(!graph||!rotation.valid())return false;
    const juce::ScopedLock lock(deviceManager.getAudioCallbackLock());
    if(graph!=spatialGraph||!graph->design().trackedField||!graph->design().physicalXtc)return false;
    receiveListener({rotation});
    if(!trackSeat.load())return graph->enqueueListener({});
    if(!cell)return graph->enqueueListener(rotation);
    if(!staticStftProcessor||graph->design().physicalXtc!=staticStftProcessor->rmsCoefficients())return false;
    return graph->enqueuePhysicalListener(rotation,std::move(cell));
}
bool AudioEngine::enqueueSceneListenerPose(const spatial::ListenerPose& pose)
{
    if(!pose.valid())return false;
    const juce::ScopedLock lock(deviceManager.getAudioCallbackLock());
    receiveListener(pose);
    const auto listener=spatialGraph&&spatialGraph->design().physicalXtc&&!trackSeat.load()
        ?spatial::ListenerPose{}:pose;
    const bool accepted=spatialGraph&&spatialGraph->enqueueListenerPose(listener);
    if(previousSpatialGraph)previousSpatialGraph->enqueueListenerPose(pose);
    return accepted;
}
juce::String AudioEngine::getSceneTrackingStatus()
{
    const auto graph=getSpatialGraph();if(!graph)return {};
    if(graph->design().configuration.spatialBypassed)return "Spatial bypass: named PCM -> output RC; headphone FL/FR only, with independently enabled headphone EQ. BRIR/XTC/makeup off.";
    if(graph->design().measuredYaw)
    {
        const auto& c=graph->design().configuration;
        return juce::String::fromUTF8("실측 회전 · ")+juce::String((int)c.measuredYawPoses.size())
            +juce::String::fromUTF8("개 자세 중 가까운 각도로 전환")
            +(spatial::isVirtualXtc(c)?juce::String::fromUTF8(" · 가상 XTC 포함"):juce::String{});
    }
    if(graph->design().trackedStereo)
    {
        const auto s=graph->trackingStats();
        return "Pose-adaptive Stereo XTC: current BRIR + current XTC, atomic H*C | lateral/fore-aft +/-15 cm (camera scale estimated) | requests "+juce::String((juce::int64)s.requested)
            +"; prepared "+juce::String((juce::int64)s.prepared)+"; applied "+juce::String((juce::int64)s.applied)+"; rejected "+juce::String((juce::int64)s.rejected)+"; worker failures "+juce::String((juce::int64)s.failures)
            +" | effective acoustic size "+juce::String(graph->design().trackedStereo->effectiveEarSpacingCm,2)+" cm (BRIR-donor estimate/manual prior, not anatomy) | "+graph->trackingDetail();
    }
    if(graph->design().configuration.stereoListening)return "Downmix OFF: named FL/FR PCM or decoded BED only; other BED channels and dynamic objects are excluded. No identified FL/FR means silence.";
    if(!graph->design().trackedField)return {};
    const auto s=graph->trackingStats();
    const auto& field=*graph->design().trackedField;
    juce::String decoder;
    if(field.measuredDirect)decoder=juce::String((int)field.measuredDirect->anchorCount())+" measured directions / "+juce::String(field.decoderSupport())+" samples";
    else if(field.hrtf)
    {
        decoder=juce::String((int)field.hrtf->directions())+" HRTF directions";
        if(field.hrtf->isLearned())decoder+=" | imported model, "+juce::String(field.hrtf->gridDegrees())+"-degree grid / "+juce::String(field.hrtf->support())+" samples";
    }
    return "Modelled BRIR: "+decoder+" / 24 emission + 8 late ports | pose requests "+juce::String((juce::int64)s.requested)
        +"; prepared "+juce::String((juce::int64)s.prepared)+"; applied "+juce::String((juce::int64)s.applied)
        +"; rejected "+juce::String((juce::int64)s.rejected)+"; worker failures "+juce::String((juce::int64)s.failures);
}

bool AudioEngine::installPreparedStaticFilters (
    std::shared_ptr<PreparedStaticFilterInstall> prepared,
    bool startBypassed)
{
    if (prepared == nullptr || ! prepared->isValid())
        return false;

    std::unique_ptr<StaticStftProcessor> previousProcessor;
    std::unique_ptr<StaticStftProcessor> retiredTransitionProcessor;
    {
        const juce::ScopedLock lock (deviceManager.getAudioCallbackLock());
        if (! installPreparedStaticFiltersLocked (
                *prepared,
                startBypassed,
                previousProcessor,
                retiredTransitionProcessor))
            return false;
    }
    // Partition/scratch destruction can be large; keep it outside the callback
    // lock just like preparation.
    previousProcessor.reset();
    retiredTransitionProcessor.reset();
    sendChangeMessage();
    return true;
}

bool AudioEngine::installPreparedStaticFiltersLocked (
    PreparedStaticFilterInstall& prepared,
    bool startBypassed,
    std::unique_ptr<StaticStftProcessor>& previousProcessor,
    std::unique_ptr<StaticStftProcessor>& retiredTransitionProcessor)
{
    if (spatialModePhase != SpatialModePhase::idle && spatialModePhase != SpatialModePhase::publishing)
        return false;
    if (prepared.geometryRevision
            != xtcProcessorGeometryRevision.load (
                std::memory_order_acquire))
        return false;

    // Restore the genuinely audible origin before copying any delay history.
    // A regular install may supersede a warming head-tracking transition whose
    // target processor has not yet become audible.
    retiredTransitionProcessor = cancelStaticFilterTransitionLocked (true);
    recommendedXtcInputGainDb.store (
        prepared.recommendedXtcInputGainDb,
        std::memory_order_release);
    hasRecommendedXtcInputGain.store (
        prepared.hasRecommendedXtcInputGain,
        std::memory_order_release);
    const auto effectiveStartBypassed =
        xtc_mode::shouldStartStaticInstallBypassed (
            startBypassed);
    xtcBypassed.store (effectiveStartBypassed, std::memory_order_release);
    staticXtcBypassSettled.store (false, std::memory_order_release);
    const bool speakerActive = isSpeakerModeActive()&&!(spatialGraph&&spatialGraph->design().sceneGraph);
    const auto canAdoptStaticBypassHistory =
        speakerActive && staticStftProcessor != nullptr && staticStftProcessor->hasFilters();
    if (canAdoptStaticBypassHistory)
        prepared.processor->adoptBypassDelayHistoryFrom (
            *staticStftProcessor);

    if (!speakerActive)
    {
        prepared.processor->configureBypassForStagedInstall (true);
        staticXtcBypassSettled.store (true);
    }
    else if (! effectiveStartBypassed && ! canAdoptStaticBypassHistory)
    {
        // Cross-mode installs have no current static delay history. Stay on
        // direct bypass while the new partitioned path warms up rather than
        // copying stale samples from a previously inactive processor.
        prepared.processor->configureBypassForStagedInstall (true);
        prepared.processor->setBypassed (false);
    }
    else
    {
        prepared.processor->configureBypassForStagedInstall (
            effectiveStartBypassed);
    }
    previousProcessor = std::move (staticStftProcessor);
    staticStftProcessor = std::move (prepared.processor);
    return true;
}

AudioEngine::ActiveStaticFilterInstallResult
AudioEngine::installPreparedStaticFiltersWithActiveCrossfade (
    const std::shared_ptr<PreparedStaticFilterInstall>& prepared,
    bool startBypassed,
    std::uint64_t& transitionId)
{
    transitionId = 0;
    if (prepared == nullptr || ! prepared->isValid())
        return ActiveStaticFilterInstallResult::invalidPreparedState;

    std::unique_ptr<StaticStftProcessor> reclaimedTransitionProcessor;
    std::unique_ptr<StaticStftProcessor> previousProcessor;
    std::unique_ptr<StaticStftProcessor> retiredTransitionProcessor;
    auto shouldUseGenericInstall = false;
    auto genericInstallStartBypassed = startBypassed;
    {
        const juce::ScopedLock lock (deviceManager.getAudioCallbackLock());
        if (spatialModePhase != SpatialModePhase::idle)
            return ActiveStaticFilterInstallResult::transitionBusy;
        const auto callbackCannotAdvanceTransition =
            ! audioDeviceRunning.load (std::memory_order_acquire) || !isSpeakerModeActive()
            ||(spatialGraph&&spatialGraph->design().sceneGraph);
        const auto directOutputOverrideNow =
            isSpeakerOutputSuppressed()
            || isSystemPresetMuteSettled();
        if (callbackCannotAdvanceTransition || directOutputOverrideNow)
        {
            // Evaluate the lifecycle boundary under the same lock used for
            // publication. This closes stop/restart and direct-override races
            // before any callback-owned transition can become visible.
            shouldUseGenericInstall = true;
            genericInstallStartBypassed = startBypassed
                                       || directOutputOverrideNow;
        }
        else if (prepared->geometryRevision
                != xtcProcessorGeometryRevision.load (
                    std::memory_order_acquire))
            return ActiveStaticFilterInstallResult::geometryChanged;
        else if (staticFilterTransitionActive)
            return ActiveStaticFilterInstallResult::transitionBusy;
        else if (staticStftProcessor == nullptr
                 || ! staticStftProcessor->hasFilters())
        {
            shouldUseGenericInstall = true;
            genericInstallStartBypassed = startBypassed
                || xtcBypassed.load (std::memory_order_acquire);
        }
        else
        {
            const auto bypassRequestedNow =
                xtcBypassed.load (std::memory_order_acquire);
            if (bypassRequestedNow)
            {
                if (! staticXtcBypassSettled.load (
                        std::memory_order_acquire))
                    return ActiveStaticFilterInstallResult::transitionBusy;

                shouldUseGenericInstall = true;
                genericInstallStartBypassed = true;
            }

            if (! shouldUseGenericInstall
                && startBypassed)
            {
                // Replacing an audible FIR with a processor configured for
                // direct bypass would skip the active-to-direct fade. The
                // caller must request bypass and retry only after the callback
                // confirms the clean boundary.
                return ActiveStaticFilterInstallResult::cleanBypassRequired;
            }

            if (! shouldUseGenericInstall)
            {
                if (staticStftProcessor->getTotalLatencySamples()
                    != prepared->processor->getTotalLatencySamples())
                    return ActiveStaticFilterInstallResult::latencyMismatch;

                staticFilterTransitionOriginRecommendedXtcInputGainDb =
                    recommendedXtcInputGainDb.load (std::memory_order_acquire);
                staticFilterTransitionOriginHasRecommendedXtcInputGain =
                    hasRecommendedXtcInputGain.load (std::memory_order_acquire);
                staticFilterTransitionTargetRecommendedXtcInputGainDb =
                    prepared->recommendedXtcInputGainDb;
                staticFilterTransitionTargetHasRecommendedXtcInputGain =
                    prepared->hasRecommendedXtcInputGain;
                const auto transitionHasRecommendation =
                    staticFilterTransitionOriginHasRecommendedXtcInputGain
                    || staticFilterTransitionTargetHasRecommendedXtcInputGain;
                const auto transitionRecommendation =
                    staticFilterTransitionOriginHasRecommendedXtcInputGain
                        && staticFilterTransitionTargetHasRecommendedXtcInputGain
                    ? juce::jmin (
                          staticFilterTransitionOriginRecommendedXtcInputGainDb,
                          staticFilterTransitionTargetRecommendedXtcInputGainDb)
                    : (staticFilterTransitionOriginHasRecommendedXtcInputGain
                           ? staticFilterTransitionOriginRecommendedXtcInputGainDb
                           : staticFilterTransitionTargetRecommendedXtcInputGainDb);
                recommendedXtcInputGainDb.store (
                    transitionRecommendation,
                    std::memory_order_release);
                hasRecommendedXtcInputGain.store (
                    transitionHasRecommendation,
                    std::memory_order_release);
                xtcBypassed.store (false, std::memory_order_release);

                // A completed prior transition is retained only for control-thread
                // reclamation. Reclaim it here, outside the callback lock below.
                reclaimedTransitionProcessor = std::move (staticStftTransitionOldProcessor);
                staticStftTransitionOldProcessor = std::move (staticStftProcessor);
                prepared->processor->configureForActiveFilterTransition();
                staticStftProcessor = std::move (prepared->processor);
                staticFilterTransitionActive = true;
                staticFilterTransitionBypassPending = false;
                staticXtcBypassSettled.store (false, std::memory_order_release);
                auto nextTransitionId = nextStaticFilterTransitionId++;
                if (nextTransitionId == 0)
                    nextTransitionId = nextStaticFilterTransitionId++;
                activeStaticFilterTransitionId.store (
                    nextTransitionId, std::memory_order_release);
                transitionId = nextTransitionId;
                staticFilterTransitionMix = 0.0f;
                staticFilterTransitionStepPerSample = 0.0f;
                staticFilterTransitionFadeRemainingSamples = 0;
            }
        }

        if (shouldUseGenericInstall
            && ! installPreparedStaticFiltersLocked (
                *prepared,
                genericInstallStartBypassed,
                previousProcessor,
                retiredTransitionProcessor))
            return ActiveStaticFilterInstallResult::geometryChanged;
    }

    if (shouldUseGenericInstall)
    {
        // The lifecycle/bypass predicate and the pointer publication happened
        // under one callback lock, so a device restart or override release
        // cannot turn this staged replacement into an audible hard swap.
        previousProcessor.reset();
        retiredTransitionProcessor.reset();
        sendChangeMessage();
        return ActiveStaticFilterInstallResult::installed;
    }

    reclaimedTransitionProcessor.reset();
    sendChangeMessage();
    return ActiveStaticFilterInstallResult::installed;
}

AudioEngine::StaticFilterTransitionState
AudioEngine::getStaticFilterTransitionState (
    std::uint64_t transitionId) const noexcept
{
    if (transitionId == 0)
        return StaticFilterTransitionState::cancelled;

    if (activeStaticFilterTransitionId.load (std::memory_order_acquire)
        == transitionId)
        return StaticFilterTransitionState::pending;

    return completedStaticFilterTransitionId.load (std::memory_order_acquire)
               == transitionId
        ? StaticFilterTransitionState::completed
        : StaticFilterTransitionState::cancelled;
}

std::unique_ptr<StaticStftProcessor>
AudioEngine::cancelStaticFilterTransitionLocked (
    bool restoreOriginMetadata) noexcept
{
    std::unique_ptr<StaticStftProcessor> retiredProcessor;
    const auto canRestoreOrigin = staticFilterTransitionActive
                               && staticStftTransitionOldProcessor != nullptr;
    if (canRestoreOrigin)
    {
        retiredProcessor = std::move (staticStftProcessor);
        staticStftProcessor = std::move (staticStftTransitionOldProcessor);
        if (restoreOriginMetadata)
        {
            recommendedXtcInputGainDb.store (
                staticFilterTransitionOriginRecommendedXtcInputGainDb,
                std::memory_order_release);
            hasRecommendedXtcInputGain.store (
                staticFilterTransitionOriginHasRecommendedXtcInputGain,
                std::memory_order_release);
        }
    }
    else
    {
        retiredProcessor = std::move (staticStftTransitionOldProcessor);
    }

    staticFilterTransitionActive = false;
    activeStaticFilterTransitionId.store (0, std::memory_order_release);
    staticFilterTransitionMix = 0.0f;
    staticFilterTransitionStepPerSample = 0.0f;
    staticFilterTransitionFadeRemainingSamples = 0;
    staticFilterTransitionBypassPending = false;
    staticFilterTransitionOriginRecommendedXtcInputGainDb =
        recommendedXtcInputGainDb.load (std::memory_order_acquire);
    staticFilterTransitionOriginHasRecommendedXtcInputGain =
        hasRecommendedXtcInputGain.load (std::memory_order_acquire);
    staticFilterTransitionTargetRecommendedXtcInputGainDb =
        staticFilterTransitionOriginRecommendedXtcInputGainDb;
    staticFilterTransitionTargetHasRecommendedXtcInputGain =
        staticFilterTransitionOriginHasRecommendedXtcInputGain;
    return retiredProcessor;
}

std::unique_ptr<StaticStftProcessor>
AudioEngine::enterDirectOutputOverrideLocked() noexcept
{
    auto retiredTransitionProcessor =
        cancelStaticFilterTransitionLocked (true);
    xtcBypassed.store (true, std::memory_order_release);
    if (staticStftProcessor != nullptr)
        staticStftProcessor->configureBypassForStagedInstall (true);
    staticXtcBypassSettled.store (true, std::memory_order_release);
    return retiredTransitionProcessor;
}

bool AudioEngine::tryCancelPendingStaticFilterTransition (
    std::uint64_t transitionId)
{
    if (transitionId == 0)
        return false;

    std::unique_ptr<StaticStftProcessor> cancelledProcessor;
    {
        const juce::ScopedLock lock (deviceManager.getAudioCallbackLock());
        if (! staticFilterTransitionActive
            || staticStftTransitionOldProcessor == nullptr
            || activeStaticFilterTransitionId.load (
                   std::memory_order_acquire) != transitionId
            || staticFilterTransitionMix > 0.0f
            || staticFilterTransitionFadeRemainingSamples > 0)
            return false;

        cancelledProcessor = cancelStaticFilterTransitionLocked (true);
    }

    // Releasing FFT partitions remains a control-thread operation.
    cancelledProcessor.reset();
    sendChangeMessage();
    return true;
}

void AudioEngine::reclaimCompletedStaticFilterTransition()
{
    std::unique_ptr<StaticStftProcessor> completedProcessor;
    {
        const juce::ScopedLock lock (deviceManager.getAudioCallbackLock());
        if (! staticFilterTransitionActive)
        {
            completedProcessor = std::move (staticStftTransitionOldProcessor);
            staticFilterTransitionOriginRecommendedXtcInputGainDb =
                recommendedXtcInputGainDb.load (std::memory_order_acquire);
            staticFilterTransitionOriginHasRecommendedXtcInputGain =
                hasRecommendedXtcInputGain.load (std::memory_order_acquire);
            staticFilterTransitionTargetRecommendedXtcInputGainDb =
                staticFilterTransitionOriginRecommendedXtcInputGainDb;
            staticFilterTransitionTargetHasRecommendedXtcInputGain =
                staticFilterTransitionOriginHasRecommendedXtcInputGain;
        }
    }
    completedProcessor.reset();
}

void AudioEngine::clearFilters()
{
    // Publish empty processor shells under the callback lock, then release the
    // potentially large FFT/filter banks after callbacks have resumed.
    auto clearedStaticProcessor = std::make_unique<StaticStftProcessor>();
    std::unique_ptr<StaticStftProcessor> previousStaticProcessor;
    std::unique_ptr<StaticStftProcessor> retiredTransitionProcessor;
    {
        const juce::ScopedLock lock (deviceManager.getAudioCallbackLock());
        if (spatialModePhase != SpatialModePhase::idle && spatialModePhase != SpatialModePhase::publishing)
        {
            spatialModeClearRequested=true;
            if(spatialModePhase==SpatialModePhase::fadingIn) spatialModePhase=SpatialModePhase::fadingOut;
            return;
        }
        hasRecommendedXtcInputGain.store (false, std::memory_order_release);
        recommendedXtcInputGainDb.store (0.0f, std::memory_order_release);
        retiredTransitionProcessor =
            cancelStaticFilterTransitionLocked (false);
        previousStaticProcessor = std::move (staticStftProcessor);
        staticStftProcessor = std::move (clearedStaticProcessor);
        staticXtcBypassSettled.store (false, std::memory_order_release);
    }
    previousStaticProcessor.reset();
    retiredTransitionProcessor.reset();
    sendChangeMessage();
}

void AudioEngine::setXtcInputGainDb (float gainDb)
{
    if (! std::isfinite (gainDb)) return;
    const auto appliedGainDb = juce::jlimit (minimumXtcInputGainDb, maximumXtcInputGainDb, gainDb);
    xtcInputGainDb.store (appliedGainDb, std::memory_order_release);
    requestedXtcInputGainLinear.store (juce::Decibels::decibelsToGain (appliedGainDb), std::memory_order_release);
}

void AudioEngine::applyRequestedXtcInputGain() noexcept
{
    // The user controls gain; worst-case FIR estimates never force bypass.
    xtcInputGainLinear.store (requestedXtcInputGainLinear.load (std::memory_order_acquire),
                             std::memory_order_release);
}

void AudioEngine::setOutputGainDb (float gainDb)
{
    setXtcInputGainDb (gainDb);
}

void AudioEngine::setTrGainOffsetDb (float gainDb) noexcept
{
    if (std::isfinite (gainDb)) trGainOffsetDb.store (juce::jlimit (-24.0f, 12.0f, gainDb));
}

void AudioEngine::setBypassGainDb (float gainDb)
{
    const auto linear = juce::Decibels::decibelsToGain (juce::jlimit (-24.0f, 12.0f, gainDb));
    bypassGainLinear.store (linear, std::memory_order_release);
}

void AudioEngine::setSpeakerOutputSuppressed (bool shouldSuppress) noexcept
{
    std::unique_ptr<StaticStftProcessor> retiredTransitionProcessor;
    {
        const juce::ScopedLock lock (deviceManager.getAudioCallbackLock());
        speakerOutputSuppressed.store (shouldSuppress,
                                       std::memory_order_release);
        if (shouldSuppress)
            retiredTransitionProcessor =
                enterDirectOutputOverrideLocked();
    }
    retiredTransitionProcessor.reset();
}

juce::String AudioEngine::serialiseDeviceState() const
{
    if (auto state = deviceRecovery.createStateXml())
        return state->toString();

    return {};
}

juce::var AudioEngine::captureAudioDeviceConfiguration() const
{
    juce::var value(new juce::DynamicObject());auto* o=value.getDynamicObject();
    auto primary=serialiseDeviceState();
    if(primary.isEmpty())primary="<DEVICESETUP audioInputDeviceName=\"\" audioOutputDeviceName=\"\" audioDeviceInChans=\"0\" audioDeviceOutChans=\"0\"/>";
    juce::Array<juce::var> aux;
    for(const auto& state:serialiseAuxOutputDeviceStates())aux.add(state);
    o->setProperty("version",1);o->setProperty("primary",primary);o->setProperty("auxiliary",aux);
    o->setProperty("inputMode",(int)getInputSourceMode());o->setProperty("loopback",getLoopbackDeviceId());
    o->setProperty("capture",getPhysicalCaptureDeviceId());o->setProperty("latencyMs",loopbackTargetLatencyMs.load());
    return value;
}

bool AudioEngine::resetAudioDeviceConfiguration(juce::String& error)
{
    if(measurementSession.isMeasurementWorkflowBusy()){error="Finish measurement before resetting audio devices.";return false;}
    // Join producers before acquiring the primary callback lock. Auxiliary
    // callbacks are stopped before their objects leave the primary's vector.
    if (!loopbackCapture.stop())
    { error = loopbackCapture.getDiagnostics().lastError; return false; }
    virtualAvrInput.stop();
    player.stop();
    stopTimer();deviceRecovery.stop();manualRecoveryPending=false;
    for(auto& sink:auxOutputSinks)if(sink)sink->setEnabled(false);
    std::vector<std::unique_ptr<AuxOutputDeviceSink>> retired;
    {
        const juce::ScopedLock lock(deviceManager.getAudioCallbackLock());
        inputPeaks.clear();
        player.discardTail();
        retired.swap(auxOutputSinks);inputSourceMode.store((int)ProcessorInputSourceMode::physicalInput);
        loopbackCaptureDeviceId.clear();physicalCaptureDeviceId.clear();loopbackTargetLatencyMs.store(20.0);
    }
    retired.clear();
    juce::AudioDeviceManager::AudioDeviceSetup empty;
    empty.sampleRate=48000.0;empty.bufferSize=128;
    empty.useDefaultInputChannels=empty.useDefaultOutputChannels=false;
    error=deviceManager.setAudioDeviceSetup(empty,true);
    confirmedPrimaryOutputChannels.store(0);
    deviceRecovery.start();
    // Publish the disconnected topology now, before a subsequent Project read
    // captures its transaction baseline. Deferred manager notifications must not
    // look like a new output change halfway through that read.
    ensureRoutingStateMatchesCurrentDevice();startTimer(500);sendChangeMessage();
    return error.isEmpty()&&deviceManager.getCurrentAudioDevice()==nullptr;
}

bool AudioEngine::restoreAudioDeviceConfiguration(const juce::var& value,juce::String& error)
{
    if(!project_audio_devices::validate(value,error))return false;
    if(measurementSession.isMeasurementWorkflowBusy()){error="Finish measurement before restoring Project devices.";return false;}
    const auto prior = captureAudioDeviceConfiguration();
    if(project_audio_devices::fingerprint(value)==project_audio_devices::fingerprint(prior))return true;
    // Check every named device before touching the running setup. JUCE's fallback
    // is disabled as well; a missing receiver must never become another speaker.
    const auto checkXml=[&](const juce::String& text){
        auto xml=juce::parseXML(text);const auto in=xml->getStringAttribute("audioInputDeviceName");
        const auto out=xml->getStringAttribute("audioOutputDeviceName",xml->getStringAttribute("audioDeviceName"));
        if(in.isEmpty()&&out.isEmpty())return true;
        for(auto* type:deviceManager.getAvailableDeviceTypes())if(type&&type->getTypeName()==xml->getStringAttribute("deviceType")){
            type->scanForDevices();
            if((in.isEmpty()||type->getDeviceNames(true).contains(in))&&(out.isEmpty()||type->getDeviceNames(false).contains(out)))return true;
            break;
        }
        error="Project device unavailable: "+(out.isNotEmpty()?out:in)+". Current devices were retained.";return false;
    };
    const auto mode=(ProcessorInputSourceMode)(int)value["inputMode"];
    const auto selectedKey = mode == ProcessorInputSourceMode::wasapiPhysicalInput ? "capture" : "loopback";
    const auto selectedId = value[selectedKey].toString();
    const auto externalWindowsInput = mode == ProcessorInputSourceMode::wasapiSystemLoopback
                                  || mode == ProcessorInputSourceMode::wasapiPhysicalInput;
    const auto inputChanged = getInputSourceMode() != mode
                           || (externalWindowsInput && prior[selectedKey].toString() != selectedId);
    const bool sameOutputSetup = value["primary"].toString() == prior["primary"].toString()
        && *value["auxiliary"].getArray() == *prior["auxiliary"].getArray();
    const bool keepOutputOpen = sameOutputSetup && deviceManager.getCurrentAudioDevice() != nullptr;
    if(externalWindowsInput && (inputChanged || !keepOutputOpen)){
        const auto devices=mode==ProcessorInputSourceMode::wasapiPhysicalInput?getAvailablePhysicalCaptureDevices():getAvailableSystemLoopbackDevices();
        if(!project_audio_devices::hasSelectedEndpoint(devices, selectedId))
        {error="Project input device unavailable. Current devices were retained.";return false;}
    }
    if (keepOutputOpen)
    {
        const double latency = (double)value["latencyMs"];
        const bool latencyChanged = loopbackTargetLatencyMs.exchange(latency) != latency;
        if (inputChanged)
            setInputSourceMode(mode, selectedId);
        else if (externalWindowsInput && latencyChanged)
            restartLoopbackCaptureForCurrentDevice();
        restoreInputDeviceSelections(value["loopback"].toString(), value["capture"].toString());
        sendChangeMessage();
        error.clear();
        return true;
    }
    if(!checkXml(value["primary"].toString()))return false;
    for(const auto& state:*value["auxiliary"].getArray())if(!checkXml(state.toString()))return false;
    if(!resetAudioDeviceConfiguration(error))return false;
    deviceRecovery.stop();
    const auto primaryXml=juce::parseXML(value["primary"].toString());
    const bool hasPrimary=primaryXml->getStringAttribute("audioInputDeviceName").isNotEmpty()
        ||primaryXml->getStringAttribute("audioOutputDeviceName",primaryXml->getStringAttribute("audioDeviceName")).isNotEmpty();
    const bool primaryOk=!hasPrimary||applyDeviceStateXml(value["primary"].toString(),error);
    deviceRecovery.start();
    if(!primaryOk)return false;
    for(const auto& state:*value["auxiliary"].getArray())if(addAuxOutputDevice(state.toString(),true)<0)
    {error="Could not restore a Project auxiliary output.";return false;}
    loopbackTargetLatencyMs.store((double)value["latencyMs"]);
    restoreInputDeviceSelections(value["loopback"].toString(),value["capture"].toString());
    setInputSourceMode(mode,value[mode==ProcessorInputSourceMode::wasapiPhysicalInput?"capture":"loopback"].toString());
    confirmedPrimaryOutputChannels.store(deviceRecovery.getRequestedOutputChannelCount());
    ensureRoutingStateMatchesCurrentDevice();sendChangeMessage();error.clear();return true;
}

juce::String AudioEngine::serialiseAuxOutputDeviceState() const
{
    return auxOutputSinks.empty() ? juce::String()
                                  : auxOutputSinks.front()->serialiseDeviceState();
}

std::vector<juce::String> AudioEngine::serialiseAuxOutputDeviceStates() const
{
    std::vector<juce::String> states;
    states.reserve (auxOutputSinks.size());
    for (const auto& sink : auxOutputSinks)
        if (sink != nullptr)
            states.push_back (sink->serialiseDeviceState());

    return states;
}

int AudioEngine::getAuxOutputDeviceCount() const noexcept
{
    return (int) auxOutputSinks.size();
}

int AudioEngine::addAuxOutputDevice (const juce::String& savedDeviceStateXml, bool shouldOpenSavedDevice)
{
    auto sink = std::make_unique<AuxOutputDeviceSink>();
    juce::String auxOutputError;
    if (! sink->initialise (auxOutputError, savedDeviceStateXml, shouldOpenSavedDevice))
    {
        juce::Logger::writeToLog ("Aux output device could not be initialised: " + auxOutputError);
        // Preserve a missing saved device and its output slots for later recovery.
        if (! sink->hasDeviceRecoveryTarget()) return -1;
    }

    sink->setEnabled (true);
    const auto sampleRate = getCurrentOutputSampleRate();
    const auto blockSize = juce::jmax (64, getCurrentOutputBufferSize());
    sink->syncDeviceTiming (sampleRate, blockSize, auxOutputError);
    sink->prepareForPrimaryDevice (sampleRate, blockSize, sink->getAssignedOutputChannelCount());

    int addedIndex = -1;
    {
        const juce::ScopedLock lock (deviceManager.getAudioCallbackLock());
        addedIndex = (int) auxOutputSinks.size();
        auxOutputSinks.push_back (std::move (sink));
    }

    ensureRoutingStateMatchesCurrentDevice();
    sendChangeMessage();
    return addedIndex;
}

void AudioEngine::removeAuxOutputDevice (int index)
{
    if (! juce::isPositiveAndBelow (index, (int) auxOutputSinks.size()))
        return;

    std::unique_ptr<AuxOutputDeviceSink> retired;
    {
        const juce::ScopedLock lock (deviceManager.getAudioCallbackLock());
        retired = std::move(auxOutputSinks[(size_t) index]);
        auxOutputSinks.erase (auxOutputSinks.begin() + index);
    }
    // Closing the auxiliary driver may join its callback. The primary can
    // continue processing as soon as the sink has been detached.
    if (retired) retired->setEnabled(false);
    retired.reset();
    ensureRoutingStateMatchesCurrentDevice();
    sendChangeMessage();
}

bool AudioEngine::isAuxOutputEnabled (int index) const noexcept
{
    return juce::isPositiveAndBelow (index, (int) auxOutputSinks.size())
        && auxOutputSinks[(size_t) index] != nullptr
        && auxOutputSinks[(size_t) index]->isEnabled();
}

AuxOutputDeviceDiagnostics AudioEngine::getAuxOutputDeviceDiagnostics (int index) const
{
    AuxOutputDeviceDiagnostics diagnostics;
    if (! juce::isPositiveAndBelow (index, (int) auxOutputSinks.size()) || auxOutputSinks[(size_t) index] == nullptr)
        return diagnostics;

    diagnostics = auxOutputSinks[(size_t) index]->getDiagnostics();
    diagnostics.primaryChannels = getPrimaryOutputChannelCount();
    if (diagnostics.sourceChannels <= 0 && diagnostics.deviceChannels > 0)
    {
        diagnostics.sourceChannelOffset = diagnostics.primaryChannels + getAuxOutputChannelCountBefore (index);
        diagnostics.sourceChannels = diagnostics.deviceChannels;
    }
    return diagnostics;
}

double AudioEngine::getCurrentOutputSampleRate() const noexcept
{
#if defined(SPARC_GUARD_REVIEW_APP)
    if(reviewDeviceChannels>0)return 48000.;
#endif
    if (auto* device = deviceManager.getCurrentAudioDevice())
        return device->getCurrentSampleRate();

    juce::AudioDeviceManager::AudioDeviceSetup setup;
    deviceManager.getAudioDeviceSetup (setup);
    return setup.sampleRate;
}

int AudioEngine::getCurrentOutputBufferSize() const noexcept
{
    if (auto* device = deviceManager.getCurrentAudioDevice())
        return device->getCurrentBufferSizeSamples();

    juce::AudioDeviceManager::AudioDeviceSetup setup;
    deviceManager.getAudioDeviceSetup (setup);
    return setup.bufferSize;
}

std::vector<double> AudioEngine::getAvailableOutputSampleRates() const
{
    return { requiredOutputSampleRateHz };
}

std::vector<int> AudioEngine::getAvailableOutputBufferSizes() const
{
    if(auto* device=deviceManager.getCurrentAudioDevice())
    {
        std::vector<int> sizes;
        for(const auto size:device->getAvailableBufferSizes())if(size>0)sizes.push_back(size);
        std::sort(sizes.begin(),sizes.end());
        sizes.erase(std::unique(sizes.begin(),sizes.end()),sizes.end());
        return sizes;
    }
    return { 16, 32, 64, 128, 256, 512, 1024, 2048, 4096 };
}

bool AudioEngine::applyCommonOutputDeviceTiming (double sampleRate, int bufferSize, juce::String& error)
{
    error.clear();

    if (! std::isfinite (sampleRate) || bufferSize <= 0)
    {
        error = "Invalid output sample rate or buffer size.";
        return false;
    }

    if (isUsingVirtualAvrInput() && !avr::VirtualAvrInput::supportsBlockSize(bufferSize))
    {
        error = "Virtual AVR requires an output buffer of 1 to 8192 samples.";
        return false;
    }

    if (! isRequiredOutputSampleRate (sampleRate))
    {
        error = "SPARC DSP requires a 48000 Hz output device rate.";
        return false;
    }

    if(auto* device=deviceManager.getCurrentAudioDevice())
        if(!device->getAvailableBufferSizes().contains(bufferSize))
        {error="The selected driver does not advertise this buffer size. Use its control panel, then refresh the device settings.";return false;}

    juce::AudioDeviceManager::AudioDeviceSetup setup;
    deviceManager.getAudioDeviceSetup (setup);
    setup.sampleRate = sampleRate;
    setup.bufferSize = bufferSize;

    error = deviceManager.setAudioDeviceSetup (setup, true);
    if (error.isNotEmpty())
        return false;

    juce::String auxTimingError;
    {
        // An aux timing change may restart its device callback and reconfigure the
        // shared mirror ring. The primary producer must not write that ring while
        // the aux device transitions.
        const juce::ScopedLock lock (deviceManager.getAudioCallbackLock());
        for (int index = 0; index < (int) auxOutputSinks.size(); ++index)
        {
            auto& sink = auxOutputSinks[(size_t) index];
            if (sink == nullptr)
                continue;

            juce::String auxError;
            if (! sink->syncDeviceTiming (sampleRate, bufferSize, auxError) && auxError.isNotEmpty())
            {
                auxTimingError = "Additional output " + juce::String (index + 1) + " timing could not be applied: " + auxError;
                break;
            }
        }
    }

    if (auxTimingError.isNotEmpty())
    {
        error = auxTimingError;
        sendChangeMessage();
        return false;
    }

    ensureRoutingStateMatchesCurrentDevice();
    sendChangeMessage();
    const auto actualBufferSize=getCurrentOutputBufferSize();
    if(actualBufferSize!=bufferSize)
    {
        error="Requested "+juce::String(bufferSize)+" samples, but the driver opened at "+juce::String(actualBufferSize)
            +" samples. Check the driver's control panel; the displayed buffer is the actual value.";
        return false;
    }
    return true;
}

bool AudioEngine::applyDeviceStateXml (const juce::String& stateXml, juce::String& error)
{
    if (stateXml.isEmpty())
    {
        error.clear();
        return true;
    }

    auto xml = juce::parseXML (stateXml);

    if (xml == nullptr)
    {
        error = "Saved audio device state could not be parsed.";
        return false;
    }

    error = deviceManager.initialise (savedPhysicalInputChannelRequirement (*xml),
                                      256,
                                      xml.get(),
                                      false,
                                      {},
                                      nullptr);
    if (error.isEmpty() && ! applyRequiredOutputSampleRate (error))
        return false;
    if (error.isEmpty())
        ensureRoutingStateMatchesCurrentDevice();
    return error.isEmpty();
}

void AudioEngine::handleOutputDeviceConfigurationChanged()
{
    if (! deviceRecovery.isAudioAllowed()) return;
    if (! isRequiredOutputSampleRate (getCurrentOutputSampleRate()))
    {
        requestRequiredOutputSampleRate();
        sendChangeMessage();
        return;
    }

    // Aux device setup can restart an aux callback and resize its mirror ring.
    // Pause the primary producer while that independent lifecycle transition runs.
    {
        const juce::ScopedLock lock (deviceManager.getAudioCallbackLock());
        syncAuxOutputsToPrimaryTiming();
    }
    ensureRoutingStateMatchesCurrentDevice();
    // Actual primary starts already restart capture in audioDeviceAboutToStart.
    // Device-list/UI notifications (including multiple hidden panels) must not
    // stop a healthy capture worker. Explicit source/latency changes and the
    // recovery timer retain their own restart paths.
    sendChangeMessage();
}

void AudioEngine::setInputChannelMuted (int channel, bool shouldBeMuted)
{
    const juce::ScopedLock lock (deviceManager.getAudioCallbackLock());
    if (frontEndRuntime != nullptr)
        frontEndRuntime->inputStage.setMuted (channel, shouldBeMuted);
    if (fadingFrontEndRuntime != nullptr)
        fadingFrontEndRuntime->inputStage.setMuted (channel, shouldBeMuted);
}

bool AudioEngine::isInputChannelMuted (int channel) const noexcept
{
    return frontEndRuntime != nullptr
        && frontEndRuntime->inputStage.isMuted (channel);
}

int AudioEngine::getActiveInputChannelCount() const noexcept
{
    if (getInputSourceMode()==ProcessorInputSourceMode::filePlayer)
        return juce::jmax(6,player.channels());
    if (isUsingVirtualAvrInput()) return 16; // Logical routing width. MAT has a second internal bank for Scene only.
    if (isUsingWasapiInput())
    {
        const auto capturedChannels = loopbackCapture.getCapturedChannelCount();
        if (capturedChannels > 0)
            return capturedChannels;

        // A WASAPI endpoint reports no format while its capture thread is being
        // restarted. Preserve the last confirmed width so the UI does not shrink
        // and persist a multichannel routing plan during that transient gap.
        const auto lastKnownChannels = loopbackCapture.getLastKnownCapturedChannelCount();
        return lastKnownChannels > 0 ? lastKnownChannels
                                     : juce::jmin (2, WasapiLoopbackCapture::maximumCapturedChannels);
    }

    return juce::jmin (getActiveChannelCount (true), WasapiLoopbackCapture::maximumCapturedChannels);
}

int AudioEngine::getActiveOutputChannelCount() const noexcept
{
    return getPrimaryOutputChannelCount() + getAuxOutputChannelCount();
}

void AudioEngine::applySystemPresetFade(float* const* outputs, int channels, int samples) noexcept
{
    auto gain = systemPresetGain.load(std::memory_order_relaxed);
    const auto target = systemPresetMuteRequested.load(std::memory_order_acquire) ? 0.0f : 1.0f;
    const auto step = float(1.0 / (0.05 * juce::jmax(1.0,callbackSampleRate.load())));
    for(int n=0;n<samples;++n) {
        gain = target < gain ? std::max(target,gain-step) : std::min(target,gain+step);
        for(int c=0;c<channels;++c) if(outputs[c] != nullptr) outputs[c][n] *= gain;
    }
    systemPresetGain.store(gain,std::memory_order_release);
}

juce::String AudioEngine::getOutputTopologyIdentifier() const
{
    juce::String id;
    auto append = [&id] (const juce::AudioDeviceManager& manager)
    {
        id << manager.getCurrentAudioDeviceType() << "|";
        const auto* device = manager.getCurrentAudioDevice();
        if (device == nullptr) { id << "unavailable;"; return; }
        id << device->getName() << "|outputs:";
        const auto bits = device->getActiveOutputChannels();
        for (int n = bits.findNextSetBit(0); n >= 0; n = bits.findNextSetBit(n + 1)) id << n << ",";
        id << ";";
    };
    append(deviceManager);
    for (int n=0; n<getAuxOutputDeviceCount(); ++n)
        append(const_cast<AudioEngine*>(this)->getAuxOutputDeviceManager(n));
    if (getAuxOutputChannelCount() > 0)
        id << "transport:common-clock-v1|block:" << getCurrentOutputBufferSize()
           << "|presentation:" << commonOutputPresentationFrames.load() << ";";
    return id;
}

bool AudioEngine::setInputSourceVolumeDb (double gainDb, juce::String& error)
{
    error.clear();
    if (measurementSession.isMeasurementWorkflowBusy())
    { error = "Input source volume is locked during a measurement workflow."; return false; }
    if (!std::isfinite (gainDb) || gainDb < -60.0 || gainDb > 12.0)
    { error = "Input source volume must be between -60 and +12 dB."; return false; }
    {
        const juce::ScopedLock lock (deviceManager.getAudioCallbackLock());
        if (routingState.inputPreampDb == gainDb) return true;
        routingState.inputPreampDb = compiledRoutingPlan.inputPreampDb = gainDb;
        if (frontEndRuntime) frontEndRuntime->inputStage.setInputPreampDb (gainDb, true);
        if (fadingFrontEndRuntime) fadingFrontEndRuntime->inputStage.setInputPreampDb (gainDb, true);
        ++routingPlanRevision;
    }
    sendChangeMessage();
    return true;
}

bool AudioEngine::setAtmosProgrammeGainDb(double gainDb,juce::String& error)
{
    error.clear();
    if(measurementSession.isMeasurementWorkflowBusy())
    {error="Atmos level is locked during a measurement workflow.";return false;}
    if(!std::isfinite(gainDb)||gainDb < -24.0||gainDb > 12.0)
    {error="Atmos level must be between -24 and +12 dB.";return false;}
    const auto linear=juce::Decibels::decibelsToGain((float)gainDb);
    {
        const juce::ScopedLock lock(deviceManager.getAudioCallbackLock());
        if(routingState.atmosGainDb==gainDb)return true;
        routingState.atmosGainDb=compiledRoutingPlan.atmosGainDb=gainDb;
        compiledRoutingPlan.atmosGainLinear=linear;
        ++routingPlanRevision;
    }
    sendChangeMessage();return true;
}

RoutingState AudioEngine::getRoutingState() const
{
    return routingState;
}

juce::String AudioEngine::getPhysicalResponseCalibrationIdentity()
{
    const juce::ScopedLock lock(deviceManager.getAudioCallbackLock());
    return physicalResponseIdentity;
}
void AudioEngine::recompileRoutingPlan (const RoutingState& source)
{
    const auto compileResult = compileRoutingPlan (source, getActiveInputChannelCount(), getActiveOutputChannelCount());
    compiledRoutingPlan = compileResult.plan;
    routingValidationResult = compileResult.validation;
    routingState = compiledRoutingPlan.toRoutingState();
    std::vector<OutputRole> outputRoles;
    outputRoles.reserve (compiledRoutingPlan.outputChannels.size());
    for (const auto& output : compiledRoutingPlan.outputChannels)
        outputRoles.push_back (output.role);
    ++routingPlanRevision;
    measurementSession.setProcessorOutputConfiguration (std::move (outputRoles));
}

bool AudioEngine::setRoutingState (const RoutingState& newState,
                                   juce::String& error,
                                   std::shared_ptr<PreparedStaticFilterInstall> systemPresetXtc, bool startBypassed,
                                   std::shared_ptr<spatial::SpatialGraph> projectGraph, bool restoreAcceptedProject,
                                   std::shared_ptr<spatial::PreparedOutputMatrices> retainedMatrices)
{
    if (! validInputToneConfig (newState.inputTone))
    { error = "Invalid content input EQ settings; the current sound is retained."; return false; }
    for(const auto& channel:newState.outputChannels)
        if(!validOutputResponseCalibration(channel.speakerCalibration)||!validOutputResponseCalibration(channel.trCalibration))
        {error="Invalid physical response calibration; the current sound is retained.";return false;}
    if(!std::isfinite(newState.atmosGainDb)||newState.atmosGainDb < -24.0||newState.atmosGainDb > 12.0)
    {error="Atmos level must be between -24 and +12 dB.";return false;}
    if (measurementSession.isMeasurementWorkflowBusy()) { error = "Routing is locked during a measurement workflow."; return false; }
    auto geometryRevision = std::uint64_t {};
    auto sampleRate = 48000.0;
    auto maximumBlockSize = 512;
    for (;;)
    {
        geometryRevision = xtcProcessorGeometryRevision.load (
            std::memory_order_acquire);
        if ((geometryRevision & 1u) != 0u)
            continue;
        sampleRate = callbackSampleRate.load (std::memory_order_acquire);
        maximumBlockSize = callbackMaximumBlockSize.load (
            std::memory_order_acquire);
        if (geometryRevision == xtcProcessorGeometryRevision.load (
                                    std::memory_order_acquire))
            break;
    }

    const auto activeInputCount = getActiveInputChannelCount();
    const auto activeOutputCount = getActiveOutputChannelCount();
    auto candidate = compileRoutingPlan (newState,
                                         activeInputCount,
                                         activeOutputCount);
    auto candidateRoutingState = candidate.plan.toRoutingState();
    std::vector<OutputRole> candidateOutputRoles;
    candidateOutputRoles.reserve (candidate.plan.outputChannels.size());
    for (const auto& output : candidate.plan.outputChannels)
        candidateOutputRoles.push_back (output.role);

    // The output config and reclamation storage are allocated before callbacks
    // are paused. Under the callback lock publication is limited to bounded
    // validation, pointer/vector swaps, and non-output updates when required.
    auto prospectiveOutputConfig = candidate.plan.outputChannels;
    std::vector<juce::String> calibrationIdentities(candidate.plan.outputChannels.size());
    std::vector<bool> prepareOutputRuntime (
        candidate.plan.outputChannels.size(), false);
    std::vector<OutputChainProcessor::RetiredOutputRuntime> retiredTransitions;
    retiredTransitions.reserve (candidate.plan.outputChannels.size());
    std::unique_ptr<RoutingFrontEndRuntime> retiredFrontEndRuntime;
    std::unique_ptr<StaticStftProcessor> retiredSystemStatic, retiredSystemTransition, retiredModeProcessor;
    std::shared_ptr<spatial::SpatialGraph> retiredProjectGraph,retiredProjectPrevious;
    spatial::OutputMatrixRuntime::Matrices retiredProjectMatrices,retiredProjectPreviousMatrices;
    auto routingRevision = std::uint64_t {};
    auto nonOutputRuntimeChanged = false;
    auto replaceInvalidProjectGraph = false;
    const auto forceCompleteTransitions =
        ! audioDeviceRunning.load (std::memory_order_acquire)
        || (restoreAcceptedProject && isSystemPresetMuteSettled());
    {
        const juce::ScopedLock lock (deviceManager.getAudioCallbackLock());
        if (geometryRevision
                != xtcProcessorGeometryRevision.load (
                    std::memory_order_acquire)
            || activeInputCount != getActiveInputChannelCount()
            || activeOutputCount != getActiveOutputChannelCount())
        {
            error = "The audio device changed while preparing the routing state.";
            return false;
        }

        if (spatialModePhase != SpatialModePhase::idle)
        { error="A spatial mode transition is still completing. Apply again shortly."; return false; }
        if (! outputChainProcessor.takeCompletedOutputRuntimeTransitions (
                retiredTransitions, forceCompleteTransitions))
        {
            error = "Completed hardware-output transitions could not be reclaimed safely.";
            return false;
        }

        routingRevision = routingPlanRevision;
        nonOutputRuntimeChanged =
            ! nonOutputRuntimeConfigsMatch (compiledRoutingPlan, candidate.plan);
        if (fadingFrontEndRuntime != nullptr
            && (forceCompleteTransitions
                || routingFrontEndTransitionMix >= 0.999999f))
            retiredFrontEndRuntime = std::move (fadingFrontEndRuntime);

        if (nonOutputRuntimeChanged && fadingFrontEndRuntime != nullptr)
        {
            error = "A previous input/program routing transition is still active.";
            return false;
        }

        for (size_t outputIndex = 0;
             outputIndex < candidate.plan.outputChannels.size();
             ++outputIndex)
        {
            calibrationIdentities[outputIndex]=outputChainProcessor.calibrationIdentity((int)outputIndex);
            prepareOutputRuntime[outputIndex] =
                ! outputChainProcessor.hasPreparedOutputRuntime (
                    (int) outputIndex,
                    candidate.plan.outputChannels[outputIndex]);
        }
    }
    retiredTransitions.clear();
    retiredFrontEndRuntime.reset();

    std::unique_ptr<RoutingFrontEndRuntime> preparedFrontEndRuntime;
    if (nonOutputRuntimeChanged)
    {
        preparedFrontEndRuntime =
            std::make_unique<RoutingFrontEndRuntime>();
        if (! preparedFrontEndRuntime->prepare (candidate.plan,
                                                sampleRate,
                                                maximumBlockSize,
                                                error))
            return false;
    }

    std::vector<std::unique_ptr<OutputChainProcessor::PreparedOutputRuntime>>
        preparedOutputRuntimes;
    preparedOutputRuntimes.reserve (candidate.plan.outputChannels.size());
    for (size_t outputIndex = 0;
         outputIndex < candidate.plan.outputChannels.size();
         ++outputIndex)
    {
        if (! prepareOutputRuntime[outputIndex])
            continue;

        auto prepared = outputChainProcessor.prepareOutputRuntime (
            (int) outputIndex,
            candidate.plan.outputChannels[outputIndex],
            sampleRate,
            maximumBlockSize,
            error);
        if (prepared == nullptr)
            return false;
        calibrationIdentities[outputIndex]=prepared->runtime->calibration.identity();
        preparedOutputRuntimes.push_back (std::move (prepared));
    }

    auto preparedResponseIdentity=makePhysicalResponseCalibrationIdentity(candidate.plan.outputChannels,calibrationIdentities);
    if (projectGraph && projectGraph->design().configuration.destination == spatial::RenderDestination::headphones
        && !projectGraph->design().configuration.spatialBypassed&&projectGraph->design().configuration.headphoneRoom.mode != 0 && !spatial::isVirtualXtc(projectGraph->design().configuration))
    { error="Select Headphones / Virtual speaker XTC to prepare this simulation."; return false; }

    std::vector<OutputChannelConfig> retiredOutputConfig;
    {
        const juce::ScopedLock lock (deviceManager.getAudioCallbackLock());
        if (geometryRevision
                != xtcProcessorGeometryRevision.load (
                    std::memory_order_acquire)
            || activeInputCount != getActiveInputChannelCount()
            || activeOutputCount != getActiveOutputChannelCount())
        {
            error = "The audio device changed before the prepared routing state could be installed.";
            return false;
        }

        if (routingRevision != routingPlanRevision)
        {
            error = "The routing state changed before the prepared runtimes could be installed.";
            return false;
        }

        if (fadingFrontEndRuntime != nullptr
            && (forceCompleteTransitions
                || routingFrontEndTransitionMix >= 0.999999f))
            retiredFrontEndRuntime = std::move (fadingFrontEndRuntime);

        if (preparedFrontEndRuntime != nullptr
            && fadingFrontEndRuntime != nullptr)
        {
            error = "A previous input/program routing transition is still active.";
            return false;
        }

        if (preparedFrontEndRuntime != nullptr
            && frontEndRuntime != nullptr)
        {
            frontEndRuntime->inputStage.copyStateToPrepared(preparedFrontEndRuntime->inputStage);
            frontEndRuntime->upper.copyStateToPrepared(preparedFrontEndRuntime->upper);
        }

        // A transition may have completed while FIR files and the rest of each
        // output chain were prepared. Reclaim it now so a new transaction does
        // not wait for the next UI timer tick.
        if (! outputChainProcessor.takeCompletedOutputRuntimeTransitions (
                retiredTransitions, forceCompleteTransitions))
        {
            error = "Completed hardware-output transitions could not be reclaimed safely.";
            return false;
        }

        if (spatialModePhase != SpatialModePhase::idle)
        { error="A spatial mode transition is still completing. Apply again shortly."; return false; }

        if (systemPresetXtc && (!isSystemPresetMuteSettled() || !systemPresetXtc->isValid()
            || systemPresetXtc->geometryRevision != geometryRevision))
        { error = "System preset XTC runtime is not prepared for this muted device."; return false; }

        if(restoreAcceptedProject&&!projectGraph&&!isSystemPresetMuteSettled())
        {error="Restoring an empty Renderer requires a muted Project transaction.";return false;}
        if(restoreAcceptedProject&&!projectGraph&&retainedMatrices
            &&(retainedMatrices->hasFault()||retainedMatrices->maximumBlockSize()<maximumBlockSize
                ||retainedMatrices->outputCount()!=(int)candidate.plan.outputChannels.size()))
        {error="Retained output matrices no longer match the Project device.";return false;}
        if(projectGraph)
        {
            if(!isSystemPresetMuteSettled()||(!restoreAcceptedProject&&(projectGraph==spatialGraph||projectGraph==previousSpatialGraph))
                ||projectGraph->hasFault()||projectGraph->capacity()<maximumBlockSize
                ||projectGraph->design().physicalOutputs!=(int)candidate.plan.outputChannels.size()
                ||!projectGraph->matchesOutputs(candidate.plan.outputChannels)
                ||!projectGraph->preparedOutputMatrices()||std::abs(sampleRate-48000.0)>.01)
            {error="Project spatial runtime is not prepared for the current muted device.";return false;}
            const auto matrices=restoreAcceptedProject&&retainedMatrices?retainedMatrices:projectGraph->preparedOutputMatrices();
            if(matrices->hasFault()||matrices->maximumBlockSize()<maximumBlockSize
                ||matrices->outputCount()!=(int)candidate.plan.outputChannels.size())
            {error="Project output matrices are not prepared for this device.";return false;}
            // Device restoration can invalidate the retained graph's endpoint
            // bindings after its mix has reset to zero. A topology fault cannot
            // process that graph to completion. At the completed Project mute
            // above, a validated distinct replacement may retire that sole
            // invalid generation. Never interrupt a genuine previous/current
            // transition or relax the matrix admission check below.
            replaceInvalidProjectGraph = !restoreAcceptedProject && spatialGraph
                && !previousSpatialGraph && spatialFault.load()==2;
            if(!restoreAcceptedProject&&(previousSpatialGraph
                ||(spatialGraph&&spatialGraphMix<1.0f&&!replaceInvalidProjectGraph)))
            {error="A spatial transition is still completing.";return false;}
            if(!restoreAcceptedProject&&!outputMatrixRuntime.canInstall(matrices,error))return false;
        }

        if (! outputChainProcessor.installPreparedOutputRuntimesAndConfig (
                preparedOutputRuntimes,
                prospectiveOutputConfig,
                retiredOutputConfig,
                error))
            return false;

        if (projectGraph && !restoreAcceptedProject) previousSpatialEnabled=spatialEnabled.load();
        if (systemPresetXtc)
        {
            if(projectGraph)
            {
                const auto& config=projectGraph->design().configuration;

                retiredModeProcessor=setSpatialModeLocked(spatial::rendererUsesXtc(config),config.enabled);
            }
            const auto installed = installPreparedStaticFiltersLocked(*systemPresetXtc, startBypassed, retiredSystemStatic, retiredSystemTransition);
            jassert(installed); juce::ignoreUnused(installed);
        }

        if (preparedFrontEndRuntime != nullptr)
        {
            fadingFrontEndRuntime = std::move (frontEndRuntime);
            frontEndRuntime = std::move (preparedFrontEndRuntime);
            routingFrontEndTransitionMix =
                fadingFrontEndRuntime != nullptr ? 0.0f : 1.0f;
        }

        const bool outputPlantChanged = compiledRoutingPlan.outputChannels.size() != candidate.plan.outputChannels.size()
            || !std::equal(compiledRoutingPlan.outputChannels.begin(), compiledRoutingPlan.outputChannels.end(), candidate.plan.outputChannels.begin(), outputChannelConfigsMatch);
        if (outputPlantChanged) ++outputPlantRevision;
        using std::swap;
        swap (compiledRoutingPlan, candidate.plan);
        swap (routingValidationResult, candidate.validation);
        swap (routingState, candidateRoutingState);
        std::swap(physicalResponseIdentity,preparedResponseIdentity);
        ++routingPlanRevision;
        if(restoreAcceptedProject&&!projectGraph)
        {
            // Explicit empty-startup rollback. Null normally means retain the
            // current graph; only this muted transaction may retire it.
            outputMatrixRuntime.restore(retainedMatrices,retiredProjectMatrices,retiredProjectPreviousMatrices);
            retiredProjectGraph=std::move(spatialGraph);retiredProjectPrevious=std::move(previousSpatialGraph);
            retiredModeProcessor=setSpatialModeLocked(false,false);
            previousSpatialOutputRoutingValid=false;spatialOutputRoutingPending=false;
            spatialOutputRouter.disable();spatialGraphMix=1;spatialWarmup=0;spatialFault.store(0);
            publishedSpatialWarmupSamples.store(0);publishedSpatialLatencySamples.store(0);
            publishedSpatialPluginLatencySamples.store(0);
        }
        if(projectGraph)
        {
            if(replaceInvalidProjectGraph)
            {
                retiredProjectGraph=std::move(spatialGraph);
                spatialEnableMix=0.0f;
            }
            if(restoreAcceptedProject)
            {
                outputMatrixRuntime.restore(retainedMatrices?retainedMatrices:projectGraph->preparedOutputMatrices(),
                    retiredProjectMatrices,retiredProjectPreviousMatrices);
                retiredProjectGraph=std::move(spatialGraph);retiredProjectPrevious=std::move(previousSpatialGraph);
                adoptSpatialGraph(std::move(projectGraph));
            }
            else
            {
                const bool matricesInstalled=outputMatrixRuntime.install(projectGraph->preparedOutputMatrices(),spatialOutputRouter,
                    audioDeviceRunning.load(),retiredProjectMatrices,error);
                jassert(matricesInstalled);juce::ignoreUnused(matricesInstalled);
                previousSpatialGraph=std::move(spatialGraph);adoptSpatialGraph(std::move(projectGraph));
            }
            previousSpatialOutputRouter=spatialOutputRouter;previousSpatialOutputRoutingValid=true;
            spatialOutputRoutingPending=false;spatialOutputRouter.disable();
            spatialWarmup=restoreAcceptedProject?0:spatialGraph->warmupSamples();
            const auto& config=spatialGraph->design().configuration;

            if (!systemPresetXtc)
                retiredModeProcessor=setSpatialModeLocked(spatial::rendererUsesXtc(config),config.enabled);
            spatialGraphMix=restoreAcceptedProject?1.0f:0.0f;spatialFault.store(0);
            publishedSpatialWarmupSamples.store(spatialWarmup);
            publishedSpatialLatencySamples.store(spatialGraph->latencySamples());
            publishedSpatialPluginLatencySamples.store(spatialGraph->pluginHost()?spatialGraph->pluginHost()->latencySamples():0);
        }
    }

    // Replaced configs, completed transitions, old front-end processors,
    // uninstalled prepared objects and measurement-role shared state are
    // released/allocated after callbacks resume.
    measurementSession.setProcessorOutputConfiguration (
        std::move (candidateOutputRoles));
    error.clear();
    sendChangeMessage();
    return true;
}

BrirPlant AudioEngine::captureBrirPlant()
{
    const juce::ScopedLock lock(deviceManager.getAudioCallbackLock());
    if (outputChainProcessor.matrixCorrection()) return {};
    return BrirPlant::capture(routingState.outputChannels,outputChainProcessor.rmsCoefficients(),
                              outputChainProcessor.calibrationRmsCoefficients());
}

std::optional<InputConvolutionConfig> AudioEngine::getActiveHardwareOutputConvolution (int outputIndex)
{
    const juce::ScopedLock lock (deviceManager.getAudioCallbackLock());
    return outputChainProcessor.getActiveOutputConvolution (outputIndex);
}

bool AudioEngine::isHardwareOutputConvolutionInstalled (
    int outputIndex,
    const InputConvolutionConfig& expected,
    juce::String& error)
{
    const juce::ScopedLock lock (deviceManager.getAudioCallbackLock());
    return outputChainProcessor.isOutputConvolutionInstalled (outputIndex,
                                                               expected,
                                                               error);
}

bool AudioEngine::installSpatialGraph(std::shared_ptr<spatial::SpatialGraph> prepared,
                                     std::uint64_t revision, juce::String& error,
                                     const std::function<bool()>& shouldInstall,
                                     const std::shared_ptr<SpatialGraphCalibration>& calibration)
{
    return publishSpatialGraph(std::move(prepared), revision, error, shouldInstall, false,calibration);
}
bool AudioEngine::publishSpatialGraph(std::shared_ptr<spatial::SpatialGraph> prepared,
                                     std::uint64_t revision, juce::String& error,
                                     const std::function<bool()>& shouldInstall, bool modePublication,
                                     const std::shared_ptr<SpatialGraphCalibration>& calibration)
{
    if(measurementSession.isMeasurementWorkflowBusy()) {error="Finish measurement before changing spatial processing.";return false;}
    // Allocate/copy the queued request before entering the callback lock.
    auto request = std::make_unique<PendingSpatialMode>();
    request->kind = PendingSpatialMode::Kind::install;
    request->graph = prepared; request->routingRevision = revision;
    request->geometryRevision = xtcProcessorGeometryRevision.load();
    request->enabled = prepared && prepared->design().configuration.enabled;
    request->shouldInstall = shouldInstall;
    const auto preparedMatrices = prepared ? prepared->preparedOutputMatrices() : nullptr;
    if(prepared && prepared->design().configuration.explicitOutputRouting && !preparedMatrices)
    { error="The prepared spatial graph has no BUS1/BUS2 output matrices."; return false; }
    if (prepared && prepared->design().configuration.destination == spatial::RenderDestination::headphones
        && !prepared->design().configuration.spatialBypassed&&prepared->design().configuration.headphoneRoom.mode != 0 && !spatial::isVirtualXtc(prepared->design().configuration))
    { error="Select Headphones / Virtual speaker XTC to prepare this simulation."; return false; }
    if (!modePublication) reclaimSpatialTransition();
    if(shouldInstall && !shouldInstall()){error="Spatial request was superseded before publication.";return false;}
    std::shared_ptr<spatial::SpatialGraph> retiredDisabledGraph, retiredFaultPrevious;
    std::unique_ptr<StaticStftProcessor> retiredModeProcessor;
    spatial::OutputMatrixRuntime::Matrices retiredMatrices;
    std::shared_ptr<RmsJobState> retiredRms;
    const juce::ScopedLock lock(deviceManager.getAudioCallbackLock());
    if(measurementSession.isMeasurementWorkflowBusy()) {error="Finish measurement before changing spatial processing.";return false;}
    if (modePublication && spatialModePhase != SpatialModePhase::publishing)
    {error="The device cancelled the spatial mode publication.";return false;}
    if (!modePublication && spatialModePhase != SpatialModePhase::idle)
    { error="A spatial mode transition is still completing. Apply again shortly."; return false; }
    if (!prepared || prepared==spatialGraph || prepared==previousSpatialGraph || prepared->hasFault() || prepared->capacity() < callbackMaximumBlockSize.load()
        || prepared->design().physicalOutputs != (int)compiledRoutingPlan.outputChannels.size()
        || !prepared->matchesOutputs(compiledRoutingPlan.outputChannels)
        || std::abs(callbackSampleRate.load()-48000.0)>0.01)
    { error="Prepared spatial graph does not match device capacity."; return false; }
    if (revision != routingPlanRevision.load())
    { error="Mix changed during spatial generation. Apply again."; return false; }
    if(calibration&&(!calibration->job->ready.load(std::memory_order_acquire)
        ||calibration->job->result.error.isNotEmpty()||calibration->job->graph!=prepared
        ||calibration->source!=spatialGraph||calibration->routingRevision!=revision
        ||calibration->job->revision!=outputPlantRevision.load()
        ||calibration->sourceMatrices!=outputMatrixRuntime.accepted(false)
        ||calibration->job->matrices!=preparedMatrices||!spatialEnabled.load()
        ||prepared->design().configuration.enabled!=spatialEnabled.load()
        ||needsSpatialModeTransitionLocked(spatial::rendererUsesXtc(prepared->design().configuration),prepared->design().configuration.enabled)))
    {error="Playback changed after headphone EQ calibration. Prior filters retained; apply again.";return false;}
    if(spatialFault.load()==2 || (spatialGraph && spatialGraph->hasFault()))
    {
        retiredDisabledGraph=std::move(spatialGraph);
        retiredFaultPrevious=std::move(previousSpatialGraph);
        spatialEnableMix=0.0f;spatialGraphMix=1.0f;
    }
    if (previousSpatialGraph || (audioDeviceRunning.load() && spatialEnabled.load() && spatialGraph && spatialGraphMix < 1.0f))
    { error="A spatial transition is still completing. Apply again shortly."; return false; }
    if(outputMatrixRuntime.transitionActive())
    { error="An output-matrix transition is still completing. Apply again shortly."; return false; }
    if(!outputMatrixRuntime.canInstall(preparedMatrices,error)) return false;
    if (!modePublication && needsSpatialModeTransitionLocked(
            spatial::rendererUsesXtc(prepared->design().configuration),
            prepared->design().configuration.enabled))
    {
        queueSpatialModeLocked(std::move(request));
        error.clear(); return true;
    }
    if(!outputMatrixRuntime.install(preparedMatrices,spatialOutputRouter,audioDeviceRunning.load(),retiredMatrices,error))
        return false;
    // Raw graphs also own Input -> BUS1, which remains audible while BRIR is
    // bypassed. Keep that stream until the replacement has warmed and faded.
    if(!spatialEnabled.load() && spatialEnableMix<=0.0f
        && spatialGraph && !spatialGraph->design().configuration.rawBrirPlayback)
        retiredDisabledGraph=std::move(spatialGraph);
    previousSpatialEnabled=spatialEnabled.load();
    previousSpatialGraph = std::move(spatialGraph);
    adoptSpatialGraph(std::move(prepared));
    previousSpatialOutputRouter=spatialOutputRouter;
    previousSpatialOutputRoutingValid=true;
    spatialOutputRoutingPending=false;
    spatialOutputRouter.disable();
    spatialWarmup = spatialGraph->warmupSamples();
    if (!spatialGraph->design().sceneGraph && spatialGraph->design().configuration.rawBrirPlayback
        && spatial::rendererUsesXtc(spatialGraph->design().configuration)
        && spatialGraph->design().configuration.enabled && staticStftProcessor->hasFilters() && !xtcBypassed.load())
        spatialWarmup += staticStftProcessor->getTotalLatencySamples();
    publishedSpatialWarmupSamples.store (spatialWarmup, std::memory_order_release);
    publishedSpatialLatencySamples.store (spatialGraph->latencySamples(), std::memory_order_release);
    publishedSpatialPluginLatencySamples.store (
        spatialGraph->pluginHost() != nullptr ? spatialGraph->pluginHost()->latencySamples() : 0,
        std::memory_order_release);
    spatialGraphMix = 0.0f;
    spatialFault.store(0);
    retiredModeProcessor=setSpatialModeLocked(spatial::rendererUsesXtc(spatialGraph->design().configuration),
                                              spatialGraph->design().configuration.enabled);
    if(calibration)
    {
        retiredRms=std::move(preparedRmsSourceJob);preparedRmsSourceJob=std::move(rmsJob);rmsJob=calibration->job;
        preparedRmsSourceTarget=fixedRmsTarget;
        rmsGraph=spatialGraph.get();rmsMatrices=preparedMatrices.get();rmsXtc=nullptr;
        rmsTransitionMatrices=calibration->sourceMatrices.get();rmsRoutingRevision=rmsJob->revision;
        fixedRmsTarget=juce::Decibels::decibelsToGain((float)rmsJob->result.gainDb);
        // renderSpatialGraph expresses the retained path in this new common
        // gain's units before crossfading. Ramping a second scalar after mixing
        // raw paths creates cross terms and can greatly exceed BOTH endpoints.
        fixedRmsCurrent=fixedRmsTarget;
        preparedRmsGainSamples=0;preparedRmsGainStep=0;
        rmsInstalled=true;fixedRmsPreparationPending=false;
        inputCeilingDb.store(rmsJob->result.inputCeilingDb);recommendedInputDb.store(rmsJob->result.recommendedInputDb);inputCeilingReady.store(true);
        fixedRmsStatus="Fixed makeup: prepared with headphone EQ; playback continues through the filter transition.";
    }
    error.clear(); return true;
}
bool AudioEngine::needsSpatialModeTransitionLocked(bool speaker, bool enabled) const noexcept
{
    return spatialGraph && audioDeviceRunning.load() && !isSystemPresetMuteSettled()
        && isSpeakerModeActive() != (speaker && enabled)
        && (staticStftProcessor->hasFilters() || xtcInputGainLinear.load() != 1.0f
            || requestedXtcInputGainLinear.load() != 1.0f || bypassGainLinear.load() != 1.0f);
}

void AudioEngine::queueSpatialModeLocked(std::unique_ptr<PendingSpatialMode> request)
{
    jassert(spatialModePhase == SpatialModePhase::idle && !pendingSpatialMode);
    spatialModeRolledBack = false;
    spatialModeOrigin = { spatialGraph, outputMatrixRuntime.accepted(false), spatialEnabled.load() };
    pendingSpatialEnable.store(request->enabled ? 1 : 0);
    pendingSpatialMode = std::move(request);
    spatialModePhase = SpatialModePhase::fadingOut;
    publishedSpatialTransition.store(true);
    // This is a control-thread call. Service does not depend on a visible UI page.
    startTimer(10);
}

void AudioEngine::serviceSpatialModeTransition()
{
    std::unique_ptr<PendingSpatialMode> request;
    AcceptedSpatialState retiredOrigin;
    std::shared_ptr<spatial::SpatialGraph> rejectedGraph, rejectedPrevious;
    spatial::OutputMatrixRuntime::Matrices rejectedMatrices, rejectedPreviousMatrices;
    std::unique_ptr<StaticStftProcessor> rollbackProcessor;
    bool canPublish = false, clearOnly = false;
    {
        const juce::ScopedLock lock(deviceManager.getAudioCallbackLock());
        if (spatialModePhase == SpatialModePhase::idle)
        {
            retiredOrigin = std::move(spatialModeOrigin);
            spatialModeOrigin = {};
            return;
        }
        if ((spatialModePhase == SpatialModePhase::warming
                || (spatialModePhase == SpatialModePhase::fadingOut && spatialModeGain==0.0f && !pendingSpatialMode))
            && !spatialModeRolledBack
            && (spatialFault.load() != 0 || (spatialGraph && spatialGraph->hasFault())
                || outputMatrixRuntime.fault() == spatial::OutputMatrixRuntime::Fault::candidateFailed))
        {
            // Graph and C/D are one acceptance unit while the mode gate is zero.
            // Keep this origin even after their individual fades have finished.
            rejectedGraph=std::move(spatialGraph); rejectedPrevious=std::move(previousSpatialGraph);
            adoptSpatialGraph(spatialModeOrigin.graph);
            outputMatrixRuntime.restore(spatialModeOrigin.matrices,rejectedMatrices,rejectedPreviousMatrices);
            if(previousSpatialOutputRoutingValid) spatialOutputRouter=previousSpatialOutputRouter;
            previousSpatialOutputRoutingValid=false;
            spatialOutputRoutingPending=false; spatialModeRolledBack=true;
            spatialWarmup=spatialGraph ? spatialGraph->warmupSamples() : 0;
            spatialGraphMix=spatialGraph ? 0.0f : 1.0f;
            spatialFault.store(1); // Retain failure reporting while rewarming the valid origin.
            rollbackProcessor=setSpatialModeLocked(spatialGraph
                && spatial::rendererUsesXtc(spatialGraph->design().configuration),
                spatialModeOrigin.spatialEnabled);
            spatialModeSettleSamples=std::max(outputChainProcessor.finiteHistorySamples()+outputMatrixRuntime.finiteHistorySamples(),
                (int)std::ceil(callbackSampleRate.load()*.05));
            pendingSpatialEnable.store(spatialEnabled.load()?1:0);
            spatialModePhase=SpatialModePhase::warming;
        }
        if (spatialModeClearRequested && spatialModeGain == 0.0f && !pendingSpatialMode)
        {
            spatialModeClearRequested=false;
            spatialModePhase=SpatialModePhase::publishing; clearOnly=true;
        }
        else
        {
            if (spatialModePhase != SpatialModePhase::fadingOut || !pendingSpatialMode
                || (audioDeviceRunning.load() && spatialModeGain > 0.0f)) return;
            request = std::move(pendingSpatialMode);
        }
        spatialModePhase = SpatialModePhase::publishing;
        canPublish = request && request->routingRevision == routingPlanRevision.load()
            && request->geometryRevision == xtcProcessorGeometryRevision.load()
            && request->graph && !request->graph->hasFault()
            && request->graph->matchesOutputs(compiledRoutingPlan.outputChannels)
            && !measurementSession.isMeasurementWorkflowBusy();
    }
    // A retained predicate can reference a cancelled UI generation. Never call
    // it (or destroy it/graphs) in the callback or while holding its lock.
    canPublish = canPublish && (!request->shouldInstall || request->shouldInstall());
    bool installed = false;
    juce::String error;
    std::unique_ptr<StaticStftProcessor> retiredProcessor;
    if (canPublish && request->kind == PendingSpatialMode::Kind::install)
        installed = publishSpatialGraph(request->graph, request->routingRevision, error,
                                        request->shouldInstall, true);
    else if (canPublish)
    {
        const juce::ScopedLock lock(deviceManager.getAudioCallbackLock());
        if (spatialModePhase==SpatialModePhase::publishing && request->graph == spatialGraph
            && request->routingRevision == routingPlanRevision.load()
            && request->geometryRevision == xtcProcessorGeometryRevision.load())
        {
            if (request->kind == PendingSpatialMode::Kind::reuse)
                spatialGraph->setUpmixBypassed(request->upmixBypassed);
            retiredProcessor = setSpatialModeLocked(speakerModeSelected.load(), request->enabled);
            installed = true;
        }
    }
    const bool didClear = clearOnly || spatialModeClearRequested;
    if (didClear)
    {
        clearFilters(); // Publishing phase: still zero, destruction is control-thread only.
        spatialModeClearRequested=false;
    }
    {
        const juce::ScopedLock lock(deviceManager.getAudioCallbackLock());
        if(spatialModePhase != SpatialModePhase::publishing) return; // A device lifecycle cancelled it.
        // Publication never runs at a nonzero mode gain. On cancellation the
        // outgoing generation has not been touched: simply fade it back up.
        spatialModePhase = installed || didClear ? SpatialModePhase::warming : SpatialModePhase::fadingIn;
        pendingSpatialEnable.store(spatialEnabled.load() ? 1 : 0);
        spatialModeSettleSamples = std::max(outputChainProcessor.finiteHistorySamples()+outputMatrixRuntime.finiteHistorySamples(),
            (int)std::ceil(callbackSampleRate.load() * .05));
        if (!audioDeviceRunning.load())
        {
            spatialModePhase = SpatialModePhase::idle; spatialModeGain = 1.0f;
            pendingSpatialEnable.store(-1);
        }
    }
}

void AudioEngine::cancelSpatialModeForDevice()
{
    // Stopped/paused lifecycle only. Restore the last accepted complete plan;
    // queued requests and rejected owners are destroyed here, never on callback.
    auto cancelled=std::move(pendingSpatialMode);
    auto origin=std::move(spatialModeOrigin);
    std::shared_ptr<spatial::SpatialGraph> rejected, previous;
    spatial::OutputMatrixRuntime::Matrices currentMatrices, previousMatrices;
    std::unique_ptr<StaticStftProcessor> retiredProcessor;
    if (spatialModePhase != SpatialModePhase::idle && origin.graph)
    {
        rejected=std::move(spatialGraph);previous=std::move(previousSpatialGraph);
        adoptSpatialGraph(origin.graph);
        outputMatrixRuntime.restore(origin.matrices,currentMatrices,previousMatrices);
        if(previousSpatialOutputRoutingValid)spatialOutputRouter=previousSpatialOutputRouter;
        previousSpatialOutputRoutingValid=false;spatialOutputRoutingPending=false;
        retiredProcessor=setSpatialModeLocked(spatial::rendererUsesXtc(origin.graph->design().configuration),origin.spatialEnabled);
        spatialGraphMix=1.0f;spatialWarmup=0;spatialFault.store(0);
    }
    spatialModeOrigin={};spatialModePhase=SpatialModePhase::idle;
    spatialModeGain=1.0f;pendingSpatialEnable.store(-1);spatialModeRolledBack=false;
    publishedSpatialTransition.store(false);
    if(spatialModeClearRequested){spatialModeClearRequested=false;clearFilters();}
}

void AudioEngine::applySpatialModeFade(juce::AudioBuffer<float>& output, int samples) noexcept
{
    if (spatialModePhase == SpatialModePhase::idle) return;
    if (spatialModePhase == SpatialModePhase::fadingIn && !spatialModeRolledBack
        && (spatialFault.load()!=0 || (spatialGraph && spatialGraph->hasFault())
            || outputMatrixRuntime.fault()==spatial::OutputMatrixRuntime::Fault::candidateFailed))
        spatialModePhase=SpatialModePhase::fadingOut;
    if (spatialModePhase == SpatialModePhase::warming)
    {
        const auto enableTarget = spatialEnabled.load() ? 1.0f : 0.0f;
        const bool ready = spatialGraph && !spatialGraph->hasFault() && spatialWarmup == 0
            && spatialGraphMix >= 1.0f && std::abs(spatialEnableMix-enableTarget) < .00001f
            && !outputMatrixRuntime.transitionActive() && outputMatrixRuntime.warmupSamplesRemaining() == 0
            && outputMatrixRuntime.fault() != spatial::OutputMatrixRuntime::Fault::candidateFailed
            && (spatialGraph->design().sceneGraph || (spatialAuxiliaryDelayMix >= 1.0f
            && (!isSpeakerModeActive() || (!staticFilterTransitionActive && staticStftProcessor->isPathSettled()))));
        if (ready)
        {
            spatialModeSettleSamples = std::max(0, spatialModeSettleSamples-samples);
            if (spatialModeSettleSamples == 0) spatialModePhase = SpatialModePhase::fadingIn;
        }
    }
    const auto step = 1.0f/(float)juce::jmax(1.0,callbackSampleRate.load()*.05);
    for (int n=0;n<samples;++n)
    {
        if (spatialModePhase == SpatialModePhase::fadingOut)
            spatialModeGain = std::max(0.0f, spatialModeGain-step);
        else if (spatialModePhase == SpatialModePhase::fadingIn)
            spatialModeGain = std::min(1.0f, spatialModeGain+step);
        for (int c=0;c<output.getNumChannels();++c)
            output.setSample(c,n,output.getSample(c,n)*spatialModeGain);
    }
    if (spatialModePhase == SpatialModePhase::fadingIn && spatialModeGain >= 1.0f)
    {
        spatialModePhase = SpatialModePhase::idle;
        pendingSpatialEnable.store(-1);
        // Retained graph/matrix ownership is reclaimed by the control thread.
    }
    publishedSpatialTransition.store(spatialModePhase != SpatialModePhase::idle
        || (previousSpatialGraph && spatialGraphMix < 1.0f));
}

// Control-thread publication: dormant XTC owns no audio history or pending fade.
// Return retired storage so callers release it after unlocking the callback.
std::unique_ptr<StaticStftProcessor> AudioEngine::setSpatialModeLocked (bool speaker, bool enabled) noexcept
{
    const bool wasActive=isSpeakerModeActive();
    speakerModeSelected.store(speaker);
    spatialEnabled.store(enabled);
    if(spatialGraph&&spatialGraph->design().sceneGraph)
    {
        auto retired=cancelStaticFilterTransitionLocked(true);
        staticStftProcessor->configureBypassForStagedInstall(true);
        staticXtcBypassSettled.store(true);
        return retired;
    }
    if (wasActive==isSpeakerModeActive()) return {};
    auto retired=cancelStaticFilterTransitionLocked(true);
    staticStftProcessor->configureBypassForStagedInstall(true);
    const bool bypass=!isSpeakerModeActive() || xtcBypassed.load();
    if (!bypass) staticStftProcessor->setBypassed(false); // Fresh-history warmup on the next callback.
    staticXtcBypassSettled.store(bypass);
    return retired;
}
bool AudioEngine::disableSpatialGraph() noexcept
{
    if(measurementSession.isMeasurementWorkflowBusy())return false;
    reclaimSpatialTransition();
    auto request = std::make_unique<PendingSpatialMode>();
    std::unique_ptr<StaticStftProcessor> retired;
    {
        const juce::ScopedLock lock(deviceManager.getAudioCallbackLock());
        if(measurementSession.isMeasurementWorkflowBusy()) return false;
        if (spatialModePhase != SpatialModePhase::idle)
            return pendingSpatialEnable.load() == 0; // Idempotent disable only.
        if (needsSpatialModeTransitionLocked(speakerModeSelected.load(), false))
        {
            request->graph=spatialGraph; request->routingRevision=routingPlanRevision.load();
            request->geometryRevision=xtcProcessorGeometryRevision.load();
            queueSpatialModeLocked(std::move(request));
        }
        else retired=setSpatialModeLocked(speakerModeSelected.load(),false);
    }
    return true;
}
bool AudioEngine::reuseSpatialGraph(const std::shared_ptr<spatial::SpatialGraph>& expected,std::uint64_t revision,
                                   bool enabled,bool upmixBypassed,juce::String& error)
{
    if(measurementSession.isMeasurementWorkflowBusy())
    {error="Finish measurement before changing spatial processing.";return false;}
    reclaimSpatialTransition();
    auto request = std::make_unique<PendingSpatialMode>();
    request->kind=PendingSpatialMode::Kind::reuse; request->graph=expected;
    request->enabled=enabled; request->upmixBypassed=upmixBypassed;
    request->routingRevision=revision; request->geometryRevision=xtcProcessorGeometryRevision.load();
    std::unique_ptr<StaticStftProcessor> retiredModeProcessor;
    const juce::ScopedLock lock(deviceManager.getAudioCallbackLock());
    if (spatialModePhase != SpatialModePhase::idle)
    {error="A spatial mode transition is still completing. Apply again shortly.";return false;}
    if(measurementSession.isMeasurementWorkflowBusy())
    {error="Finish measurement before changing spatial processing.";return false;}
    if(!expected || expected!=spatialGraph || previousSpatialGraph || outputMatrixRuntime.transitionActive()
        || revision!=routingPlanRevision.load() || expected->hasFault() || spatialFault.load()!=0
        || expected->design().physicalOutputs!=(int)compiledRoutingPlan.outputChannels.size()
        || !expected->matchesOutputs(compiledRoutingPlan.outputChannels)
        || !expected->design().configuration.rawBrirPlayback
        || (enabled && !expected->design().sceneGraph && expected->design().binaural.empty())
        || expected->capacity()<callbackMaximumBlockSize.load() || std::abs(callbackSampleRate.load()-48000.0)>.01)
    {error="Installed spatial generation is not ready for reuse.";return false;}
    if (needsSpatialModeTransitionLocked(spatial::rendererUsesXtc(expected->design().configuration),enabled))
    {
        queueSpatialModeLocked(std::move(request)); error.clear(); return true;
    }
    expected->setUpmixBypassed(upmixBypassed);
    retiredModeProcessor=setSpatialModeLocked(spatial::rendererUsesXtc(expected->design().configuration),enabled);
    // Existing 50 ms enable fade and input-stage fade consume these flags.
    // Do not reset convolution history or restart warm-up.
    error.clear();return true;
}
bool AudioEngine::installOutputRouting(const spatial::SpatialConfiguration& configuration,std::uint64_t revision,juce::String& error)
{
    if(measurementSession.isMeasurementWorkflowBusy()){error="Finish measurement before changing output routing.";return false;}
    auto prepared=std::make_shared<spatial::PreparedOutputMatrices>();
    if(!prepared->prepare(configuration,(int)getRoutingState().outputChannels.size(),
                          callbackMaximumBlockSize.load(),error))return false;
    return installPreparedOutputRouting(std::move(prepared),revision,error);
}
bool AudioEngine::installPreparedOutputRouting(std::shared_ptr<spatial::PreparedOutputMatrices> prepared,
                                                std::uint64_t revision,juce::String& error)
{
    if(measurementSession.isMeasurementWorkflowBusy()){error="Finish measurement before changing output routing.";return false;}
    reclaimSpatialTransition();
    spatial::OutputMatrixRuntime::Matrices retiredMatrices;
    const juce::ScopedLock lock(deviceManager.getAudioCallbackLock());
    if(spatialModePhase != SpatialModePhase::idle)
    {error="A spatial mode transition is still completing. Apply again shortly.";return false;}
    if(revision!=routingPlanRevision.load()){error="Outputs changed while preparing the routing matrices. Apply again.";return false;}
    if(!prepared || prepared->hasFault() || prepared->output().getNumChannels()!=(int)compiledRoutingPlan.outputChannels.size()
        || prepared->output().getNumSamples()<callbackMaximumBlockSize.load())
    {error="Prepared output matrices do not match the current device capacity.";return false;}
    if(previousSpatialGraph && spatialGraphMix<1.0f)
    {error="A spatial transition is still completing. Apply again shortly.";return false;}
    if(spatialGraph&&spatialGraph->design().sceneGraph
        &&(!prepared->filters()||!spatial::sceneEndpointIdentity(prepared->configuration(),*prepared->filters(),spatialGraph->design().physicalOutputs)))
    {error="Scene output changes require a complete Renderer generation.";return false;}
    if(!outputMatrixRuntime.install(prepared,spatialOutputRouter,audioDeviceRunning.load(),retiredMatrices,error))
        return false;
    spatialOutputRouter.disable();
    spatialOutputRoutingPending=false;
    error.clear();return true;
}
std::shared_ptr<spatial::SpatialGraph> AudioEngine::getSpatialGraph()
{
    const juce::ScopedLock lock(deviceManager.getAudioCallbackLock());
    return pendingSpatialMode && pendingSpatialMode->kind == PendingSpatialMode::Kind::install
        ? pendingSpatialMode->graph : spatialGraph;
}
AudioEngine::AcceptedSpatialState AudioEngine::getAcceptedSpatialState()
{
    const juce::ScopedLock lock(deviceManager.getAudioCallbackLock());
    if (spatialModePhase != SpatialModePhase::idle) return spatialModeOrigin;
    const bool graphPending = previousSpatialGraph && spatialGraphMix < 1.0f;
    return {graphPending ? previousSpatialGraph : spatialGraph,
            outputMatrixRuntime.accepted(graphPending), graphPending?previousSpatialEnabled:spatialEnabled.load()};
}
void AudioEngine::reclaimSpatialTransition()
{
    serviceSpatialModeTransition();
    std::shared_ptr<spatial::SpatialGraph> retired;
    std::unique_ptr<StaticStftProcessor> retiredModeProcessor;
    std::shared_ptr<spatial::PreparedOutputMatrices> retiredMatrices;
    std::shared_ptr<spatial::PreparedOutputMatrices> completedMatrices;
    std::shared_ptr<RmsJobState> retiredRms,completedRmsSource;
    {
        const juce::ScopedLock lock(deviceManager.getAudioCallbackLock());
        if (spatialModePhase != SpatialModePhase::idle) return;
        if (spatialFault.load()==1 && spatialGraphMix < 1.0f)
        {
            retired=std::move(spatialGraph);adoptSpatialGraph(std::move(previousSpatialGraph));
            if(previousSpatialOutputRoutingValid)spatialOutputRouter=previousSpatialOutputRouter;
            retiredMatrices=outputMatrixRuntime.rollback(spatialOutputRouter,false);
            previousSpatialOutputRoutingValid=false;spatialOutputRoutingPending=false;
            spatialGraphMix=1.0f;spatialWarmup=0;
            if(preparedRmsSourceJob&&preparedRmsSourceJob->graph==spatialGraph
                &&preparedRmsSourceJob->matrices==outputMatrixRuntime.accepted(false)
                &&preparedRmsSourceJob->revision==outputPlantRevision.load())
            {
                retiredRms=std::move(rmsJob);rmsJob=std::move(preparedRmsSourceJob);
                rmsGraph=spatialGraph.get();rmsMatrices=rmsJob->matrices.get();rmsXtc=rmsJob->xtc.get();rmsRoutingRevision=rmsJob->revision;
                rmsTransitionMatrices=nullptr;fixedRmsTarget=fixedRmsCurrent=preparedRmsSourceTarget;
                preparedRmsGainSamples=0;rmsInstalled=true;fixedRmsPreparationPending=false;
                inputCeilingDb.store(rmsJob->result.inputCeilingDb);recommendedInputDb.store(rmsJob->result.recommendedInputDb);inputCeilingReady.store(true);
                fixedRmsStatus="Fixed makeup: retained previous headphone EQ calibration after candidate failure.";
            }
            retiredModeProcessor=setSpatialModeLocked(
                spatialGraph && spatial::rendererUsesXtc(spatialGraph->design().configuration),
                spatialGraph && previousSpatialEnabled);
        }
        else if(outputMatrixRuntime.fault()==spatial::OutputMatrixRuntime::Fault::candidateFailed)
        {
            retiredMatrices=outputMatrixRuntime.rollback(spatialOutputRouter,true);
        }
        else if (previousSpatialGraph && (spatialGraphMix >= 1.0f
            || (!spatialEnabled.load() && spatialEnableMix<=0.0f
                && !previousSpatialGraph->design().configuration.rawBrirPlayback)
            || !audioDeviceRunning.load()))
        {
            retired = std::move(previousSpatialGraph);
            previousSpatialOutputRoutingValid=false;
        }
        if(!previousSpatialGraph)
        {
            // A rollback's rejected generation is already in retiredMatrices.
            // Reclaim must not destroy it while the callback lock is held.
            completedMatrices=outputMatrixRuntime.reclaim(false);
            completedRmsSource=std::move(preparedRmsSourceJob);
        }
    }
} // Last ownership/destruction occurs outside callback lock.
void AudioEngine::renderSpatialGraph(const juce::AudioBuffer<float>& source,int samples,bool decodedInput) noexcept
{
    spatialOutputBuffer.clear();
    spatialUpmixBuffer.clear();
    spatialDelayedOriginalBuffer.clear();
    if (!spatialGraph || spatialFault.load()==2) return;
    const bool topologyMatches = spatialGraph->matchesOutputs(compiledRoutingPlan.outputChannels);
    if (!topologyMatches) { spatialFault.store(2); return; }
    const auto* decodedScene=decodedInput&&isUsingVirtualAvrInput()?virtualAvrInput.sceneSamples():nullptr;
    const bool currentOk = spatialGraph->process(source,samples,decodedScene);
    if(currentOk)
        if(const auto* frame=spatialGraph->liveSources())publishLiveSources(*frame,true);
    const bool objectInput=decodedScene && std::any_of(decodedScene,decodedScene+samples,[](const auto& f){return f.objects;});
    const bool oldOk = previousSpatialGraph && (!objectInput || previousSpatialGraph->design().sceneGraph)
                    && previousSpatialGraph->matchesOutputs(compiledRoutingPlan.outputChannels)
                    && previousSpatialGraph->process(source,samples,decodedScene);
    if (!currentOk) spatialFault.store(1);
    if(!currentOk&&previousSpatialOutputRoutingValid&&previousSpatialGraph
        &&previousSpatialOutputRouter.isEnabled()==spatialOutputRouter.isEnabled())
    {
        spatialOutputRouter=previousSpatialOutputRouter;
        spatialOutputRoutingPending=false;
    }
    const float step = 1.0f / (float)juce::jmax(1.0,callbackSampleRate.load()*0.05);
    auto mix = spatialGraphMix;
    // A prepared EQ replacement already owns its exact common calibration.
    // Normalize each generation independently, then crossfade, while retaining
    // one downstream RMS scalar for every endpoint including SUB/TR. Keep the
    // fallback raw on candidate failure: the callback's existing rollback then
    // applies the retained source scalar, without a second rescaling.
    const bool preparedCalibration=currentOk&&previousSpatialGraph&&preparedRmsSourceJob
        &&preparedRmsSourceJob->graph==previousSpatialGraph&&rmsGraph==spatialGraph.get()
        &&std::isfinite(preparedRmsSourceTarget)&&preparedRmsSourceTarget>0
        &&std::isfinite(fixedRmsTarget)&&fixedRmsTarget>0;
    const float oldGainScale=preparedCalibration?preparedRmsSourceTarget/fixedRmsTarget:1.f;
    const int channels = juce::jmin(spatialOutputBuffer.getNumChannels(),spatialGraph->output().getNumChannels());
    const bool explicitRouting=spatialGraph->design().configuration.explicitOutputRouting;
    std::array<int,32> oldChannels{};
    for(int c=0;c<32;++c)oldChannels[(size_t)c]=c;
    if(previousSpatialGraph && explicitRouting!=previousSpatialGraph->design().configuration.explicitOutputRouting)
    {
        oldChannels.fill(-1);
        // Normalize ear identities when crossing between an exact old archive
        // (hardware-bound ears) and the new hardware-independent ear pair.
        const auto& legacy=explicitRouting?previousSpatialGraph:spatialGraph;
        for(int ear=0;ear<2;++ear)
        {
            const auto output=legacy->earOutputIndices()[(size_t)ear];
            if(output>=0&&output<32)oldChannels[(size_t)(explicitRouting?ear:output)]=explicitRouting?output:ear;
        }
    }
    for (int n=0;n<samples;++n)
    {
        if (currentOk && spatialWarmup==0)
        {
            if(spatialOutputRoutingPending)
            {
                spatialOutputRouter.install(pendingSpatialOutputRouting,true);
                spatialOutputRoutingPending=false;
            }
            mix=juce::jmin(1.0f,mix+step);
        }
        for (int c=0;c<channels;++c)
        {
            const float now = currentOk ? spatialGraph->output().getSample(c,n) : 0.0f;
            const int oldChannel=oldChannels[(size_t)c];
            const float old = oldOk && oldChannel>=0 && oldChannel<previousSpatialGraph->output().getNumChannels()
                ? previousSpatialGraph->output().getSample(oldChannel,n) : 0.0f;
            spatialOutputBuffer.setSample(c,n,previousSpatialGraph ? (currentOk ? old*oldGainScale*(1-mix)+now*mix : old) : now);
        }
        for(int c=0;c<juce::jmin(2,spatialUpmixBuffer.getNumChannels());++c)
        {
            const float now=currentOk&&c<spatialGraph->upmixOutput().getNumChannels()
                ?spatialGraph->upmixOutput().getSample(c,n):0.0f;
            const float old=oldOk&&c<previousSpatialGraph->upmixOutput().getNumChannels()
                ?previousSpatialGraph->upmixOutput().getSample(c,n):0.0f;
            spatialUpmixBuffer.setSample(c,n,previousSpatialGraph?(currentOk?old*oldGainScale*(1-mix)+now*mix:old):now);
        }
        for(int c=0;c<maximumProcessorInputChannels;++c)
        {
            const float now=currentOk&&c<spatialGraph->originalInputs().getNumChannels()?spatialGraph->originalInputs().getSample(c,n):0.0f;
            const float old=oldOk&&c<previousSpatialGraph->originalInputs().getNumChannels()?previousSpatialGraph->originalInputs().getSample(c,n):0.0f;
            spatialDelayedOriginalBuffer.setSample(c,n,previousSpatialGraph?(currentOk?old*oldGainScale*(1-mix)+now*mix:old):now);
        }
        if(spatialWarmup>0)--spatialWarmup;
    }
    spatialGraphMix=mix;
    publishedSpatialWarmupSamples.store (spatialWarmup, std::memory_order_release);
    const auto& design=spatialGraph->design();
    const auto& stats=spatialGraph->stageDiagnostics();
    for(size_t i=0;i<stats.size();++i)
    {
        auto& stage=publishedStages[i];const auto& value=stats[i];
        stage.state.store(!currentOk?3:((i>0&&!spatialEnabled.load())?0:(spatialWarmup>0&&value.state==1?2:value.state)));
        stage.latencySamples.store(value.latencySamples);stage.processMs.store(value.processMs);stage.peakDb.store(value.peakDb);
    }
    publishedSpatialReference.store(design.referenceDelaySamples);
    appliedBrirTrim.store(design.appliedBrirTrimSamples);appliedTargetTrim.store(design.appliedTargetTrimSamples);
    suggestedBrirTrim.store(design.suggestedBrirTrimSamples);suggestedTargetTrim.store(design.suggestedTargetTrimSamples);
    publishedSpatialGain.store(design.appliedGainDb);
    publishedSpatialHeadroom.store(design.hasGainEstimate?-design.estimatedPeakGainDb-design.appliedGainDb:0);
    publishedSpatialTransition.store(spatialModePhase != SpatialModePhase::idle
        || (previousSpatialGraph&&spatialGraphMix<1.0f));
}

void AudioEngine::reclaimCompletedRoutingTransitions()
{
    reclaimSpatialTransition();
    completedOutputRuntimeReclamation.clear();
    size_t outputRuntimeCount = 0;
    {
        const juce::ScopedLock lock (deviceManager.getAudioCallbackLock());
        outputRuntimeCount =
            outputChainProcessor.getPreparedOutputRuntimeCount();
    }

    if (completedOutputRuntimeReclamation.capacity() < outputRuntimeCount)
        completedOutputRuntimeReclamation.reserve (outputRuntimeCount);
    std::unique_ptr<RoutingFrontEndRuntime> retiredFrontEnd;
    {
        const juce::ScopedLock lock (deviceManager.getAudioCallbackLock());
        outputChainProcessor.takeCompletedOutputRuntimeTransitions (
            completedOutputRuntimeReclamation,
            ! audioDeviceRunning.load (std::memory_order_acquire));
        if (fadingFrontEndRuntime != nullptr
            && (! audioDeviceRunning.load (std::memory_order_acquire)
                || routingFrontEndTransitionMix >= 0.999999f))
            retiredFrontEnd = std::move (fadingFrontEndRuntime);
    }
    // Both containers intentionally destruct after callbacks can resume.
    completedOutputRuntimeReclamation.clear();
}

void AudioEngine::ensureRoutingStateMatchesCurrentDevice()
{
    refreshOutputTransport();
    const auto topology = getOutputTopologyIdentifier();
    if(topology != lastOutputTopologyIdentifier) {
        if(playbackOutputManaged.load()){setPlaybackOutputHeld(true);playbackOutputRevalidation.store(true);}
        if(lastOutputTopologyIdentifier.isNotEmpty()) ++outputPlantRevision;
        lastOutputTopologyIdentifier = topology;
        sendChangeMessage();
    }
    if (! deviceRecovery.isAudioAllowed()) return;
    auto activeInputCount = 0;
    auto activeOutputCount = 0;
    auto restartPrimaryCallback = false;
    {
        const juce::ScopedLock lock (deviceManager.getAudioCallbackLock());
        activeInputCount = getActiveInputChannelCount();
        activeOutputCount = getActiveOutputChannelCount();

        // Buffer-size / sample-rate changes restart the device but do not require
        // a routing recompile while active channel counts remain unchanged.
        if (activeInputCount <= 0 && activeOutputCount <= 0)
            return;

        if (compiledRoutingPlan.activeInputCount == activeInputCount
            && compiledRoutingPlan.activeOutputCount == activeOutputCount)
            return;

        restartPrimaryCallback =
            audioDeviceRunning.load (std::memory_order_acquire);
    }

    // A topology change owns a lifecycle boundary. Never resize buffers, load
    // FIR files or rebuild processors while merely holding the callback lock.
    // If audio is running, unregister first; re-registration invokes the normal
    // stopped-device prepare path with the newly compiled plan.
    if (restartPrimaryCallback)
        deviceManager.removeAudioCallback (this);

    {
        const juce::ScopedLock lock (deviceManager.getAudioCallbackLock());
        recompileRoutingPlan (routingState);
        if (! restartPrimaryCallback)
            syncRuntimeStateToRouting();
    }

    if (restartPrimaryCallback)
        deviceManager.addAudioCallback (this);
    sendChangeMessage();
}

bool AudioEngine::hasActiveFilters() noexcept
{
    const juce::ScopedLock lock (deviceManager.getAudioCallbackLock());
    return staticStftProcessor->hasFilters();
}

void AudioEngine::setXtcBypassed (bool shouldBypass)
{
    const auto effectiveBypass =
        shouldBypass;
    std::unique_ptr<StaticStftProcessor> retiredTransitionProcessor;
    {
        const juce::ScopedLock lock (deviceManager.getAudioCallbackLock());
        xtcBypassed.store (effectiveBypass, std::memory_order_release);
        staticXtcBypassSettled.store (false, std::memory_order_release);
        if (!isSpeakerModeActive()||(spatialGraph&&spatialGraph->design().sceneGraph))
        {
            retiredTransitionProcessor=cancelStaticFilterTransitionLocked(true);
            staticStftProcessor->configureBypassForStagedInstall(true);
            staticXtcBypassSettled.store(true);
        }
        else if (effectiveBypass)
        {
            const auto audibleTransitionHasStarted =
                staticFilterTransitionActive
                && staticStftTransitionOldProcessor != nullptr
                && (staticFilterTransitionMix > 0.0f
                    || staticFilterTransitionFadeRemainingSamples > 0);
            if (audibleTransitionHasStarted)
            {
                // Removing a target that is already part of the audible mix
                // would create a discontinuity. Finish the bounded old-to-new
                // fade, then let the installed target perform its normal
                // processed-to-direct bypass fade.
                staticFilterTransitionBypassPending = true;
                staticStftProcessor->setBypassed (false);
                staticStftTransitionOldProcessor->setBypassed (false);
            }
            else
            {
                // A warming target has not contributed an audible sample and
                // can still be cancelled without changing the output.
                retiredTransitionProcessor =
                    cancelStaticFilterTransitionLocked (true);
                staticStftProcessor->setBypassed (true);
            }
        }
        else
        {
            staticFilterTransitionBypassPending = false;
            staticStftProcessor->setBypassed (false);
            if (staticFilterTransitionActive
                && staticStftTransitionOldProcessor != nullptr)
                staticStftTransitionOldProcessor->setBypassed (false);
        }
    }
    retiredTransitionProcessor.reset();
    sendChangeMessage();
}

bool AudioEngine::isXtcBypassed() const noexcept
{
    return !isSpeakerModeActive() || xtcBypassed.load (std::memory_order_acquire);
}

bool AudioEngine::isStaticXtcBypassSettled() const noexcept
{
    return !isSpeakerModeActive() || (xtcBypassed.load (std::memory_order_acquire)
        && (staticXtcBypassSettled.load (std::memory_order_acquire)
            || ! audioDeviceRunning.load (std::memory_order_acquire)
            || isSpeakerOutputSuppressed()
            || isSystemPresetMuteSettled()));
}

bool AudioEngine::isXtcInputHeadroomUnsafe() const noexcept
{
    return xtc_mode::exceedsRecommendedXtcInputGain (
        xtcInputGainDb.load (std::memory_order_acquire),
        hasRecommendedXtcInputGain.load (std::memory_order_acquire),
        recommendedXtcInputGainDb.load (std::memory_order_acquire));
}

std::optional<float>
AudioEngine::getActiveRecommendedXtcInputGainDb() const noexcept
{
    if (! hasRecommendedXtcInputGain.load (std::memory_order_acquire))
        return std::nullopt;

    return recommendedXtcInputGainDb.load (std::memory_order_acquire);
}

const RoutingValidationResult& AudioEngine::getRoutingValidationResult() const noexcept
{
    return routingValidationResult;
}

RealtimeAudioDiagnostics AudioEngine::getRealtimeAudioDiagnostics() const noexcept
{
    RealtimeAudioDiagnostics diagnostics;
    diagnostics.nonFiniteInputSamples = recentNonFiniteInputSamples.load (std::memory_order_acquire);
    diagnostics.protectedOutputSamples = recentProtectedOutputSamples.load (std::memory_order_acquire);
    diagnostics.nonFiniteOutputSamples = recentNonFiniteOutputSamples.load (std::memory_order_acquire);
    diagnostics.inputPeakDb = recentInputPeakDb.load (std::memory_order_acquire);
    diagnostics.programBusPeakDb = recentProgramBusPeakDb.load (std::memory_order_acquire);
    diagnostics.postXtcPeakDb = recentPostXtcPeakDb.load (std::memory_order_acquire);
    diagnostics.renderedOutputPeakDb = recentRenderedOutputPeakDb.load (std::memory_order_acquire);
    diagnostics.audioRunning = audioDeviceRunning.load (std::memory_order_acquire);
    diagnostics.outputRateReady = requiredOutputSampleRateActive.load (std::memory_order_acquire);
    diagnostics.programSuppressed = isSpeakerOutputSuppressed() || isPlaybackOutputHeld();
    diagnostics.playbackOutputHeld=isPlaybackOutputHeld();
    diagnostics.callbackCount = completedCallbackCount.load (std::memory_order_acquire);
    diagnostics.primaryDevicePeakDb = diagnostics.audioRunning
        ? recentPrimaryDevicePeakDb.load (std::memory_order_acquire) : -160.0f;
    diagnostics.callbackDurationMs = recentCallbackDurationMs.load (std::memory_order_acquire);
    diagnostics.callbackMaximumMs=maximumCallbackDurationMs.load(std::memory_order_relaxed);
    diagnostics.callbackLateCount=lateCallbackCount.load(std::memory_order_relaxed);
    diagnostics.sceneWorkers=sceneWorkers.load(std::memory_order_relaxed);
    diagnostics.sceneWorkerSubmitted=sceneWorkerSubmitted.load(std::memory_order_relaxed);
    diagnostics.sceneWorkerConsumed=sceneWorkerConsumed.load(std::memory_order_relaxed);
    diagnostics.sceneWorkerFallback=sceneWorkerFallback.load(std::memory_order_relaxed);
    diagnostics.callbackBudgetMs = recentCallbackBudgetMs.load (std::memory_order_acquire);
    diagnostics.sampleRateHz = callbackSampleRate.load (std::memory_order_acquire);
    diagnostics.callbackLate = recentCallbackLate.load (std::memory_order_acquire);
    diagnostics.commonPresentationFrames = commonOutputPresentationFrames.load (std::memory_order_acquire);
    diagnostics.primaryTransportDelayFrames = publishedPrimaryTransportDelayFrames.load (std::memory_order_acquire);
    diagnostics.spatialWarmupSamples = publishedSpatialWarmupSamples.load (std::memory_order_acquire);
    diagnostics.spatialLatencySamples = publishedSpatialLatencySamples.load (std::memory_order_acquire);
    diagnostics.spatialPluginLatencySamples = publishedSpatialPluginLatencySamples.load (std::memory_order_acquire);
    diagnostics.unifiedScene=publishedUnifiedScene.load(std::memory_order_acquire);
    for(size_t i=0;i<diagnostics.stages.size();++i)
    {
        const auto& s=publishedStages[i];auto& d=diagnostics.stages[i];
        d.state=s.state.load();d.latencySamples=s.latencySamples.load();d.processMs=s.processMs.load();d.peakDb=s.peakDb.load();
    }
    diagnostics.spatialReferenceSamples=publishedSpatialReference.load();
    diagnostics.spatialFaultCode=spatialFault.load();
    diagnostics.outputMatrixFaultCode=(int)outputMatrixRuntime.fault();
    diagnostics.outputMatrixWarmupSamples=publishedMatrixWarmup.load();
    diagnostics.appliedBrirTrimSamples=appliedBrirTrim.load();diagnostics.appliedTargetTrimSamples=appliedTargetTrim.load();
    diagnostics.suggestedBrirTrimSamples=suggestedBrirTrim.load();diagnostics.suggestedTargetTrimSamples=suggestedTargetTrim.load();
    diagnostics.spatialGainDb=publishedSpatialGain.load();diagnostics.spatialHeadroomDb=publishedSpatialHeadroom.load();
    diagnostics.spatialTransitionActive=publishedSpatialTransition.load();
    diagnostics.loopbackActive=isUsingWasapiInput();
    diagnostics.loopbackBufferedMs=loopbackCapture.bufferFillMs();diagnostics.loopbackTargetMs=loopbackCapture.targetLatencyMs();
    diagnostics.transportHistoryResets = transportHistoryResetCount.load (std::memory_order_acquire);
    diagnostics.transportHistoryPreserves = transportHistoryPreserveCount.load (std::memory_order_acquire);
    diagnostics.transportCallbackEpochResets = transportCallbackEpochResetCount.load (std::memory_order_acquire);
    diagnostics.lastTransportCallbackEpochMs = lastTransportCallbackEpochMs.load (std::memory_order_acquire);
    for (int attempt=0;attempt<3;++attempt)
    {
        const auto before = transportEventSequence.load (std::memory_order_seq_cst);
        if ((before & 1u) != 0) continue;
        const auto snapshot_lastTransportChangeMs = lastTransportChangeMs.load (std::memory_order_seq_cst);
        const auto snapshot_lastPrimaryBufferFrames = lastPrimaryBufferFrames.load (std::memory_order_seq_cst);
        const auto snapshot_lastPrimaryDriverLatencyFrames = lastPrimaryDriverLatencyFrames.load (std::memory_order_seq_cst);
        const auto snapshot_lastLargestBufferFrames = lastLargestBufferFrames.load (std::memory_order_seq_cst);
        const auto snapshot_lastLargestDriverLatencyFrames = lastLargestDriverLatencyFrames.load (std::memory_order_seq_cst);
        const auto snapshot_lastPresentationBeforeFrames = lastPresentationBeforeFrames.load (std::memory_order_seq_cst);
        const auto snapshot_lastPresentationAfterFrames = lastPresentationAfterFrames.load (std::memory_order_seq_cst);
        const auto snapshot_lastPrimaryDelayBeforeFrames = lastPrimaryDelayBeforeFrames.load (std::memory_order_seq_cst);
        const auto snapshot_lastPrimaryDelayAfterFrames = lastPrimaryDelayAfterFrames.load (std::memory_order_seq_cst);
        const auto snapshot_lastTransportTransitionReason = lastTransportTransitionReason.load (std::memory_order_seq_cst);
        if (before != transportEventSequence.load (std::memory_order_seq_cst)) continue;
        diagnostics.lastTransportChangeMs = snapshot_lastTransportChangeMs;
        diagnostics.lastPrimaryBufferFrames = snapshot_lastPrimaryBufferFrames;
        diagnostics.lastPrimaryDriverLatencyFrames = snapshot_lastPrimaryDriverLatencyFrames;
        diagnostics.lastLargestBufferFrames = snapshot_lastLargestBufferFrames;
        diagnostics.lastLargestDriverLatencyFrames = snapshot_lastLargestDriverLatencyFrames;
        diagnostics.lastPresentationBeforeFrames = snapshot_lastPresentationBeforeFrames;
        diagnostics.lastPresentationAfterFrames = snapshot_lastPresentationAfterFrames;
        diagnostics.lastPrimaryDelayBeforeFrames = snapshot_lastPrimaryDelayBeforeFrames;
        diagnostics.lastPrimaryDelayAfterFrames = snapshot_lastPrimaryDelayAfterFrames;
        diagnostics.lastTransportTransitionReason = snapshot_lastTransportTransitionReason;
        break;
    }
    if(!audioDeviceRunning.load(std::memory_order_acquire))
    {
        diagnostics.callbackBudgetMs=0;diagnostics.callbackLate=false;
        diagnostics.spatialWarmupSamples=diagnostics.outputMatrixWarmupSamples=0;
        diagnostics.spatialTransitionActive=false;
        for(auto& stage:diagnostics.stages){stage.state=0;stage.processMs=0;}
    }
    return diagnostics;
}

RuntimePeakSnapshot AudioEngine::getRuntimeInputPeak (int channel) const noexcept
{
    if (! audioDeviceRunning.load (std::memory_order_acquire)
        || ! requiredOutputSampleRateActive.load (std::memory_order_acquire)
        || ! deviceRecovery.isAudioAllowed()) return {};
    return inputPeaks.snapshot (channel);
}

void AudioEngine::publishRawOutputPeak (const float* const* data, int channels, int samples) noexcept
{
    RuntimePeakBlock block;
    if (data != nullptr)
        for (int channel = 0; channel < channels; ++channel)
            if (data[channel] != nullptr)
                for (int sample = 0; sample < samples; ++sample)
                    block.observe (data[channel][sample]);
    runtimePeakMonitor.publish (block, (double) samples / juce::jmax (1.0, callbackSampleRate.load()),
                                juce::Time::getMillisecondCounter());
}

void AudioEngine::audioDeviceIOCallbackWithContext (const float* const* inputChannelData,
                                                    int numInputChannels,
                                                    float* const* outputChannelData,
                                                    int numOutputChannels,
                                                    int numSamples,
                                                    const juce::AudioIODeviceCallbackContext&)
{
    juce::ScopedNoDenormals noDenormals;
    if (numSamples <= 0) return;
    // Observe the buffer actually handed to the primary driver, including all
    // early-return, direct measurement and transport-priming paths. No storage
    // or device query is needed in the callback.
    struct PrimaryOutputPublication
    {
        std::atomic<float>& peak;
        std::atomic<float>& heldPeak;
        std::atomic<std::uint64_t>& count;
        float* const* data;
        int channels, samples;
        ~PrimaryOutputPublication()
        {
            float magnitude = 0.0f;
            if (data != nullptr && samples > 0)
                for (int ch = 0; ch < channels; ++ch)
                    if (data[ch] != nullptr)
                    {
                        const auto range = juce::FloatVectorOperations::findMinAndMax (data[ch], samples);
                        magnitude = std::max (magnitude, std::max (std::abs (range.getStart()), std::abs (range.getEnd())));
                    }
            const float db=juce::Decibels::gainToDecibels(magnitude,-160.0f);
            peak.store(db,std::memory_order_release);
            // The callback is the sole producer. The UI can only reset the maximum.
            if(db>heldPeak.load(std::memory_order_relaxed))heldPeak.store(db,std::memory_order_relaxed);
            count.fetch_add (1, std::memory_order_release);
        }
    } publishPrimary { recentPrimaryDevicePeakDb, dockPeakDb, completedCallbackCount, outputChannelData, numOutputChannels, numSamples };
    deviceRecovery.audioCallback();
    // Reset before the recovery/rate guard as well as ordinary bypass paths.
    for(auto& stage:publishedStages){stage.state.store(0);stage.processMs.store(0);stage.peakDb.store(-160);}
    if (! deviceRecovery.isAudioAllowed()
        || primaryIsVirtualAvr.load(std::memory_order_acquire)
        || ! requiredOutputSampleRateActive.load (std::memory_order_acquire)
        || (isUsingVirtualAvrInput() && !virtualAvrInput.acceptsCallbackSize(numSamples)))
    {
        inputPeaks.clear();
        recentCallbackBudgetMs.store(0);recentCallbackLate.store(false);
        publishedSpatialWarmupSamples.store(0);publishedMatrixWarmup.store(0);
        publishedSpatialTransition.store(false);
        if (outputChannelData != nullptr)
            for (int channel = 0; channel < numOutputChannels; ++channel)
                if (outputChannelData[channel] != nullptr)
                    juce::FloatVectorOperations::clear (outputChannelData[channel], numSamples);
        return;
    }
    const auto callbackStartMs = juce::Time::getMillisecondCounterHiRes();
    measurementSession.observeHardwareInput (inputChannelData, numInputChannels, numSamples, isUsingExternalInput());
    const auto measurementActive = measurementSession.isMeasurementCaptureActive();
    beginNextGenBlock(callbackStartMs*.001,measurementActive);
    const auto measurementRoute = measurementSession.getMeasurementSignalRoute();
    const bool rawDeviceResponse = measurementActive
        && (measurementRoute==MeasurementSignalRoute::deviceOutput
            || measurementSession.getMeasurementExcitationPurpose()==MeasurementExcitationPurpose::deviceResponse);
    // Preview raw microphones even while no capture is armed. Passing no
    // destination preserves program output and cannot inject a sweep.
    // Keep this before capacity-fault early returns.
    if (! measurementActive)
        measurementSession.processExternalAudioBlock (inputChannelData,
                                                       numInputChannels,
                                                       nullptr, 0, numSamples);

    const auto inputChannels = isUsingExternalInput()
        ? juce::jmax (1, compiledRoutingPlan.activeInputCount)
        : juce::jmin (WasapiLoopbackCapture::maximumCapturedChannels, juce::jmax (1, numInputChannels));
    const auto sourceChannels = juce::jmax (programBusWidth, compiledRoutingPlan.activeInputCount);
    const auto logicalOutputs = (int) compiledRoutingPlan.outputChannels.size();
    if (! hasPreparedCapacity (inputBuffer, inputChannels, numSamples)
        || ! hasPreparedCapacity (programBusBuffer, sourceChannels, numSamples)
        || ! hasPreparedCapacity (fadingProgramBusBuffer, sourceChannels, numSamples)
        || ! hasPreparedCapacity (postXtcBuffer, sourceChannels, numSamples)
        || ! hasPreparedCapacity (staticTransitionOldPostXtcBuffer, programBusWidth, numSamples)
        || logicalOutputs <= 0 || (size_t) logicalOutputs >= outputViewsByWidth.size()
        || ! hasPreparedCapacity (renderedOutputBuffer, logicalOutputs, numSamples))
    {
        inputPeaks.clear();
        for (int channel = 0; channel < numOutputChannels; ++channel)
            if (outputChannelData != nullptr && outputChannelData[channel] != nullptr)
                juce::FloatVectorOperations::clear (outputChannelData[channel], numSamples);
        return;
    }

    // Persistent buffers are sized by prepareProcessingObjects(). The views below
    // carry the current device callback length without mutating buffer ownership.
    auto& inputBlock = inputBlockView;
    auto& programBusBlock = programBusBlockView;
    auto& fadingProgramBusBlock = fadingProgramBusBlockView;
    auto& postXtcBlock = postXtcBlockView;
    auto& views = outputViewsByWidth[(size_t) logicalOutputs];
    auto& renderedOutputBlock = views.rendered;
    auto& correctedExcitationView = views.excitation;
    auto& rawReferenceView = views.reference;
    inputBlock.setDataToReferTo (inputBuffer.getArrayOfWritePointers(), inputChannels, numSamples);
    programBusBlock.setDataToReferTo (programBusBuffer.getArrayOfWritePointers(), sourceChannels, numSamples);
    fadingProgramBusBlock.setDataToReferTo (
        fadingProgramBusBuffer.getArrayOfWritePointers(),
        sourceChannels,
        numSamples);
    postXtcBlock.setDataToReferTo (postXtcBuffer.getArrayOfWritePointers(), sourceChannels, numSamples);
    staticTransitionOldPostXtcBlockView.setDataToReferTo (
        staticTransitionOldPostXtcBuffer.getArrayOfWritePointers(),
        programBusWidth,
        numSamples);
    renderedOutputBlock.setDataToReferTo (renderedOutputBuffer.getArrayOfWritePointers(),
                                          logicalOutputs,
                                          numSamples);
    inputBlock.clear();
    programBusBlock.clear();
    fadingProgramBusBlock.clear();
    postXtcBlock.clear();

    if (measurementActive && measurementRoute == MeasurementSignalRoute::processorInput)
    {
        // Keep the receiver's consumer clock moving while a sweep substitutes
        // for programme audio. Never attach that programme's object metadata
        // to the measurement excitation or let the queue fill indefinitely.
        if (isUsingVirtualAvrInput())
        {
            virtualAvrInput.read(inputBlock.getArrayOfWritePointers(),inputBlock.getNumChannels(),numSamples);
            inputBlock.clear();
        }
        // BRIR/global-correction measurements replace the program source here,
        // then traverse the same input, bus, XTC and output processing as audio.
        measurementSession.processExternalAudioBlock (inputChannelData,
                                                       numInputChannels,
                                                       inputBlock.getArrayOfWritePointers(),
                                                       inputBlock.getNumChannels(),
                                                       numSamples);
        recentNonFiniteInputSamples.store (0, std::memory_order_release);
    }
    else if (getInputSourceMode()==ProcessorInputSourceMode::filePlayer)
    {
        player.read(inputBlock.getArrayOfWritePointers(), inputChannels, numSamples);
        recentNonFiniteInputSamples.store(0,std::memory_order_release);
    }
    else if (isUsingVirtualAvrInput() && inputBuffer.getNumChannels()==int(avr::sceneChannels))
    {
        // Read every slot at the same resampler phase. Never expose extra
        // objects as routable physical inputs or as post-XTC passthrough.
        // Mark the narrow view dirty as well: clear() must not skip it on rejection.
        (void)inputBlock.getArrayOfWritePointers();
        virtualAvrInput.read(inputBuffer.getArrayOfWritePointers(),int(avr::sceneChannels),numSamples);
        recentNonFiniteInputSamples.store(0,std::memory_order_release);
    }
    else
        copyInputChannelsToBuffer (inputChannelData, numInputChannels, numSamples, inputBlock);

    const bool syntheticInput = measurementActive && measurementRoute == MeasurementSignalRoute::processorInput;
    const bool receiverInput = isUsingVirtualAvrInput();
    const auto meterEpoch = receiverInput ? virtualAvrInput.meterEpoch() : 0;
    const bool meterInput = ! measurementActive && (! receiverInput || meterEpoch != 0);
    if (! meterInput || (receiverInput && ! inputPeaks.matchesReceiver (meterEpoch)))
        inputPeaks.clear();
    const bool fullAvrInput=isUsingVirtualAvrInput()&&!syntheticInput&&inputBuffer.getNumChannels()==32;
    recentInputPeakDb.store (peakDbForBuffer (fullAvrInput?inputBuffer:inputBlock,numSamples), std::memory_order_release);
    const bool stereoFrontsUnavailable=isUsingVirtualAvrInput()&&!syntheticInput&&spatialGraph
        &&spatialGraph->design().configuration.stereoListening&&!spatialGraph->design().configuration.spatialBypassed
        &&std::all_of(virtualAvrInput.sceneSamples(),virtualAvrInput.sceneSamples()+numSamples,[](const auto& f){
            const auto lanes=avr::stereoFrontLanes(f);return lanes[0]<0&&lanes[1]<0;});
    const bool unsupportedObjects=stereoFrontsUnavailable||(isUsingVirtualAvrInput()&&!syntheticInput
        && (!spatialGraph || !spatialGraph->design().sceneGraph||spatialGraph->design().configuration.spatialBypassed)
        && std::any_of(virtualAvrInput.sceneSamples(),virtualAvrInput.sceneSamples()+numSamples,[](const auto& f){return f.objects;}));
    avrSceneRequired.store(unsupportedObjects,std::memory_order_release);
    avrStereoFrontsBlocked.store(stereoFrontsUnavailable,std::memory_order_release);
    avrSpatialBypassBlocked.store(unsupportedObjects&&spatialGraph&&spatialGraph->design().configuration.spatialBypassed,std::memory_order_release);
    // Publish this block's gate status before exposing the new meter epoch.
    // Tap the received samples before any fail-closed render gate clears them.
    if (meterInput)
        inputPeaks.publish (inputBlock.getArrayOfReadPointers(),
                            isUsingExternalInput() ? inputBlock.getNumChannels()
                                : juce::jmin (numInputChannels, inputBlock.getNumChannels()),
                            numSamples, (double) numSamples / juce::jmax (1.0, callbackSampleRate.load()),
                            juce::Time::getMillisecondCounter(), meterEpoch);
    if(unsupportedObjects)inputBlock.clear();
    // Even a PCM-only Scene must see the correct geometry while it rejects
    // MAT. A narrow buffer would turn intentional silence into a latched fault.
    const bool matScene = fullAvrInput && spatialGraph && spatialGraph->design().sceneGraph
        && virtualAvrInput.sceneSamples()[0].mat.version && inputChannels==16
        && inputBuffer.getNumChannels()==int(avr::sceneChannels)
        && programBusBuffer.getNumChannels()==int(avr::sceneChannels)
        && fadingProgramBusBuffer.getNumChannels()==int(avr::sceneChannels);
    if(matScene&&unsupportedObjects)
        for(int c=16;c<32;++c)inputBuffer.clear(c,0,numSamples);
    const int avrSource=isUsingVirtualAvrInput()?(syntheticInput?2:unsupportedObjects?3:1):0;
    if(!retireAvrInputHistory(avrSource,avrSource==1?virtualAvrInput.sceneSamples()[0].epoch:0))
    {
        for(int c=0;c<numOutputChannels;++c)if(outputChannelData&&outputChannelData[c])
            juce::FloatVectorOperations::clear(outputChannelData[c],numSamples);
        return;
    }
    if(!measurementActive)
    {
        atmosProgrammeGain.process(matScene?inputBuffer:inputBlock,isUsingVirtualAvrInput()?virtualAvrInput.sceneSamples():nullptr,
            numSamples,compiledRoutingPlan.atmosGainLinear);
        const double gain=compiledRoutingPlan.inputPreampDb;
        if(frontEndRuntime)frontEndRuntime->inputStage.setInputPreampDb(gain,true);
        if(fadingFrontEndRuntime)fadingFrontEndRuntime->inputStage.setInputPreampDb(gain,true);
    }
    if(matScene)
    {
        if(frontEndRuntime)frontEndRuntime->upper.mirrorPreamp(frontEndRuntime->inputStage);
        if(fadingFrontEndRuntime)fadingFrontEndRuntime->upper.mirrorPreamp(fadingFrontEndRuntime->inputStage);
    }
    const bool inputSettledAtBlockStart=frontEndRuntime&&frontEndRuntime->inputStage.isSettled()&&routingFrontEndTransitionMix>=1.f;
    if (frontEndRuntime != nullptr)
        frontEndRuntime->render (inputBlock, programBusBlock, !measurementActive);

    if(matScene)
    {
        if(frontEndRuntime)frontEndRuntime->renderUpper(inputBuffer,programBusBuffer,numSamples,!measurementActive);
        else for(int c=16;c<32;++c)programBusBuffer.clear(c,0,numSamples);
    }
    if (fadingFrontEndRuntime != nullptr
        && routingFrontEndTransitionMix < 0.999999f)
    {
        if(matScene)fadingFrontEndRuntime->renderUpper(inputBuffer,fadingProgramBusBuffer,numSamples,!measurementActive);
        fadingFrontEndRuntime->render (inputBlock, fadingProgramBusBlock, !measurementActive);
        const auto transitionSamples = juce::jmax (
            1.0,
            callbackSampleRate.load (std::memory_order_acquire)
                * routingFrontEndTransitionSeconds);
        const auto step = 1.0f / (float) transitionSamples;
        auto mix = routingFrontEndTransitionMix;
        for (int sample = 0; sample < numSamples; ++sample)
        {
            mix = juce::jmin (1.0f, mix + step);
            for (int channel = 0; channel < (matScene?32:sourceChannels); ++channel)
            {
                const auto oldSample = fadingProgramBusBuffer.getSample (
                    channel, sample);
                const auto newSample = programBusBuffer.getSample (
                    channel, sample);
                programBusBuffer.setSample (
                    channel,
                    sample,
                    oldSample * (1.0f - mix) + newSample * mix);
            }
        }
        routingFrontEndTransitionMix = mix;
    }
    std::array<RuntimePeakBlock,ChainHeadroomMonitor::count> chainPeaks{};
    const auto observeChain=[&](int stage,const juce::AudioBuffer<float>& buffer)
    {for(int c=0;c<buffer.getNumChannels();++c)for(int n=0;n<numSamples;++n)chainPeaks[(size_t)stage].observe(buffer.getSample(c,n));};
    observeChain(0,matScene?programBusBuffer:programBusBlock);
    // XTC tab "Preamp" is an input gain for the XTC/TR processing domain. Keep it
    // before static XTC and before TR level detection; output protection
    // remains the final post-correction safety stage in OutputChainProcessor.
    applyRequestedXtcInputGain();
    const bool unifiedScene=spatialGraph&&spatialGraph->design().sceneGraph;
    publishedUnifiedScene.store(unifiedScene,std::memory_order_release);
    const bool rawSpatial = spatialGraph && !unifiedScene && spatialGraph->design().configuration.rawBrirPlayback;
    const bool explicitOutputRouting=outputMatrixRuntime.hasMatrices()||spatialOutputRouter.isEnabled();
    if(explicitOutputRouting&&!unifiedScene)
    {
        spatialOriginalBuffer.clear();
        for(int c=0;c<juce::jmin(sourceChannels,maximumProcessorInputChannels);++c)
            spatialOriginalBuffer.copyFrom(c,0,programBusBlock,c,0,numSamples);
    }
    if(spatialGraph && (unifiedScene || spatialEnabled.load() || spatialEnableMix>0.0f || rawSpatial))
    {
        spatialInputView.setDataToReferTo(spatialInputBuffer.getArrayOfWritePointers(),spatialInputBuffer.getNumChannels(),numSamples);
        spatialInputView.clear();
        for(int c=0;c<juce::jmin(sourceChannels,spatialInputView.getNumChannels());++c)
            spatialInputView.copyFrom(c,0,programBusBlock,c,0,numSamples);
        if (!rawSpatial && !unifiedScene && isSpeakerModeActive()) spatialInputView.applyGain(xtcInputGainLinear.load());
    }
    const float spatialStart = spatialEnableMix;
    const bool rendering=spatialGraph && (unifiedScene || spatialEnabled.load() || spatialEnableMix>0.0f || rawSpatial);
    if(rendering)renderSpatialGraph(matScene?programBusBuffer:spatialInputView,numSamples,!syntheticInput);
    if(!measurementActive && (!rendering || !spatialGraph->liveSources()))
    {
        // Display routed program lanes (at least FL/FR), even for a mono device.
        spatial::LiveSources frame;
        for(int c=0;c<std::min(sourceChannels,16);++c)
        {
            const auto* data=programBusBlock.getReadPointer(c);
            double power=0;
            for(int n=0;n<numSamples;++n)power+=double(data[n])*data[n];
            const auto& pose=displayLayout[(size_t)c].pose;
            frame.set(unsigned(c),pose.azimuth,pose.elevation,pose.distance,power,numSamples);
        }
        publishLiveSources(frame,false);
    }
    if(rawSpatial && spatialGraph && (spatialFault.load()==0 || previousSpatialGraph
        || (spatialFault.load()==1 && !spatialGraph->hasFault())))
        for(int c=0;c<juce::jmin(2,spatialUpmixBuffer.getNumChannels());++c)
            programBusBlock.copyFrom(c,0,spatialUpmixBuffer,c,0,numSamples);
    if(spatialOutputRoutingPending&&!spatialEnabled.load())
    {
        // A BRIR warm-up that is bypassed must not strand live-edited routes
        // when graph processing comes to a stop.
        spatialOutputRouter.install(pendingSpatialOutputRouting,true);
        spatialOutputRoutingPending=false;
    }
    const bool auxiliaryReady = !rawSpatial || spatialEnableMix>0.0f || !isSpeakerModeActive() || !staticStftProcessor->hasFilters() || xtcBypassed.load()
        || spatialAuxiliaryValid>=spatialGraph->latencySamples()+staticStftProcessor->getTotalLatencySamples();
    const bool spatialReady = spatialGraph && (previousSpatialGraph || spatialGraphMix >= 1.0f) && auxiliaryReady;
    const float spatialTarget = spatialEnabled.load() && spatialReady ? 1.0f : 0.0f;
    const float spatialStep = (float)(numSamples / juce::jmax(1.0,callbackSampleRate.load()*0.05));
    spatialEnableMix += juce::jlimit(-spatialStep,spatialStep,spatialTarget-spatialEnableMix);
    std::array<int,2> earOutputs { -1, -1 };
    if (rawSpatial && (spatialStart>0.0f || spatialEnableMix>0.0f))
    {
        // Blend before the one stateful Stereo XTC pass. The graph has already
        // consumed the original program inputs, including separate SUB/TR feeds.
        earOutputs=spatialGraph->earOutputIndices();
        for (int ear=0;ear<2;++ear)
            if (earOutputs[(size_t)ear]>=0)
                for (int n=0;n<numSamples;++n)
                {
                    const auto mix=spatialStart+(spatialEnableMix-spatialStart)*(float)(n+1)/(float)numSamples;
                    const auto dry=programBusBlock.getSample(ear,n);
                    programBusBlock.setSample(ear,n,dry*(1.0f-mix)+spatialOutputBuffer.getSample(earOutputs[(size_t)ear],n)*mix);
                }
    }
    const bool fixedPolicy=spatialGraph&&spatialEnabled.load()&&spatialGraph->design().configuration.fixedRmsGain&&!spatialGraph->design().configuration.spatialBypassed;
    const bool neutralMiddle=unifiedScene||!isSpeakerModeActive()||fixedPolicy;
    for (int channel = 0; channel < programBusWidth; ++channel)
        programBusBlock.applyGain (channel, 0, numSamples, neutralMiddle?1.0f:xtcInputGainLinear.load (std::memory_order_acquire));
    recentProgramBusPeakDb.store (peakDbForBuffer (matScene?programBusBuffer:programBusBlock,numSamples), std::memory_order_release);
    const bool stereoAllowed = !measurementActive && !unifiedScene && programBusBlock.getNumChannels() >= 2
        && postXtcBlock.getNumChannels() >= 2 && !outputChainProcessor.matrixCorrection();
    if (stereoAllowed)
    {
        const bool valid = !(callbackPose.flags & head_tracking::PoseUncertaintySnapshot::invalid);
        stereoPipeline->processSpace(programBusBlock.getWritePointer(0), programBusBlock.getWritePointer(1),
            numSamples, valid ? callbackPose.pose.yawDegrees : 0., valid ? callbackPose.pose.pitchDegrees : 0.);
    }
    else stereoPipeline->reset();
    const auto xtcStarted=juce::Time::getMillisecondCounterHiRes();
    if (!unifiedScene && (isSpeakerModeActive() || staticFilterTransitionActive))
        renderPostXtcBus (programBusBlock, postXtcBlock);
    if (!isSpeakerModeActive() || unifiedScene)
        for (int channel=0; channel<juce::jmin(programBusWidth, postXtcBlock.getNumChannels()); ++channel)
            postXtcBlock.copyFrom(channel,0,programBusBlock,channel,0,numSamples);
    const bool anchorAllowed=!measurementActive&&!unifiedScene&&isSpeakerModeActive()
        &&!outputChainProcessor.matrixCorrection()&&!isSpeakerOutputSuppressed()
        &&!xtcBypassed.load()&&!staticFilterTransitionActive;
    if(!anchorAllowed)outputChainProcessor.resetAnchor();
    const bool anchorActive=anchorAllowed&&outputChainProcessor.renderAnchor(programBusBlock,postXtcBlock,
        callbackPose,callbackSettings.anchorXtcRenderer&&trackSeat.load()&&!useStaticSeat.load());
    if (stereoAllowed)
    {
        // Fail towards the dry stereo pair when the tracker loses the sweet spot.
        const bool protect=trackSeat.load() && ((callbackPose.flags & head_tracking::PoseUncertaintySnapshot::invalid)
            || std::abs(callbackPose.pose.yawDegrees)>15. || std::abs(callbackPose.pose.pitchDegrees)>15.);
        stereoPipeline->processBeat(programBusBlock.getReadPointer(0), programBusBlock.getReadPointer(1),
            postXtcBlock.getWritePointer(0), postXtcBlock.getWritePointer(1), numSamples, anchorAllowed, protect,
            trackSeat.load()?float(callbackPose.pose.xCentimetres*10.):0.f);
    }
    if(!measurementActive && headphoneOutput.load() && !isPlaybackOutputHeld() && callbackSampleRate.load()==48000.
       && postXtcBlock.getNumChannels()>=2)
        personal.process(postXtcBlock.getWritePointer(0),postXtcBlock.getWritePointer(1),numSamples);
    else if(personal.heard.load()!=-1 || personal.selected.load()!=-1)personal.reset();
    if(!unifiedScene)observeChain(5,postXtcBlock);
    if(spatialGraph&&spatialEnabled.load()&&spatialEnableMix>=1.f)for(int i=0;i<4;++i)
    {const auto& stage=spatialGraph->stageDiagnostics()[(size_t)i];chainPeaks[(size_t)i+1].peak=juce::Decibels::decibelsToGain(stage.peakDb,-160.f);if(stage.state==3)++chainPeaks[(size_t)i+1].nonFiniteSamples;}
    publishedStages[4].processMs.store(juce::Time::getMillisecondCounterHiRes()-xtcStarted);
    const bool xtcActive=!unifiedScene&&staticStftProcessor->hasFilters()&&!staticStftProcessor->isDirectBypassActive()&&isSpeakerModeActive();
    const bool includedXtc=unifiedScene&&!spatialGraph->design().configuration.spatialBypassed
        &&(spatial::rendererUsesXtc(spatialGraph->design().configuration)||spatial::isVirtualXtc(spatialGraph->design().configuration));
    publishedStages[4].state.store(includedXtc?4:(anchorActive||xtcActive||stereoPipeline->beatActive()||stereoPipeline->spaceDelay())?1:0);
    const int stereoDelay = stereoPipeline->spaceDelay() + (stereoPipeline->beatSelected() ? 0
        : anchorActive ? adaptive::AnchorXtcRenderer::dryDelay : xtcActive ? staticStftProcessor->getTotalLatencySamples() : 0);
    publishedStages[4].latencySamples.store(stereoDelay);
    publishedStages[4].peakDb.store(peakDbForBuffer(postXtcBlock));
    if (!unifiedScene && (explicitOutputRouting || (rawSpatial && (spatialEnabled.load() || spatialStart>0.0f || spatialEnableMix>0.0f))))
    {
        const int delay=stereoDelay;
        const int dryInputBusDelay=explicitOutputRouting && rawSpatial && spatialGraph
            ? spatialGraph->upmixLatencySamples() : 0;
        const int ring=spatialAuxiliaryXtcDelay.getNumSamples();
        if (delay<0 || std::max({delay,spatialAuxiliaryDelayFrom,spatialAuxiliaryDelayTo})+dryInputBusDelay>=ring)
        {
            spatialFault.store(1);
            spatialOutputBuffer.clear();
            postXtcBlock.clear();
        }
        else
        {
            // Finish an existing short fade before accepting another delay.
            // This avoids discontinuous read-head changes under rapid bypass.
            if (spatialAuxiliaryDelayMix>=1.0f && delay!=spatialAuxiliaryDelayTo)
            {
                spatialAuxiliaryDelayFrom=spatialAuxiliaryDelayTo;
                spatialAuxiliaryDelayTo=delay;
                spatialAuxiliaryDelayMix=0.0f;
            }
            const auto step=1.0f/(float)juce::jmax(1.0,callbackSampleRate.load()*0.05);
            for (int n=0;n<numSamples;++n)
            {
                spatialAuxiliaryDelayMix=juce::jmin(1.0f,spatialAuxiliaryDelayMix+step);
                spatialAuxiliaryValid=juce::jmin(ring,spatialAuxiliaryValid+1);
                const int delayedChannels=explicitOutputRouting?maximumProcessorInputChannels
                    :juce::jmin(spatialOutputBuffer.getNumChannels(),(int)compiledRoutingPlan.outputChannels.size());
                for (int c=0;c<delayedChannels;++c)
                {
                    if(!explicitOutputRouting)
                    {
                        const auto role=compiledRoutingPlan.outputChannels[(size_t)c].role;
                        if (role!=OutputRole::lfe && role!=OutputRole::tr)continue;
                    }
                    const auto mix=spatialStart+(spatialEnableMix-spatialStart)*(float)(n+1)/(float)numSamples;
                    if(explicitOutputRouting)
                    {
                        spatialAuxiliaryXtcDelay.setSample(c,spatialAuxiliaryPosition,spatialOriginalBuffer.getSample(c,n));
                        spatialAuxiliaryXtcDelay.setSample(c+maximumProcessorInputChannels,spatialAuxiliaryPosition,
                            spatialDelayedOriginalBuffer.getSample(c,n));
                        const auto read=[&](int lane,int d){return spatialAuxiliaryValid>d
                            ?spatialAuxiliaryXtcDelay.getSample(lane,(spatialAuxiliaryPosition+ring-d)%ring):0.0f;};
                        const auto oldDry=read(c,spatialAuxiliaryDelayFrom+dryInputBusDelay);
                        const auto newDry=read(c,spatialAuxiliaryDelayTo+dryInputBusDelay);
                        const auto oldWet=read(c+maximumProcessorInputChannels,spatialAuxiliaryDelayFrom);
                        const auto newWet=read(c+maximumProcessorInputChannels,spatialAuxiliaryDelayTo);
                        const auto dry=oldDry*(1.0f-spatialAuxiliaryDelayMix)+newDry*spatialAuxiliaryDelayMix;
                        const auto wet=oldWet*(1.0f-spatialAuxiliaryDelayMix)+newWet*spatialAuxiliaryDelayMix;
                        spatialOriginalBuffer.setSample(c,n,dry*(1.0f-mix)+wet*mix);
                    }
                    else
                    {
                        spatialAuxiliaryXtcDelay.setSample(c,spatialAuxiliaryPosition,spatialOutputBuffer.getSample(c,n));
                        const auto read=[&](int d){return spatialAuxiliaryValid>d
                            ?spatialAuxiliaryXtcDelay.getSample(c,(spatialAuxiliaryPosition+ring-d)%ring):0.0f;};
                        const auto previous=read(spatialAuxiliaryDelayFrom),target=read(spatialAuxiliaryDelayTo);
                        spatialOutputBuffer.setSample(c,n,previous*(1.0f-spatialAuxiliaryDelayMix)+target*spatialAuxiliaryDelayMix);
                    }
                }
                spatialAuxiliaryPosition=(spatialAuxiliaryPosition+1)%ring;
            }
        }
    }
    else spatialAuxiliaryValid=0;
    if (rawSpatial && !explicitOutputRouting)
        for (int ear=0;ear<2;++ear)
            if (earOutputs[(size_t)ear]>=0)
                spatialOutputBuffer.copyFrom(earOutputs[(size_t)ear],0,postXtcBlock,ear,0,numSamples);
    if (rawSpatial && (spatialEnabled.load() || spatialStart>0.0f || spatialEnableMix>0.0f)
        && (spatialFault.load()==2 || (spatialFault.load()==1 && !previousSpatialGraph && spatialGraph->hasFault())))
    {
        // A hard topology/runtime fault must not drain pre-fault auxiliary or
        // Stereo XTC histories into outputs that no longer match the graph.
        spatialOutputBuffer.clear();postXtcBlock.clear();spatialOriginalBuffer.clear();spatialAuxiliaryValid=0;
    }
    // SP remains a 2x2 transform. Additional input channels retain their identity
    // for explicit output routing and a future N-input/M-output convolution stage.
    if (! isSpeakerOutputSuppressed())
        for (int channel = programBusWidth; channel < sourceChannels; ++channel)
            postXtcBlock.copyFrom (channel, 0, programBusBlock, channel, 0, numSamples);
    else spatialOriginalBuffer.clear();
    recentPostXtcPeakDb.store (peakDbForBuffer (unifiedScene?spatialOutputBuffer:postXtcBlock), std::memory_order_release);
    const auto matrixStarted=juce::Time::getMillisecondCounterHiRes();
    if(explicitOutputRouting)
    {
        const auto step=1.0f/(float)juce::jmax(1.0,callbackSampleRate.load()*0.05);
        if(outputMatrixRuntime.hasMatrices())
        {
            const bool spatialCandidateFailed=spatialFault.load(std::memory_order_acquire)==1
                && previousSpatialGraph!=nullptr;
            std::array<const float*,spatial::outputRoutingWidth> feedPointers{};
            if(unifiedScene)
            {
                // The complete endpoint transfer (including Custom FIR and XTC)
                // is already rendered and faded as one immutable generation.
                for(int c=0;c<spatialOutputBuffer.getNumChannels()&&c<spatial::outputRoutingWidth;++c)
                    feedPointers[(size_t)c]=spatialOutputBuffer.getReadPointer(c);
            }
            else
            {
                feedPointers[0]=postXtcBlock.getReadPointer(0);
                feedPointers[1]=postXtcBlock.getReadPointer(1);
                for(int c=0;c<maximumProcessorInputChannels;++c)
                    feedPointers[(size_t)c+2]=spatialOriginalBuffer.getReadPointer(c);
            }
            outputMatrixRuntime.render(feedPointers.data(),spatialRoutedBuffer,numSamples,step,spatialCandidateFailed);
            if(unifiedScene)
            {
                spatialRoutedBuffer.applyGainRamp(0,numSamples,spatialStart,spatialEnableMix);
                const auto& plan=spatialGraph->design();
                if(spatial::rendererUsesXtc(plan.configuration)
                    &&(isSpeakerOutputSuppressed()||(plan.physicalXtc&&plan.physicalXtc!=staticStftProcessor->rmsCoefficients())))
                    spatialRoutedBuffer.clear();
            }
        }
        else
        {
            spatialRoutedBuffer.clear();
            std::array<float,spatial::outputRoutingWidth> feeds{};
            for(int n=0;n<numSamples;++n)
            {
                feeds[0]=postXtcBlock.getSample(0,n);feeds[1]=postXtcBlock.getSample(1,n);
                for(int c=0;c<maximumProcessorInputChannels;++c)feeds[(size_t)c+2]=spatialOriginalBuffer.getSample(c,n);
                spatialOutputRouter.render(feeds,spatialRoutedBuffer.getArrayOfWritePointers(),spatialRoutedBuffer.getNumChannels(),n,step);
            }
        }
    }
    publishedStages[5].processMs.store(juce::Time::getMillisecondCounterHiRes()-matrixStarted);
    publishedStages[5].state.store(outputMatrixRuntime.fault()!=spatial::OutputMatrixRuntime::Fault::none?3:
        !explicitOutputRouting?0:outputMatrixRuntime.transitionActive()?2:1);
    publishedStages[5].latencySamples.store(outputMatrixRuntime.latencySamples());
    publishedStages[5].peakDb.store(explicitOutputRouting?peakDbForBuffer(spatialRoutedBuffer):-160);
    publishedMatrixWarmup.store(outputMatrixRuntime.warmupSamplesRemaining());
    if(explicitOutputRouting)observeChain(6,spatialRoutedBuffer);
    const auto outputStarted=juce::Time::getMillisecondCounterHiRes();
    renderedOutputBlock.clear();
    const bool correctedVerification = measurementActive && measurementRoute == MeasurementSignalRoute::processorCorrectedOutput;
    if (correctedVerification)
    {
        correctedExcitationView.setDataToReferTo(correctedExcitationBuffer.getArrayOfWritePointers(), renderedOutputBlock.getNumChannels(), numSamples);
        rawReferenceView.setDataToReferTo(rawReferenceBuffer.getArrayOfWritePointers(), renderedOutputBlock.getNumChannels(), numSamples);
        measurementSession.processExternalAudioBlock(inputChannelData, numInputChannels, correctedExcitationView.getArrayOfWritePointers(),
            correctedExcitationView.getNumChannels(), numSamples, rawReferenceView.getArrayOfWritePointers());
    }
    const auto trGainStart = currentTrGainLinear;
    const auto trGainTarget = (unifiedScene||fixedPolicy)?1.f:juce::Decibels::decibelsToGain (trGainOffsetDb.load());
    const auto trGainStep = (float) (numSamples / (0.02 * juce::jmax (1.0, callbackSampleRate.load())));
    currentTrGainLinear += juce::jlimit (-trGainStep, trGainStep, trGainTarget - currentTrGainLinear);
    const auto currentXtc=!unifiedScene&&isSpeakerModeActive()&&!xtcBypassed.load()&&staticStftProcessor->hasFilters()?staticStftProcessor->rmsReferenceCoefficients().get():nullptr;
    const auto* acceptedRmsMatrices=outputMatrixRuntime.acceptedIdentity(false);
    const bool calibratedMatrices=rmsMatrices==acceptedRmsMatrices
        ||(rmsTransitionMatrices&&rmsTransitionMatrices==acceptedRmsMatrices&&(previousSpatialGraph||outputMatrixRuntime.transitionActive()));
    const bool preparedRmsRollback=preparedRmsSourceJob&&spatialFault.load()==1
        &&previousSpatialGraph==preparedRmsSourceJob->graph
        &&preparedRmsSourceJob->revision==outputPlantRevision.load()&&!previousSpatialGraph->hasFault();
    const bool fixedValid=preparedRmsRollback||(rmsInstalled&&rmsGraph==spatialGraph.get()&&calibratedMatrices
        &&rmsXtc==currentXtc&&rmsRoutingRevision==outputPlantRevision.load());
    // General transfer changes still wait for their exact calibration. EQ-only
    // candidates can arrive with that result prepared, retaining current audio.
    if(preparedRmsRollback){fixedRmsCurrent=preparedRmsSourceTarget;preparedRmsGainSamples=0;}
    const float activeRmsTarget=preparedRmsRollback?preparedRmsSourceTarget:fixedRmsTarget;
    const float rmsStart=fixedPolicy?fixedRmsCurrent:1.f;
    if(fixedPolicy&&!fixedValid)fixedRmsCurrent=std::max(0.f,fixedRmsCurrent-activeRmsTarget*(float)(numSamples/(.05*48000.0)));
    if(fixedPolicy&&fixedValid)
    {
        if(preparedRmsGainSamples>0)
        {
            if(spatialWarmup==0)
            {
                const int count=std::min(numSamples,preparedRmsGainSamples);
                const auto step=preparedRmsGainStep*count;
                fixedRmsCurrent+=juce::jlimit(-step,step,activeRmsTarget-fixedRmsCurrent);
                preparedRmsGainSamples-=count;
                if(preparedRmsGainSamples==0)fixedRmsCurrent=activeRmsTarget;
            }
        }
        else fixedRmsCurrent=std::min(activeRmsTarget,fixedRmsCurrent+activeRmsTarget*(float)(numSamples/(.05*48000.0)));
    }
    const float rmsEnd=fixedPolicy?fixedRmsCurrent:1.f;
    // Only enabled Speaker mode traverses Stereo XTC. Hardware output DSP
    // and correction follow the selected middle/matrix path in either mode.
    const bool matrixXtcConflict=outputChainProcessor.matrixCorrection()&&physicalSpeakerXtcInSignalPath();
    if(matrixXtcConflict)outputChainProcessor.invalidateMimo();
    else outputChainProcessor.render (compiledRoutingPlan.outputChannels,
                                 postXtcBlock,
                                 1.0f,
                                 renderedOutputBlock.getArrayOfWritePointers(),
                                 logicalOutputs,
                                 numSamples,
                                 false,
                                 correctedVerification ? &correctedExcitationView : nullptr,
                                 trGainStart, currentTrGainLinear,
                                 explicitOutputRouting ? &spatialRoutedBuffer
                                     :spatialGraph && (spatialStart>0.0f || spatialEnableMix>0.0f) ? &spatialOutputBuffer : nullptr,
                                 explicitOutputRouting?1.0f:spatialStart, explicitOutputRouting?1.0f:spatialEnableMix, rmsStart, rmsEnd, true);
    if(const auto* matrix=outputChainProcessor.matrixCorrection();matrix&&matrix->fault)
    {playbackOutputHeld.store(true,std::memory_order_release);playbackOutputRevalidation.store(true,std::memory_order_release);}
    if (correctedVerification)
    {
        const auto* mask = measurementSession.getCorrectedCaptureRawReferenceMask();
        if (mask != nullptr && measurementSession.getCorrectedCaptureRawReferenceMaskSize() >= numSamples)
            for (int sample=0; sample<numSamples; ++sample) if (mask[sample])
                for (int channel=0; channel<renderedOutputBlock.getNumChannels(); ++channel)
                    renderedOutputBlock.setSample(channel,sample,rawReferenceView.getSample(channel,sample));
    }

    if (measurementActive && measurementRoute == MeasurementSignalRoute::processorOutput)
    {
        // Per-output measurements replace the fully rendered logical outputs.
        // This deliberately bypasses existing per-output EQ/crossover filters.
        measurementSession.processExternalAudioBlock (inputChannelData,
                                                       numInputChannels,
                                                       renderedOutputBlock.getArrayOfWritePointers(),
                                                       renderedOutputBlock.getNumChannels(),
                                                       numSamples);
    }

    // All PCM routes meet here exactly once: ordinary audio, processor-input
    // excitation, output replacement and corrected verification/raw markers.
    // Room MIMO has already mixed its physical rows; calibrating its inputs
    // would use the wrong speaker response for asymmetric crossfeed.
    outputChainProcessor.finishPhysicalOutputs(renderedOutputBlock.getArrayOfWritePointers(),
        renderedOutputBlock.getNumChannels(),numSamples,rawDeviceResponse);
    if(measurementActive)
        measurementSession.notePhysicalMeasurementOutputDiagnostics(outputChainProcessor.getRecentProtectedSampleCount(),outputChainProcessor.getRecentNonFiniteSampleCount());

    // Display actual primary L/R peaks after output processing. One callback
    // writer, one UI reader. Independent of the aggregate protection counters.
    for(int ch=0;ch<std::min(2,renderedOutputBlock.getNumChannels());++ch)
    {
        const float peak=renderedOutputBlock.getMagnitude(ch,0,numSamples);
        if(std::isfinite(peak)&&peak>studioPeaks[ch].load(std::memory_order_relaxed))
            studioPeaks[ch].store(peak,std::memory_order_relaxed);
    }
    // Include every logical primary/aux output after routing, PEQ, TR and FIR.
    // Per-output measurement overrides replace the renderer's block, so observe
    // their actual samples instead of the discarded program output.
    if (measurementActive && measurementRoute == MeasurementSignalRoute::processorOutput)
        publishRawOutputPeak (renderedOutputBlock.getArrayOfReadPointers(), renderedOutputBlock.getNumChannels(), numSamples);
    else
        runtimePeakMonitor.publish (outputChainProcessor.getRuntimePeakBlock(),
            (double) numSamples / juce::jmax (1.0, callbackSampleRate.load()), juce::Time::getMillisecondCounter());

    chainPeaks[7]=outputChainProcessor.intermediatePeaks()[0];chainPeaks[8]=outputChainProcessor.intermediatePeaks()[1];
    chainPeaks[9]=outputChainProcessor.getRuntimePeakBlock();
    const std::array<std::uintptr_t,5> chainKey{(std::uintptr_t)spatialGraph.get(),(std::uintptr_t)currentXtc,
        (std::uintptr_t)outputMatrixRuntime.acceptedIdentity(false),(std::uintptr_t)routingPlanRevision.load(),(std::uintptr_t)((fixedPolicy&&fixedValid?1:0)|(spatialEnabled.load()?2:0))};
    const bool chainReady=inputSettledAtBlockStart&&atmosProgrammeGain.isSettled()&&(spatialEnableMix==0.f||spatialEnableMix>=1.f)&&!measurementActive&&!isSpeakerOutputSuppressed()&&spatialFault.load()==0
        &&recentNonFiniteInputSamples.load()==0&&!staticFilterTransitionActive&&!outputMatrixRuntime.transitionActive()
        &&!outputChainProcessor.hasPendingRuntimeTransitions()&&spatialWarmup==0&&spatialGraphMix>=1.f
        &&spatialModePhase==SpatialModePhase::idle&&(!fixedPolicy||(fixedValid&&fixedRmsCurrent==fixedRmsTarget));
    chainHeadroom.publish(chainPeaks,chainKey,chainReady,(double)numSamples/48000.0,juce::Time::getMillisecondCounter());
    applySpatialModeFade(renderedOutputBlock, numSamples);
    applySystemPresetFade(renderedOutputBlock.getArrayOfWritePointers(), renderedOutputBlock.getNumChannels(), numSamples);
    if(!measurementActive)
    {
        const bool held=playbackOutputHeld.load(std::memory_order_acquire);
        applyPlaybackOutputLevels(renderedOutputBlock,numSamples,playbackOutputGains,playbackCurrentGains,held);
        playbackHoldSettled.store(held,std::memory_order_release);
    }
    processedOutputSamples.fetch_add((std::uint64_t)numSamples,std::memory_order_release);
    recentRenderedOutputPeakDb.store (peakDbForBuffer (renderedOutputBlock), std::memory_order_release);
    if(unsupportedObjects)renderedOutputBlock.clear();
    dispatchOutputTransport (renderedOutputBlock, outputChannelData, numOutputChannels,
                             numSamples, callbackStartMs);
    publishedStages[6].processMs.store(juce::Time::getMillisecondCounterHiRes()-outputStarted);
    publishedStages[6].state.store(outputChainProcessor.getRecentNonFiniteSampleCount()>0?3:1);
    publishedStages[6].latencySamples.store(publishedPrimaryTransportDelayFrames.load());
    publishedStages[6].peakDb.store(recentRenderedOutputPeakDb.load());

    const auto sceneWork=spatialGraph?spatialGraph->sceneExecutionStats():spatial::MimoConvolver::ExecutionStats{};
    sceneWorkers.store(sceneWork.workers,std::memory_order_relaxed);
    sceneWorkerSubmitted.store(sceneWork.submitted,std::memory_order_relaxed);
    sceneWorkerConsumed.store(sceneWork.consumed,std::memory_order_relaxed);
    sceneWorkerFallback.store(sceneWork.fallback,std::memory_order_relaxed);
    const auto callbackDurationMs = juce::Time::getMillisecondCounterHiRes() - callbackStartMs;
    const auto deviceSampleRate = callbackSampleRate.load (std::memory_order_acquire);
    const auto callbackBudgetMs = deviceSampleRate > 0.0
        ? (1000.0 * (double) numSamples / deviceSampleRate)
        : 0.0;
    const int protectedSamples=outputChainProcessor.getRecentProtectedSampleCount();
    recentProtectedOutputSamples.store(protectedSamples,std::memory_order_release);
    if(protectedSamples>0)dockProtection.store(true,std::memory_order_relaxed);
    recentNonFiniteOutputSamples.store (outputChainProcessor.getRecentNonFiniteSampleCount(), std::memory_order_release);
    recentCallbackDurationMs.store (callbackDurationMs, std::memory_order_release);
    maximumCallbackDurationMs.store(std::max(maximumCallbackDurationMs.load(std::memory_order_relaxed),callbackDurationMs),std::memory_order_relaxed);
    if(callbackBudgetMs>0&&callbackDurationMs>callbackBudgetMs)lateCallbackCount.fetch_add(1,std::memory_order_relaxed);
    recentCallbackBudgetMs.store (callbackBudgetMs, std::memory_order_release);
    recentCallbackLate.store (callbackBudgetMs > 0.0 && callbackDurationMs > callbackBudgetMs, std::memory_order_release);
}

void AudioEngine::audioDeviceAboutToStart (juce::AudioIODevice* device)
{
    if(playbackOutputManaged.load())
    {
        setPlaybackOutputHeld(true);playbackOutputRevalidation.store(true);
        // A newly opened device must start silent, rather than fading samples
        // intended for the previous physical output into its first block.
        playbackCurrentGains.fill(0.f);playbackHoldSettled.store(true,std::memory_order_release);
    }
    deviceRecovery.deviceStarting();
    primaryIsVirtualAvr.store(device && avr::isVirtualAvrOutput(device->getName().toWideCharPointer()),std::memory_order_release);
    if (device == nullptr)
        return;

    const auto sampleRate = device->getCurrentSampleRate();
    const auto sampleRateIsRequired = isRequiredOutputSampleRate (sampleRate);
    const auto correctionWasAwaitingDeviceStart = requiredOutputSampleRateCorrectionAwaitingDeviceStart.exchange (false, std::memory_order_acq_rel);
    const auto correctionOwnsThisStart = requiredOutputSampleRateCorrectionInProgress.load (std::memory_order_acquire)
        || correctionWasAwaitingDeviceStart;
    if (! correctionOwnsThisStart)
        requiredOutputSampleRateCorrectionAttempted.store (false, std::memory_order_release);
    requiredOutputSampleRateActive.store (sampleRateIsRequired, std::memory_order_release);
    measurementSession.audioDeviceAboutToStart (device);
    if (! sampleRateIsRequired)
    {
        audioDeviceRunning.store (false, std::memory_order_release);
        requestRequiredOutputSampleRate();
        return;
    }
    const auto blockSize = juce::jmax (64, device->getCurrentBufferSizeSamples());
    xtcProcessorGeometryRevision.fetch_add (1, std::memory_order_acq_rel);
    callbackSampleRate.store (sampleRate, std::memory_order_release);
    atmosProgrammeGain.prepare(sampleRate);
    maximumCallbackDurationMs.store(0,std::memory_order_relaxed);lateCallbackCount.store(0,std::memory_order_relaxed);
    callbackMaximumBlockSize.store (blockSize, std::memory_order_release);
    syncAuxOutputsToPrimaryTiming();
    prepareProcessingObjects (sampleRate, blockSize);
    ensureRoutingStateMatchesCurrentDevice();
    // A device restart invalidates all in-flight convolver histories. Do not
    // resume an old-to-new transition using stale partition state.
    std::unique_ptr<StaticStftProcessor> cancelledTransitionProcessor;
    cancelledTransitionProcessor =
        cancelStaticFilterTransitionLocked (true);
    staticStftProcessor->prepare (sampleRate, blockSize);
    staticXtcBypassSettled.store (false, std::memory_order_release);
    xtcProcessorGeometryRevision.fetch_add (1, std::memory_order_release);
    for (const auto& sink : auxOutputSinks)
        if (sink != nullptr)
            sink->prepareForPrimaryDevice (sampleRate, blockSize, sink->getAssignedOutputChannelCount());
    // The device lifecycle may already own its callback lock. Do not wait for
    // a delayed WASAPI driver here; the control timer retries after it exits.
    const bool loopbackStopped = loopbackCapture.stop(0);
    virtualAvrInput.stop();
    if (loopbackStopped || !isUsingWasapiInput()) restartLoopbackCaptureWithCallbacksPaused();
    audioDeviceRunning.store (true, std::memory_order_release);
}

bool AudioEngine::applyRequiredOutputSampleRate (juce::String& error)
{
    auto* device = deviceManager.getCurrentAudioDevice();
    if (device == nullptr)
    {
        requiredOutputSampleRateActive.store (false, std::memory_order_release);
        error.clear();
        return true;
    }

    if (isRequiredOutputSampleRate (device->getCurrentSampleRate()))
    {
        requiredOutputSampleRateActive.store (true, std::memory_order_release);
        error.clear();
        return true;
    }

    juce::AudioDeviceManager::AudioDeviceSetup setup;
    deviceManager.getAudioDeviceSetup (setup);
    setup.sampleRate = requiredOutputSampleRateHz;
    error = deviceManager.setAudioDeviceSetup (setup, true);
    if (error.isEmpty())
    {
        auto* reopenedDevice = deviceManager.getCurrentAudioDevice();
        if (reopenedDevice == nullptr || ! isRequiredOutputSampleRate (reopenedDevice->getCurrentSampleRate()))
            error = "The selected output device could not be opened at 48000 Hz.";
    }

    requiredOutputSampleRateActive.store (error.isEmpty(), std::memory_order_release);
    return error.isEmpty();
}

void AudioEngine::requestRequiredOutputSampleRate()
{
    if (! requiredOutputSampleRateCorrectionAttempted.exchange (true, std::memory_order_acq_rel)
        && ! requiredOutputSampleRateCorrectionPending.exchange (true, std::memory_order_acq_rel))
        triggerAsyncUpdate();
}

void AudioEngine::handleAsyncUpdate()
{
    requiredOutputSampleRateCorrectionPending.store (false, std::memory_order_release);
    if (isRequiredOutputSampleRate (getCurrentOutputSampleRate()))
    {
        requiredOutputSampleRateActive.store (true, std::memory_order_release);
        requiredOutputSampleRateCorrectionAttempted.store (false, std::memory_order_release);
        return;
    }

    requiredOutputSampleRateCorrectionInProgress.store (true, std::memory_order_release);
    requiredOutputSampleRateCorrectionAwaitingDeviceStart.store (true, std::memory_order_release);
    juce::String ignoredError;
    const auto applied = applyRequiredOutputSampleRate (ignoredError);
    requiredOutputSampleRateCorrectionInProgress.store (false, std::memory_order_release);
    if (! applied)
        requiredOutputSampleRateCorrectionAwaitingDeviceStart.store (false, std::memory_order_release);
    sendChangeMessage();
}

void AudioEngine::audioDeviceStopped()
{
    deviceRecovery.deviceStopped();
    audioDeviceRunning.store (false, std::memory_order_release);
    measurementSession.audioDeviceStopped();
    loopbackCapture.stop(0);
    virtualAvrInput.stop();
    cancelSpatialModeForDevice();
    std::unique_ptr<StaticStftProcessor> cancelledTransitionProcessor;
    cancelledTransitionProcessor =
        cancelStaticFilterTransitionLocked (true);
    staticStftProcessor->reset();
    staticXtcBypassSettled.store (false, std::memory_order_release);
    if (frontEndRuntime != nullptr)
        frontEndRuntime->reset();
    if (fadingFrontEndRuntime != nullptr)
        fadingFrontEndRuntime->reset();
    outputChainProcessor.reset();
    primaryTransportValid = 0; previousTransportCallbackMs = 0.0;
    for (const auto& sink : auxOutputSinks)
        if (sink != nullptr)
            sink->reset();
}

void AudioEngine::prepareProcessingObjects (double sampleRate, int maximumBlockSize)
{
    cancelSpatialModeForDevice();
    personal.reset();
    stereoPipeline->prepare(sampleRate, maximumBlockSize);
    inputPeaks.clear();
    refreshOutputTransport (true);
    currentTrGainLinear = juce::Decibels::decibelsToGain (trGainOffsetDb.load());
    // Source switches with an unchanged logical width reuse this allocation.
    const int inputCapacity = getActiveInputChannelCount()==16 ? int(avr::sceneChannels) : juce::jmax(1,getActiveInputChannelCount());
    inputBuffer.setSize (inputCapacity, maximumBlockSize);
    programBusBuffer.setSize (juce::jmax (programBusWidth, inputCapacity), maximumBlockSize);
    fadingProgramBusBuffer.setSize (juce::jmax (programBusWidth, inputCapacity), maximumBlockSize);
    postXtcBuffer.setSize (juce::jmax (programBusWidth, getActiveInputChannelCount()), maximumBlockSize);
    staticTransitionOldPostXtcBuffer.setSize (programBusWidth, maximumBlockSize);
    const auto reconnectCapacity = getPrimaryOutputChannelCount()
                                 + AuxOutputDeviceSink::maximumAssignedOutputChannels * (int) auxOutputSinks.size();
    const auto outputBufferChannels = juce::jmax (1,
                                                   juce::jmax (reconnectCapacity,
                                                               juce::jmax (getActiveOutputChannelCount(),
                                                                           (int) compiledRoutingPlan.outputChannels.size())));
    renderedOutputBuffer.setSize (outputBufferChannels, maximumBlockSize);
    spatialOutputBuffer.setSize(outputBufferChannels,maximumBlockSize);
    spatialUpmixBuffer.setSize(2,maximumBlockSize);
    spatialRoutedBuffer.setSize(outputBufferChannels,maximumBlockSize);
    spatialOriginalBuffer.setSize(maximumProcessorInputChannels,maximumBlockSize);
    spatialDelayedOriginalBuffer.setSize(maximumProcessorInputChannels,maximumBlockSize);
    spatialOriginalBuffer.clear();spatialDelayedOriginalBuffer.clear();spatialRoutedBuffer.clear();
    spatialAuxiliaryXtcDelay.setSize(juce::jmax(maximumProcessorInputChannels*2,outputBufferChannels),262145);
    spatialAuxiliaryXtcDelay.clear();
    spatialAuxiliaryPosition=spatialAuxiliaryValid=spatialAuxiliaryDelayFrom=spatialAuxiliaryDelayTo=0;
    spatialAuxiliaryDelayMix=1.0f;
    spatialInputBuffer.setSize(maximumProcessorInputChannels,maximumBlockSize);
    spatialInputView.setDataToReferTo(spatialInputBuffer.getArrayOfWritePointers(),maximumProcessorInputChannels,maximumBlockSize);
    if (spatialGraph) { spatialGraph->reset(); spatialWarmup=spatialGraph->warmupSamples(); spatialGraphMix=0.0f; }
    previousSpatialGraph.reset(); spatialEnableMix=0.0f;
    const auto retiredOutputMatrices=outputMatrixRuntime.resetForDevice();
    correctedExcitationBuffer.setSize(outputBufferChannels, maximumBlockSize);
    rawReferenceBuffer.setSize(outputBufferChannels, maximumBlockSize);
    // JUCE can allocate a channel pointer array when a narrowed view grows
    // again. Prepare each reconnect width here, then only vary sample length.
    outputViewsByWidth.clear();
    outputViewsByWidth.resize ((size_t) outputBufferChannels + 1);
    for (int width = 1; width <= outputBufferChannels; ++width)
    {
        auto& views = outputViewsByWidth[(size_t) width];
        views.rendered.setDataToReferTo (renderedOutputBuffer.getArrayOfWritePointers(), width, maximumBlockSize);
        views.excitation.setDataToReferTo (correctedExcitationBuffer.getArrayOfWritePointers(), width, maximumBlockSize);
        views.reference.setDataToReferTo (rawReferenceBuffer.getArrayOfWritePointers(), width, maximumBlockSize);
    }
    inputBlockView.setDataToReferTo (inputBuffer.getArrayOfWritePointers(),
                                     inputBuffer.getNumChannels(),
                                     maximumBlockSize);
    programBusBlockView.setDataToReferTo (programBusBuffer.getArrayOfWritePointers(),
                                          programBusBuffer.getNumChannels(),
                                          maximumBlockSize);
    fadingProgramBusBlockView.setDataToReferTo (
        fadingProgramBusBuffer.getArrayOfWritePointers(),
        fadingProgramBusBuffer.getNumChannels(),
        maximumBlockSize);
    postXtcBlockView.setDataToReferTo (postXtcBuffer.getArrayOfWritePointers(),
                                       postXtcBuffer.getNumChannels(),
                                       maximumBlockSize);
    staticTransitionOldPostXtcBlockView.setDataToReferTo (
        staticTransitionOldPostXtcBuffer.getArrayOfWritePointers(),
        staticTransitionOldPostXtcBuffer.getNumChannels(),
        maximumBlockSize);
    // Audio is stopped on this lifecycle path, so a superseded transition can
    // be destroyed and the active front end can be re-prepared in place.
    fadingFrontEndRuntime.reset();
    routingFrontEndTransitionMix = 1.0f;
    if (frontEndRuntime == nullptr)
        frontEndRuntime =
            std::make_unique<RoutingFrontEndRuntime>();
    juce::String frontEndError;
    if (! frontEndRuntime->prepare (compiledRoutingPlan,
                                    sampleRate,
                                    maximumBlockSize,
                                    frontEndError))
        juce::Logger::writeToLog (
            "Could not prepare the input/program routing runtime: "
            + frontEndError);
    outputChainProcessor.prepare (sampleRate, maximumBlockSize, compiledRoutingPlan.outputChannels.size());
    applyCompiledRoutingState();
}

void AudioEngine::applyCompiledRoutingState()
{
    outputChainProcessor.setConfig (compiledRoutingPlan.outputChannels);
    std::vector<juce::String> identities;identities.reserve(compiledRoutingPlan.outputChannels.size());
    for(size_t i=0;i<compiledRoutingPlan.outputChannels.size();++i)identities.push_back(outputChainProcessor.calibrationIdentity((int)i));
    physicalResponseIdentity=makePhysicalResponseCalibrationIdentity(compiledRoutingPlan.outputChannels,identities);
}

void AudioEngine::syncRuntimeStateToRouting()
{
    jassert (! audioDeviceRunning.load (std::memory_order_acquire));
    const auto sampleRate = deviceManager.getCurrentAudioDevice() != nullptr ? deviceManager.getCurrentAudioDevice()->getCurrentSampleRate() : 48000.0;
    const auto blockSize = deviceManager.getCurrentAudioDevice() != nullptr ? juce::jmax (64, deviceManager.getCurrentAudioDevice()->getCurrentBufferSizeSamples()) : 512;
    prepareProcessingObjects (sampleRate, blockSize);
    for (const auto& sink : auxOutputSinks)
        if (sink != nullptr)
            sink->prepareForPrimaryDevice (sampleRate, blockSize, sink->getAssignedOutputChannelCount());
}

void AudioEngine::copyInputChannelsToBuffer (const float* const* inputChannelData,
                                              int numInputChannels,
                                              int numSamples,
                                              juce::AudioBuffer<float>& destination)
{
    auto nonFiniteInputSamples = 0;

    if (isUsingVirtualAvrInput())
    {
        virtualAvrInput.read (destination.getArrayOfWritePointers(), destination.getNumChannels(), numSamples);
        recentNonFiniteInputSamples.store (0, std::memory_order_release);
        return;
    }

    if (inputChannelData == nullptr)
    {
        recentNonFiniteInputSamples.store (0, std::memory_order_release);
        if (isUsingWasapiInput())
            loopbackCapture.readInto (destination, numSamples);
        return;
    }

    if (isUsingWasapiInput())
    {
        loopbackCapture.readInto (destination, numSamples);
        recentNonFiniteInputSamples.store (0, std::memory_order_release);
        return;
    }

    for (int channel = 0; channel < juce::jmin (numInputChannels, destination.getNumChannels()); ++channel)
    {
        if (inputChannelData[channel] != nullptr)
        {
            auto* destinationSamples = destination.getWritePointer (channel);
            for (int sample = 0; sample < numSamples; ++sample)
                destinationSamples[sample] = sanitiseRealtimeSample (inputChannelData[channel][sample], nonFiniteInputSamples);
        }
    }

    recentNonFiniteInputSamples.store (nonFiniteInputSamples, std::memory_order_release);
}

void AudioEngine::renderPostXtcBus (const juce::AudioBuffer<float>& programBus,
                                    juce::AudioBuffer<float>& postXtc)
{
    if (isSpeakerOutputSuppressed())
    {
        staticXtcBypassSettled.store (false, std::memory_order_release);
        postXtc.clear();
        return;
    }

    const auto bypassTrimLinear = !isSpeakerModeActive() || (spatialGraph&&spatialGraph->design().configuration.fixedRmsGain)
        ? 1.0f : bypassGainLinear.load (std::memory_order_acquire);
    const auto copyProgramBusToPostXtc = [&]()
    {
        const auto channels = juce::jmin (postXtc.getNumChannels(), programBus.getNumChannels());
        for (int channel = 0; channel < channels; ++channel)
            postXtc.copyFrom (channel, 0, programBus, channel, 0, programBus.getNumSamples());
    };

    if (! staticStftProcessor->hasFilters())
    {
        copyProgramBusToPostXtc();
        if (xtcBypassed.load (std::memory_order_acquire))
            postXtc.applyGain ((float) bypassTrimLinear);
        staticXtcBypassSettled.store (
            xtcBypassed.load (std::memory_order_acquire),
            std::memory_order_release);
    }
    else if (staticFilterTransitionActive
             && staticStftTransitionOldProcessor != nullptr
             && staticStftTransitionOldProcessor->hasFilters())
    {
        staticXtcBypassSettled.store (false, std::memory_order_release);
        // Both processors and this scratch buffer were fully prepared on the
        // control/worker paths. The callback only advances their preallocated
        // state and linearly mixes samples; it neither allocates nor locks.
        const auto newProcessorWasReady =
            staticStftProcessor->isReadyForActiveFilterTransition();
        staticStftProcessor->process (programBus, postXtc, bypassTrimLinear);
        staticStftTransitionOldProcessor->process (
            programBus, staticTransitionOldPostXtcBlockView, bypassTrimLinear);

        if (! newProcessorWasReady)
        {
            for (int channel = 0; channel < 2; ++channel)
                postXtc.copyFrom (channel, 0,
                                  staticTransitionOldPostXtcBlockView,
                                  channel, 0, postXtc.getNumSamples());
            return;
        }

        if (staticFilterTransitionFadeRemainingSamples <= 0
            && staticFilterTransitionMix <= 0.0f)
        {
            staticFilterTransitionFadeRemainingSamples = juce::jmax (
                1, (int) std::round (
                       callbackSampleRate.load (std::memory_order_acquire)
                           * staticFilterTransitionSeconds));
            staticFilterTransitionStepPerSample = 1.0f
                                               / (float) staticFilterTransitionFadeRemainingSamples;
        }

        auto mix = staticFilterTransitionMix;
        for (int sample = 0; sample < postXtc.getNumSamples(); ++sample)
        {
            if (staticFilterTransitionFadeRemainingSamples > 0)
            {
                mix = juce::jmin (1.0f, mix + staticFilterTransitionStepPerSample);
                --staticFilterTransitionFadeRemainingSamples;
            }

            for (int channel = 0; channel < 2; ++channel)
            {
                const auto oldSample = staticTransitionOldPostXtcBlockView.getSample (channel, sample);
                const auto newSample = postXtc.getSample (channel, sample);
                postXtc.setSample (channel, sample,
                                   oldSample * (1.0f - mix) + newSample * mix);
            }
        }
        staticFilterTransitionMix = mix;

        if (staticFilterTransitionFadeRemainingSamples <= 0)
        {
            staticFilterTransitionMix = 1.0f;
            staticFilterTransitionStepPerSample = 0.0f;
            recommendedXtcInputGainDb.store (
                staticFilterTransitionTargetRecommendedXtcInputGainDb,
                std::memory_order_release);
            hasRecommendedXtcInputGain.store (
                staticFilterTransitionTargetHasRecommendedXtcInputGain,
                std::memory_order_release);
            // Keep the old processor owned for a later control-path reclaim.
            // Destroying its FFT banks here would violate callback safety.
            const auto completedTransitionId =
                activeStaticFilterTransitionId.load (std::memory_order_relaxed);
            if (completedTransitionId != 0)
                completedStaticFilterTransitionId.store (
                    completedTransitionId, std::memory_order_release);
            activeStaticFilterTransitionId.store (0, std::memory_order_release);
            staticFilterTransitionActive = false;
            if (staticFilterTransitionBypassPending)
            {
                staticStftProcessor->setBypassed (true);
                staticFilterTransitionBypassPending = false;
            }
        }
    }
    else
    {
        staticStftProcessor->process (programBus, postXtc, bypassTrimLinear);
        staticXtcBypassSettled.store (
            staticStftProcessor->isDirectBypassActive(),
            std::memory_order_release);
    }
}

int AudioEngine::getActiveChannelCount (bool inputs) const noexcept
{
#if defined(SPARC_GUARD_REVIEW_APP)
    if(reviewDeviceChannels>0)return reviewDeviceChannels;
#endif
    if (inputs && isUsingExternalInput())
        return getActiveInputChannelCount();

    if (auto* device = deviceManager.getCurrentAudioDevice())
    {
        const auto channels = inputs ? device->getActiveInputChannels()
                                     : device->getActiveOutputChannels();
        return channels.countNumberOfSetBits();
    }

    return 0;
}

int AudioEngine::getPrimaryOutputChannelCount() const noexcept
{
    if (! deviceRecovery.isAudioAllowed())
        return confirmedPrimaryOutputChannels.load (std::memory_order_acquire);
    return getActiveChannelCount (false);
}

int AudioEngine::getAuxOutputChannelCount() const noexcept
{
    auto count = 0;
    for (const auto& sink : auxOutputSinks)
        if (sink != nullptr)
            count += sink->getAssignedOutputChannelCount();

    return count;
}

int AudioEngine::getAuxOutputChannelCountBefore (int index) const noexcept
{
    auto count = 0;
    const auto boundedIndex = juce::jlimit (0, (int) auxOutputSinks.size(), index);
    for (int sinkIndex = 0; sinkIndex < boundedIndex; ++sinkIndex)
        if (auxOutputSinks[(size_t) sinkIndex] != nullptr)
            count += auxOutputSinks[(size_t) sinkIndex]->getAssignedOutputChannelCount();

    return count;
}

void AudioEngine::refreshOutputTransport (bool force)
{
    // Declare owners before the lock so retirement also runs unlocked.
    std::unique_ptr<juce::AudioBuffer<float>> prepared;
    std::vector<std::pair<AuxOutputDeviceSink*, std::uint64_t>> timingSnapshots;
    for (;;)
    {
        const juce::ScopedLock primaryLock (deviceManager.getAudioCallbackLock());
        if (timingSnapshots.capacity() < auxOutputSinks.size())
        {
            const auto count = auxOutputSinks.size();
            const juce::ScopedUnlock unlock (deviceManager.getAudioCallbackLock());
            timingSnapshots.reserve (count);
            continue;
        }
        timingSnapshots.clear();
        auto* primary = deviceManager.getCurrentAudioDevice();
        const int block = primary != nullptr ? std::max (1, primary->getCurrentBufferSizeSamples()) : 512;
        const int latency = primary != nullptr ? std::max (0, primary->getOutputLatencyInSamples()) : 0;
        int largestBlock = block, largestLatency = latency;
        int requiredPresentation = OutputTransportTiming::devicePresentationFloor (block, latency);
        std::uint64_t signature = (std::uint64_t) block * 65537 + latency;
        bool hasAux = false;
        for (const auto& sink : auxOutputSinks)
        {
            if (sink == nullptr || sink->getAssignedOutputChannelCount() <= 0) continue;
            const auto timing = sink->getTimingSnapshot();
            const auto revision = timing.revision;
            timingSnapshots.emplace_back (sink.get(), revision);
            hasAux = true;
            largestBlock = std::max (largestBlock, timing.block);
            largestLatency = std::max (largestLatency, timing.latency);
            // Each device needs its own buffer headroom plus its driver delay.
            // Combining the largest block of one device with the largest delay of
            // another adds latency that neither output actually requires.
            requiredPresentation = std::max (requiredPresentation,
                OutputTransportTiming::devicePresentationFloor (timing.block, timing.latency));
            signature = signature * 1099511628211ULL + revision + 1;
        }
        const int presentation = hasAux ? requiredPresentation : 0;
        const int delay = hasAux ? presentation - latency : 0;
        const int channels = std::max (1, getPrimaryOutputChannelCount());
        const OutputTransportTiming::InstalledShape installed {
            commonOutputPresentationFrames.load(), primaryTransportDelay,
            primaryTransportHistory ? primaryTransportHistory->getNumChannels() : 0, outputTransportSignature
        };
        const OutputTransportTiming::InstalledShape requested {
            presentation, delay, channels, signature
        };
        const auto transition = OutputTransportTiming::classifyTransition (
            installed, requested, force);
        if (! transition.publishAuxiliaryTiming) return;

        // This is a control boundary. Independent aux callbacks never take primaryLock.
        // Do not join loopback here. All storage is prepared before callbacks resume.
        if (transition.resetPrimaryHistory())
        {
            const int samples = std::max (1, delay + 1);
            if (! prepared || prepared->getNumChannels() != channels
                           || prepared->getNumSamples() != samples)
            {
                // Only the dimensions survive. Re-read devices, revisions and
                // installed state on re-entry, even for a forced transition.
                const juce::ScopedUnlock unlock (deviceManager.getAudioCallbackLock());
                prepared = std::make_unique<juce::AudioBuffer<float>> (channels, samples);
                prepared->clear();
                continue;
            }
            if (measurementSession.isMeasurementCaptureActive())
                measurementSession.failMeasurementForDeviceLoss();
            primaryTransportHistory.swap (prepared);
            primaryTransportDelay = delay;
            primaryTransportPosition = 0; primaryTransportValid = 0;
            previousTransportCallbackMs = 0.0; previousTransportBlockSize = 0;
            transportFadeSamples = hasAux ? 128 : 0;
            publishedPrimaryTransportDelayFrames.store (delay, std::memory_order_release);
            transportHistoryResetCount.fetch_add (1, std::memory_order_relaxed);
        }
        else transportHistoryPreserveCount.fetch_add (1, std::memory_order_relaxed);
        for (const auto& snapshot : timingSnapshots)
            snapshot.first->setCommonPresentationFrames (presentation, snapshot.second);
        commonOutputPresentationFrames.store (presentation);
        outputTransportSignature = signature;
        transportEventSequence.fetch_add (1, std::memory_order_seq_cst);
        lastTransportChangeMs.store (juce::Time::currentTimeMillis(), std::memory_order_seq_cst);
        lastPrimaryBufferFrames.store (block, std::memory_order_seq_cst);
        lastPrimaryDriverLatencyFrames.store (latency, std::memory_order_seq_cst);
        lastLargestBufferFrames.store (largestBlock, std::memory_order_seq_cst);
        lastLargestDriverLatencyFrames.store (largestLatency, std::memory_order_seq_cst);
        lastPresentationBeforeFrames.store (installed.presentationFrames, std::memory_order_seq_cst);
        lastPresentationAfterFrames.store (presentation, std::memory_order_seq_cst);
        lastPrimaryDelayBeforeFrames.store (installed.primaryDelayFrames, std::memory_order_seq_cst);
        lastPrimaryDelayAfterFrames.store (delay, std::memory_order_seq_cst);
        lastTransportTransitionReason.store ((int) transition.primary, std::memory_order_seq_cst);
        transportEventSequence.fetch_add (1, std::memory_order_seq_cst);
        return;
    }
}

bool AudioEngine::retireAvrInputHistory(int source,std::uint64_t epoch) noexcept
{
    if(source==observedAvrSource && (source!=1 || epoch==observedAvrEpoch))return true;
    // Scene consumes the same epoch itself. Its output still crosses physical
    // filters and independently clocked transports, whose history also expires.
    if (frontEndRuntime) frontEndRuntime->resetHistory();
    if (fadingFrontEndRuntime) fadingFrontEndRuntime->resetHistory();
    outputChainProcessor.resetInputHistory();
    outputMatrixRuntime.resetInputHistory();
    spatialAuxiliaryValid=0;
    const bool currentOk=staticStftProcessor->resetInputHistory();
    const bool oldOk=!staticStftTransitionOldProcessor || staticStftTransitionOldProcessor->resetInputHistory();
    if(!currentOk || !oldOk)return false;
    observedAvrSource=source;observedAvrEpoch=epoch;
    inputTransportEpochPending=true;
    return true;
}

void AudioEngine::dispatchOutputTransport (juce::AudioBuffer<float>& source, float* const* outputs,
                                            int channels, int samples, double callbackMs) noexcept
{
    if (samples <= 0) return;
    const double rate = std::max (1.0, callbackSampleRate.load());
    const double periodMs = 1000.0 * previousTransportBlockSize / rate;
    const bool firstCallback = previousTransportCallbackMs == 0.0;
    const bool newEpoch = firstCallback || inputTransportEpochPending
        || callbackMs - previousTransportCallbackMs > periodMs + std::max (periodMs * 0.5, 1.0);
    inputTransportEpochPending=false;
    if (newEpoch && ! firstCallback)
    {
        transportCallbackEpochResetCount.fetch_add (1, std::memory_order_relaxed);
        lastTransportCallbackEpochMs.store ((std::int64_t) callbackMs, std::memory_order_release);
    }
    // Back-to-back requests still represent consecutive blocks of audio.
    // Credit an early block on the sample timeline so the following normal
    // two-block wait cannot repeatedly flush the entire primary delay line.
    if (! firstCallback && ! newEpoch
        && callbackMs < previousTransportCallbackMs + periodMs * 0.5)
        callbackMs = previousTransportCallbackMs + periodMs;
    previousTransportCallbackMs = callbackMs; previousTransportBlockSize = samples;
    if (newEpoch)
    {
        // Valid-frame count discards history without clearing/allocating in realtime.
        primaryTransportValid = 0;
        transportFadeSamples = primaryTransportDelay > 0 ? 128 : 0;
    }
    for (int sample = 0; sample < samples && transportFadeSamples > 0; ++sample)
    {
        const float gain = (128 - transportFadeSamples--) / 128.0f;
        for (int channel = 0; channel < source.getNumChannels(); ++channel)
            source.setSample (channel, sample, source.getSample (channel, sample) * gain);
    }
    auto offset = channels;
    for (const auto& sink : auxOutputSinks)
    {
        if (sink == nullptr) continue;
        const auto count = sink->getAssignedOutputChannelCount();
        sink->pushFromOutputSlice (source, offset, count, samples, callbackMs, newEpoch);
        offset += count;
    }
    if (primaryTransportDelay == 0)
    {
        copyRenderedOutputToPrimaryDevice (source, outputs, channels, samples);
        return;
    }
    for (int sample = 0; sample < samples; ++sample)
    {
        const auto read = (primaryTransportPosition + 1) % primaryTransportHistory->getNumSamples();
        for (int channel = 0; channel < channels; ++channel)
        {
            float value = 0.0f;
            if (channel < primaryTransportHistory->getNumChannels())
            {
                if (primaryTransportValid >= primaryTransportDelay)
                    value = primaryTransportHistory->getSample (channel, read);
                primaryTransportHistory->setSample (channel, primaryTransportPosition,
                    channel < source.getNumChannels() ? source.getSample (channel, sample) : 0.0f);
            }
            if (outputs != nullptr && outputs[channel] != nullptr) outputs[channel][sample] = value;
        }
        primaryTransportPosition = read;
        primaryTransportValid = std::min (primaryTransportDelay, primaryTransportValid + 1);
    }
}

void AudioEngine::syncAuxOutputsToPrimaryTiming()
{
    auto* device = deviceManager.getCurrentAudioDevice();
    if (device == nullptr)
        return;

    for (int index = 0; index < (int) auxOutputSinks.size(); ++index)
    {
        auto& sink = auxOutputSinks[(size_t) index];
        if (sink == nullptr)
            continue;

        juce::String error;
        if (! sink->syncDeviceTiming (device->getCurrentSampleRate(), device->getCurrentBufferSizeSamples(), error) && error.isNotEmpty())
            juce::Logger::writeToLog ("Additional output " + juce::String (index + 1) + " timing sync failed: " + error);
    }
}

void AudioEngine::copyRenderedOutputToPrimaryDevice (const juce::AudioBuffer<float>& renderedOutput,
                                                      float* const* outputChannelData,
                                                      int numOutputChannels,
                                                     int numSamples) noexcept
{
    if (outputChannelData == nullptr || numOutputChannels <= 0 || numSamples <= 0)
        return;

    for (int channel = 0; channel < numOutputChannels; ++channel)
    {
        if (outputChannelData[channel] == nullptr)
            continue;

        if (channel < renderedOutput.getNumChannels())
            juce::FloatVectorOperations::copy (outputChannelData[channel],
                                                renderedOutput.getReadPointer (channel),
                                               numSamples);
        else
            juce::FloatVectorOperations::clear (outputChannelData[channel], numSamples);
    }
}

void AudioEngine::restartLoopbackCaptureForCurrentDevice(bool authorizeAvr)
{
    // Stopping only flips atomics and joins the WASAPI producer. Do it before
    // taking the primary callback lock; readInto() observes running=false and
    // no longer touches the ring while the worker is being joined.
    const bool loopbackStopped = loopbackCapture.stop();
    virtualAvrInput.stop();

    if (!loopbackStopped && isUsingWasapiInput()) return;

    if (! isUsingExternalInput())
        return;

    const juce::ScopedLock lock (deviceManager.getAudioCallbackLock());
    inputPeaks.clear();
    if(authorizeAvr&&isUsingVirtualAvrInput())
    {
        if(auto* output=deviceManager.getCurrentAudioDevice())if(!primaryIsVirtualAvr.load())virtualAvrInput.start(output->getCurrentSampleRate(),true,output->getCurrentBufferSizeSamples());
        return;
    }
    restartLoopbackCaptureWithCallbacksPaused();
}

void AudioEngine::restartLoopbackCaptureWithCallbacksPaused()
{
    // start() clears its producer/consumer ring before launching the capture
    // thread. The caller has already stopped the producer, and the primary
    // callback must remain paused for this reset so readInto() cannot race it.
    if (isUsingVirtualAvrInput())
    {
        if (auto* output = deviceManager.getCurrentAudioDevice())
        {
            if (! primaryIsVirtualAvr.load(std::memory_order_acquire))
                virtualAvrInput.start (output->getCurrentSampleRate(),false,output->getCurrentBufferSizeSamples());
        }
        return;
    }
    if (! isUsingWasapiInput())
        return;

    auto* device = deviceManager.getCurrentAudioDevice();
    if (device == nullptr)
    {
        loopbackCapture.stop(0);
    virtualAvrInput.stop();
        return;
    }

    juce::String error;
    const auto sampleRate = device->getCurrentSampleRate();
    const auto outputCallbackMs = sampleRate > 0.0
        ? 1000.0 * (double) device->getCurrentBufferSizeSamples() / sampleRate
        : 0.0;
    const auto requestedLatencyMs = loopbackTargetLatencyMs.load (std::memory_order_acquire);
    const auto effectiveLatencyMs = juce::jmax (requestedLatencyMs, outputCallbackMs * 2.0);
    loopbackCapture.start (getInputSourceMode()==ProcessorInputSourceMode::wasapiPhysicalInput?physicalCaptureDeviceId:loopbackCaptureDeviceId,
                           sampleRate,
                           requestedLatencyMs,
                           effectiveLatencyMs,
                           outputCallbackMs,
                           error,getInputSourceMode()==ProcessorInputSourceMode::wasapiPhysicalInput?WasapiSourceKind::physicalCapture:WasapiSourceKind::renderLoopback);
}

void AudioEngine::connectVirtualAvrInput()
{
    if (! isUsingVirtualAvrInput() || measurementSession.isMeasurementWorkflowBusy()) return;
    const auto status=virtualAvrInput.diagnostics();if(status.connected||status.connecting)return;
    virtualAvrInput.stop();
    const juce::ScopedLock lock (deviceManager.getAudioCallbackLock());
    if (auto* output = deviceManager.getCurrentAudioDevice())
        if (! primaryIsVirtualAvr.load(std::memory_order_acquire))
            virtualAvrInput.start (output->getCurrentSampleRate(),true,output->getCurrentBufferSizeSamples());
}

bool AudioEngine::isUsingWasapiInput() const noexcept
{
    const auto mode=getInputSourceMode();
    return mode==ProcessorInputSourceMode::wasapiSystemLoopback||mode==ProcessorInputSourceMode::wasapiPhysicalInput;
}
} // namespace xtc
