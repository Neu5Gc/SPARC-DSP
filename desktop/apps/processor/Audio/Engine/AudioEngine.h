#pragma once
#include "Audio/Spatial/LiveSources.h"

#include "JuceIncludes.h"
#include "Audio/FileInput/BuiltinMultichannelPlayer.h"
#include "Spatialization/NextGenStereoPipeline.h"
#include "PersonalStereo.h"
#include "ChainHeadroomMonitor.h"
#include "InputPeakBank.h"
#include "AtmosProgrammeGain.h"
#include "Audio/AudioDeviceRecovery.h"

#include "Audio/Spatial/SpatialGraph.h"
#include "Audio/Spatial/SpatialOutputRouter.h"
#include "Audio/Spatial/PreparedOutputMatrices.h"
#include "Audio/Spatial/OutputMatrixRuntime.h"
#include "Audio/Routing/InputStageProcessor.h"
#include "Audio/Routing/OutputChainProcessor.h"
#include "Audio/Routing/BrirPlant.h"
#include "Audio/Convolution/StaticStftProcessor.h"
#include "Audio/Loopback/WasapiLoopbackCapture.h"
#include "Audio/VirtualAvr/VirtualAvrInput.h"
#include "Audio/Output/AuxOutputDeviceSink.h"
#include "Routing/RoutingCompiler.h"
#include "MeasurementAudioEngine.h"

#include <atomic>
#include <future>
#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

namespace xtc
{
struct AudioEngineTestAccess;

struct NextGenDspSettings
{
    bool robustPoseTracker=true, dualPathUpmixer=true, fine32DynamicRenderer=true, anchorXtcRenderer=true;
    static constexpr NextGenDspSettings bypass() noexcept {return {false,false,false,false};}
    constexpr unsigned bits() const noexcept
    {
        return unsigned(robustPoseTracker)|(unsigned(dualPathUpmixer)<<1)
            |(unsigned(fine32DynamicRenderer)<<2)|(unsigned(anchorXtcRenderer)<<3);
    }
};
struct NextGenSigma
{
    float sigma_pos_mm=0, sigma_rot_deg=0;
    unsigned flags=head_tracking::PoseUncertaintySnapshot::invalid;
};

struct AudioStageDiagnostics
{
    // 0=bypassed/inactive, 1=active, 2=warming, 3=fault. Costs are last-block
    // CPU time, not signal delay. Latencies are prepared sample counts.
    int state = 0, latencySamples = 0;
    double processMs = 0.0;
    float peakDb = -160.0f;
};

struct RealtimeAudioDiagnostics
{
    int nonFiniteInputSamples = 0;
    int protectedOutputSamples = 0;
    int nonFiniteOutputSamples = 0;
    float inputPeakDb = -160.0f;
    float programBusPeakDb = -160.0f;
    float postXtcPeakDb = -160.0f;
    float renderedOutputPeakDb = -160.0f;
    float primaryDevicePeakDb = -160.0f;
    bool audioRunning = false, outputRateReady = false, programSuppressed = false;
    bool playbackOutputHeld = false;
    std::uint64_t callbackCount = 0;
    double callbackDurationMs = 0.0;
    double callbackBudgetMs = 0.0;
    double sampleRateHz = 0.0;
    bool callbackLate = false, unifiedScene = false;
    int commonPresentationFrames = 0;
    int primaryTransportDelayFrames = 0;
    int spatialWarmupSamples = 0;
    int spatialLatencySamples = 0;
    int spatialPluginLatencySamples = 0;
    // Input/Upmix, binaural target, room transfer, Headphone EQ,
    // physical Speaker XTC, C/D routing, final output processing.
    std::array<AudioStageDiagnostics, 7> stages;
    int spatialReferenceSamples = 0, spatialFaultCode = 0;
    int outputMatrixWarmupSamples = 0, outputMatrixFaultCode = 0;
    int appliedBrirTrimSamples = 0, appliedTargetTrimSamples = 0;
    int suggestedBrirTrimSamples = 0, suggestedTargetTrimSamples = 0;
    double spatialGainDb = 0.0, spatialHeadroomDb = 0.0;
    double loopbackBufferedMs = 0.0, loopbackTargetMs = 0.0;
    bool loopbackActive = false, spatialTransitionActive = false;
    std::uint64_t transportHistoryResets = 0;
    std::uint64_t transportHistoryPreserves = 0;
    std::uint64_t transportCallbackEpochResets = 0;
    std::int64_t lastTransportCallbackEpochMs = 0;
    std::int64_t lastTransportChangeMs = 0;
    int lastPrimaryBufferFrames = 0, lastPrimaryDriverLatencyFrames = 0;
    int lastLargestBufferFrames = 0, lastLargestDriverLatencyFrames = 0;
    int lastPresentationBeforeFrames = 0, lastPresentationAfterFrames = 0;
    int lastPrimaryDelayBeforeFrames = 0, lastPrimaryDelayAfterFrames = 0;
    int lastTransportTransitionReason = 0;
    std::uint64_t callbackLateCount=0;
    double callbackMaximumMs=0;
    std::uint64_t sceneWorkerSubmitted=0,sceneWorkerConsumed=0,sceneWorkerFallback=0;
    int sceneWorkers=0;
};

enum class ProcessorInputSourceMode
{
    physicalInput = 0,
    wasapiSystemLoopback = 1,
    virtualAvr = 2,
    wasapiPhysicalInput = 3,
    filePlayer = 4
};

class AudioEngine : public juce::AudioIODeviceCallback,
                    public juce::ChangeBroadcaster,
                    private juce::AsyncUpdater,
                    private juce::Timer
{
public:
    // Install after device preparation with callbacks stopped. Keep room data
    // alive across device restarts. Config changes can be published live.
    using StereoPipeline = spatial::NextGenStereoPipeline;
    bool installNextGenRoom(const spatial::VirtualRoomBank& bank) noexcept {return stereoPipeline->installRoom(bank);}
    bool installNextGenBeat(const StereoPipeline::Beat::Bank& bank) noexcept {return stereoPipeline->setBeatBank(bank);}
    bool setNextGenStereo(StereoPipeline::Config c) noexcept {return stereoPipeline->setConfig(c);}
    enum class ListeningMode { front, livingRoom };
    void setSeatTracking(bool enabled) noexcept { trackSeat.store(enabled); }
    bool selectListeningMode(ListeningMode, const StereoPipeline::Beat::Bank&, bool tracking=false);
    int personalProfile() const noexcept {return personal.selected.load();}
    void selectPersonalProfile(int id) noexcept
    {
        personal.heard.store(-1);
        personal.selected.store(id>=0 && id<9?id:-1);
    }
    bool auditioned(int id) const noexcept {return personal.heard.load()==id && recentProgramBusPeakDb.load()>-75.f;}
    void setNextGenDspSettings(NextGenDspSettings) noexcept;
    NextGenDspSettings getNextGenDspSettings() const noexcept;
    NextGenSigma getNextGenSigma() const noexcept;
    // Serialized producer, same monotonic clock as JUCE high resolution milliseconds / 1000.
    void receiveNextGenPose(const head_tracking::RobustPoseInput&,double endSeconds) noexcept;
    static constexpr float minimumXtcInputGainDb = -80.0f;
    static constexpr float maximumXtcInputGainDb = 12.0f;

    struct PreparedStaticFilterInstall
    {
        std::unique_ptr<StaticStftProcessor> processor;
        std::uint64_t geometryRevision = 0;
        float recommendedXtcInputGainDb = 0.0f;
        bool hasRecommendedXtcInputGain = false;
        std::shared_ptr<const spatial::RmsFirBank> rmsReference;
        void useRmsReference(std::shared_ptr<const spatial::RmsFirBank> reference)
        {rmsReference=std::move(reference);if(processor)processor->setRmsReference(rmsReference);}

        bool isValid() const noexcept
        {
            return processor != nullptr && processor->hasFilters();
        }
    };

    // Called before publishing any member; also retains the reference after a
    // prepared processor is consumed, for device re-preparation and Project restore.
    template<class Bank> static void shareTrackingRmsReference(Bank& bank)
    {
        if(bank.size()!=5||!bank[2]||!bank[2]->rmsReference)return;
        const auto reference=bank[2]->rmsReference;
        for(auto& entry:bank)if(entry)entry->useRmsReference(reference);
    }

    enum class ActiveStaticFilterInstallResult
    {
        installed,
        invalidPreparedState,
        geometryChanged,
        transitionBusy,
        cleanBypassRequired,
        latencyMismatch
    };

    enum class StaticFilterTransitionState
    {
        pending,
        completed,
        cancelled
    };

    AudioEngine();
    ~AudioEngine() override;

    bool initialise (juce::String& error,
                     const juce::String& savedDeviceStateXml = {},
                     const std::vector<juce::String>& savedAuxOutputDeviceStateXmls = {},
                     int auxOutputDeviceCountToRestore = 0);
    juce::AudioDeviceManager& getDeviceManager() noexcept;
    juce::AudioDeviceManager& getAuxOutputDeviceManager (int index) noexcept;
    juce::AudioFormatManager& getFormatManager() noexcept;
    MeasurementAudioEngine& getMeasurementSession() noexcept;
    static std::vector<LoopbackCaptureDevice> getAvailableSystemLoopbackDevices();
    static std::vector<LoopbackCaptureDevice> getAvailablePhysicalCaptureDevices();
    BuiltinMultichannelPlayer& fileInput() noexcept { return player; }
    const BuiltinMultichannelPlayer& fileInput() const noexcept { return player; }
    void setInputSourceMode (ProcessorInputSourceMode mode, const juce::String& loopbackDeviceId = {},bool authorizeAvr=false);
    void setLoopbackTargetLatencyMs (double latencyMs);
    ProcessorInputSourceMode getInputSourceMode() const noexcept;
    void connectVirtualAvrInput();
    bool mat21TestEnabled() const noexcept {return virtualAvrInput.mat21TestEnabled();}
    void setMat21Test(bool enable) noexcept {virtualAvrInput.setMat21Test(enable);}
    avr::Diagnostics getVirtualAvrDiagnostics() const
    {
        auto d=virtualAvrInput.diagnostics();
        // During queue priming the empty scene has no FL/FR identity. Only
        // present renderer warnings for the segment the callback has seen.
        const bool live = d.receiving && inputMetersMatch (d.sourceEpoch);
        if(primaryIsVirtualAvr.load()){d.renderBlocked=true;d.renderBlockReason="Select a physical output device; SPARC Virtual AVR supplies input.";}
        else if(live&&!d.renderBlocked&&avrStereoFrontsBlocked.load()){d.renderBlocked=true;d.renderBlockReason="Downmix OFF: this input has no identified FL/FR PCM or static BED channels. Output is silent; enable Downmix to render the complete channel/object scene.";}
        else if(live&&!d.renderBlocked&&avrSpatialBypassBlocked.load()){d.renderBlocked=true;d.renderBlockReason="Spatial bypass accepts PCM only. Select PCM Stereo/5.1/7.1 in Windows input, or another PCM source. Atmos objects are muted; no automatic downmix.";}
        else if(live&&!d.renderBlocked&&avrSceneRequired.load()){d.renderBlocked=true;d.renderBlockReason="Input received, but no Scene renderer is installed. Check Renderer preparation / installation status; object output is muted.";}
        if(d.renderBlocked&&d.message.find(d.renderBlockReason)!=0)d.message=d.renderBlockReason+" "+d.message;
        return d;
    }
    bool isUsingVirtualAvrInput() const noexcept { return getInputSourceMode() == ProcessorInputSourceMode::virtualAvr; }
    bool isUsingExternalInput() const noexcept { return getInputSourceMode() != ProcessorInputSourceMode::physicalInput; }
    juce::String getLoopbackDeviceId() const;
    juce::String getPhysicalCaptureDeviceId() const;
    // Startup preferences only; restore inactive selections without opening a device.
    void restoreInputDeviceSelections(juce::String loopback,juce::String capture);
    bool isUsingPhysicalInput() const noexcept {return getInputSourceMode()==ProcessorInputSourceMode::physicalInput||getInputSourceMode()==ProcessorInputSourceMode::wasapiPhysicalInput;}
    LoopbackCaptureDiagnostics getLoopbackCaptureDiagnostics() const;
    bool requestDeviceRecovery();
    juce::String getDeviceRecoveryStatus() const;
    // Control-thread snapshot for deferred saved-routing restoration.
    bool isRoutingRestoreReady() noexcept;
    std::uint64_t getRoutingRestoreGeneration() const noexcept
    { return xtcProcessorGeometryRevision.load (std::memory_order_acquire); }

    /** Builds all static convolution partitions and runtime storage without
        taking the audio callback lock. Intended for an existing worker job. */
    std::shared_ptr<PreparedStaticFilterInstall> prepareStaticFilterInstall (
        const DesignedFilterSet&) const;
    std::shared_ptr<const spatial::RmsFirBank> getRendererXtcCoefficients();
    bool enqueueScenePose(const spatial::ScenePoseEvent&);
    bool enqueueSceneListener(const spatial::ListenerRotation&);
    bool enqueueScenePhysicalListener(const std::shared_ptr<spatial::SpatialGraph>&,const spatial::ListenerRotation&,
                                      std::shared_ptr<const spatial::RmsFirBank>);
    bool enqueueSceneListenerPose(const spatial::ListenerPose&);
    juce::String getSceneTrackingStatus();
    /** Publishes a fully prepared static processor. Returns false when the
        device geometry changed while the state was being prepared. */
    bool installPreparedStaticFilters (
        std::shared_ptr<PreparedStaticFilterInstall>,
        bool startBypassed);
    /** Installs a prepared static filter through an active old-FIR to new-FIR
        transition. The current FIR remains audible until the new convolver is
        warm, then the callback performs a 50 ms linear crossfade. With no
        audible active FIR, no running callback, or a diagnostic direct-output
        override it falls back to the normal staged install. A
        rejected request never consumes the prepared processor, so a busy
        transition can be retried without another worker allocation. */
    ActiveStaticFilterInstallResult installPreparedStaticFiltersWithActiveCrossfade (
        const std::shared_ptr<PreparedStaticFilterInstall>&,
        bool startBypassed,
        std::uint64_t& transitionId);
    StaticFilterTransitionState getStaticFilterTransitionState (
        std::uint64_t transitionId) const noexcept;
    /**
        Cancels a matching transition only while the new convolver is still
        warming and no fade sample has become audible. Restores the previous
        processor and its headroom metadata. Once a fade has started, returns
        false so the caller can complete it and schedule a truthful reversal.
    */
    bool tryCancelPendingStaticFilterTransition (
        std::uint64_t transitionId);
    /** Releases a prior FIR retained after an audio-thread transition. */
    void reclaimCompletedStaticFilterTransition();
    struct SpatialGraphCalibration;
    // Capture on control path; calculate on the existing preparation worker.
    // A token is valid only for the exact old graph and unchanged output plant.
    std::shared_ptr<SpatialGraphCalibration> captureSpatialGraphCalibration(
        const std::shared_ptr<spatial::SpatialGraph>& source, std::uint64_t routingRevision, juce::String& error);
    static bool prepareSpatialGraphCalibration(const std::shared_ptr<SpatialGraphCalibration>&,
        const std::shared_ptr<spatial::SpatialGraph>& candidate, juce::String& error,
        const std::function<bool()>& shouldPrepare = {});
    bool installSpatialGraph(std::shared_ptr<spatial::SpatialGraph>, std::uint64_t routingRevision, juce::String& error,
        const std::function<bool()>& shouldInstall = {}, const std::shared_ptr<SpatialGraphCalibration>& calibration = {});
    bool installOutputRouting(const spatial::SpatialConfiguration&, std::uint64_t routingRevision, juce::String& error);
    bool installPreparedOutputRouting(std::shared_ptr<spatial::PreparedOutputMatrices>, std::uint64_t routingRevision, juce::String& error);
    bool disableSpatialGraph() noexcept;
    bool isSpatialModeTransitionActive() const noexcept { return pendingSpatialEnable.load() >= 0; }
    bool isSpatialEnabled() const noexcept
    {
        const auto queued = pendingSpatialEnable.load();
        return queued < 0 ? spatialEnabled.load() : queued != 0;
    }
    // Control-thread only: reuse one already-running generation and its history.
    bool reuseSpatialGraph(const std::shared_ptr<spatial::SpatialGraph>&, std::uint64_t routingRevision,
                           bool enabled, bool upmixBypassed, juce::String& error);
    // Read-only control-thread identity of the loaded output FIR, independent of UI caches.
    std::optional<InputConvolutionConfig> getActiveHardwareOutputConvolution (int outputIndex);
    std::shared_ptr<spatial::SpatialGraph> getSpatialGraph(); // control-thread snapshot
    struct AcceptedSpatialState
    {
        std::shared_ptr<spatial::SpatialGraph> graph;
        std::shared_ptr<spatial::PreparedOutputMatrices> matrices;
        bool spatialEnabled = false;
    };
    // Candidates are not persistence sources until their audible transition
    // completes. Faulted candidates resolve to the retained prior generation.
    AcceptedSpatialState getAcceptedSpatialState();
    int getSpatialFault() const noexcept { return spatialFault.load(); }
    int getOutputMatrixFault() const noexcept { return static_cast<int>(outputMatrixRuntime.fault()); }
    void reclaimSpatialTransition();
    void clearFilters();
    juce::String getFixedRmsStatus() const {return fixedRmsStatus;} // Message thread only.
    bool isFixedRmsCalibrationPending() const noexcept {return fixedRmsPreparationPending;}
    void serviceFixedRmsCalibration();
    void setXtcInputGainDb (float gainDb);
    void setOutputGainDb (float gainDb);
    spatial::LiveSourcePort& liveSourcePort() noexcept {return livePort;}
    RuntimePeakSnapshot getRuntimeInputPeak (int channel) const noexcept;
    bool inputMetersMatch (std::uint64_t source) const noexcept { return inputPeaks.matchesReceiver (source); }
    float studioGainDb() const noexcept {return xtcInputGainDb.load(std::memory_order_relaxed);}
    float takeStudioPeak(int channel) noexcept
    {
        return juce::isPositiveAndBelow(channel,2)?studioPeaks[channel].exchange(0.f,std::memory_order_relaxed):0.f;
    }
    RuntimePeakSnapshot getRuntimeOutputPeak() const noexcept { return runtimePeakMonitor.snapshot(); }
    void resetRuntimeOutputPeak() noexcept { runtimePeakMonitor.requestReset();chainHeadroom.reset(); }
    // Legacy names for the coherent reference diagnostic/calibration readiness.
    // This estimate never clamps the user's input gain or the slider range.
    // Single UI consumer. The callback retains brief peaks between dock refreshes.
    float takeDockOutputPeakDb() noexcept {return dockPeakDb.exchange(-160.f,std::memory_order_relaxed);}
    bool takeDockOutputProtection() noexcept {return dockProtection.exchange(false,std::memory_order_relaxed);}
    double getInputCeilingDb() const noexcept {return inputCeilingDb.load();}
    double getRecommendedInputDb() const noexcept {return recommendedInputDb.load();}
    bool hasInputCeiling() const noexcept {return inputCeilingReady.load();}
    // Message-thread document/transaction bookkeeping. A derived safety clamp
    // is not a user edit; any intervening ordinary routing revision breaks this
    // contiguous range, so a newer authored change cannot be hidden by a clamp.
    bool hasOnlyAutomaticInputClampSince(std::uint64_t revision) const noexcept
    {return automaticInputClampRevision==routingPlanRevision.load()
        &&revision>=automaticInputClampBaseRevision&&revision<automaticInputClampRevision;}
    bool matchesAutomaticInputClampSince(std::uint64_t revision,double before,double after) const noexcept
    {return automaticInputClampRevision>revision
        &&before==automaticInputClampBeforeDb&&after==automaticInputClampAfterDb;}
    ChainHeadroomSnapshot getChainHeadroom() const noexcept {return chainHeadroom.snapshot();}
    void setBypassGainDb (float gainDb);
    void setTrGainOffsetDb (float gainDb) noexcept;
    float getTrGainOffsetDb() const noexcept { return trGainOffsetDb.load(); }
    void setSpeakerOutputSuppressed (bool shouldSuppress) noexcept;
    // Control-thread publication. Callback consumes fixed storage only; explicit
    // measurement excitation owns its own levels and bypasses this programme gate.
    void setPlaybackOutputHeld(bool hold) noexcept
    {if(hold&&!playbackOutputHeld.load(std::memory_order_acquire))playbackHoldSettled.store(false,std::memory_order_release);playbackOutputHeld.store(hold,std::memory_order_release);}
    bool isPlaybackOutputHeld() const noexcept { return playbackOutputHeld.load(std::memory_order_acquire); }
    bool isPlaybackOutputHoldSettled() const noexcept{return playbackOutputHeld.load()&&(playbackHoldSettled.load()||!audioDeviceRunning.load());}
    void setPlaybackOutputManaged(bool value) noexcept{playbackOutputManaged.store(value);}
    bool needsPlaybackOutputRevalidation() const noexcept{return playbackOutputRevalidation.load();}
    void acknowledgePlaybackOutputRevalidation() noexcept{playbackOutputRevalidation.store(false);}
    void setPlaybackOutputGains(const std::array<float,32>& gains,bool headphones=false) noexcept
    {
        headphoneOutput.store(headphones);
        for(size_t i=0;i<gains.size();++i)playbackOutputGains[i].store(std::isfinite(gains[i])?std::clamp(gains[i],0.f,1.f):0.f,std::memory_order_release);
    }
    void setSystemPresetMuted(bool mute) noexcept { systemPresetMuteRequested.store(mute); }
    bool isAudioDeviceRunning() const noexcept { return audioDeviceRunning.load (std::memory_order_acquire); }
    bool isSystemPresetMuteSettled() const noexcept { return systemPresetMuteRequested.load() && (systemPresetGain.load() <= 0.000001f || !audioDeviceRunning.load()); }
    bool isSystemPresetTransactionActive() const noexcept { return systemPresetMuteRequested.load(); }
    std::uint64_t getProcessedOutputSamples() const noexcept { return processedOutputSamples.load(); }
    juce::String serialiseDeviceState() const;
    // Message/control thread only. Project-owned device intent; never selects an
    // unrelated default output when a saved device cannot be opened.
    juce::var captureAudioDeviceConfiguration() const;
    bool restoreAudioDeviceConfiguration(const juce::var&, juce::String& error);
    bool resetAudioDeviceConfiguration(juce::String& error);
    juce::String serialiseAuxOutputDeviceState() const;
    std::vector<juce::String> serialiseAuxOutputDeviceStates() const;
    int getAuxOutputDeviceCount() const noexcept;
    int addAuxOutputDevice (const juce::String& savedDeviceStateXml = {}, bool shouldOpenSavedDevice = false);
    void removeAuxOutputDevice (int index);
    bool isAuxOutputEnabled (int index) const noexcept;
    AuxOutputDeviceDiagnostics getAuxOutputDeviceDiagnostics (int index) const;
    double getCurrentOutputSampleRate() const noexcept;
    int getCurrentOutputBufferSize() const noexcept;
    std::vector<double> getAvailableOutputSampleRates() const;
    std::vector<int> getAvailableOutputBufferSizes() const;
    double getCommonOutputPresentationMs() const noexcept
    { return 1000.0 * commonOutputPresentationFrames.load() / 48000.0; }
    bool applyCommonOutputDeviceTiming (double sampleRate, int bufferSize, juce::String& error);
    bool applyDeviceStateXml (const juce::String& stateXml, juce::String& error);
    void handleOutputDeviceConfigurationChanged();
    void setInputChannelMuted (int channel, bool shouldBeMuted);
    bool isInputChannelMuted (int channel) const noexcept;
    int getActiveInputChannelCount() const noexcept;
    int getActiveOutputChannelCount() const noexcept;
    BrirPlant captureBrirPlant();
    RoutingState getRoutingState() const;
    // Control-thread master volume; preserves filters and routing history.
    bool setInputSourceVolumeDb (double gainDb, juce::String& error);
    bool setAtmosProgrammeGainDb(double gainDb,juce::String& error);
    double getAtmosProgrammeGainDb() const noexcept {return routingState.atmosGainDb;}
    juce::String getOutputTopologyIdentifier() const;
    std::uint64_t getOutputPlantRevision() const noexcept { return outputPlantRevision.load(); }
    // Control-thread identity of enabled role-specific response coefficients;
    // portable FIR relocation does not change it. Never call on the callback.
    juce::String getPhysicalResponseCalibrationIdentity();
    std::uint64_t getRoutingRevision() const noexcept { return routingPlanRevision.load(); }
    int maximumCallbackBlockSize() const noexcept{return callbackMaximumBlockSize.load();}
    struct MatrixCorrectionStatus
    {bool active=false,fault=false,physicalXtcConflict=false;int warmup=0,latency=0;juce::String hash;};
    MatrixCorrectionStatus matrixCorrectionStatus();
    // Prepared worker result; held media must already be at zero. Retirement
    // occurs after releasing the callback lock, never inside process().
    bool installMatrixCorrection(std::unique_ptr<OutputMimoRuntime>&,const juce::String& sha256,
        std::uint64_t expectedRoutingRevision,juce::String& error);
    /** Prepares complete changed Hardware Output runtimes before taking the
        audio callback lock, then publishes the routing change atomically. */
    bool setRoutingState (const RoutingState&, juce::String& error,
        std::shared_ptr<PreparedStaticFilterInstall> systemPresetXtc = {}, bool startBypassed = true,
        std::shared_ptr<spatial::SpatialGraph> projectGraph = {}, bool restoreAcceptedProject = false,
        std::shared_ptr<spatial::PreparedOutputMatrices> retainedMatrices = {});
    bool isHardwareOutputConvolutionInstalled (
        int outputIndex,
        const InputConvolutionConfig& expected,
        juce::String& error);
    /** Reclaims completed 50 ms routing transitions on a control thread. */
    void reclaimCompletedRoutingTransitions();
    void ensureRoutingStateMatchesCurrentDevice();
    bool hasActiveFilters() noexcept;
    void setXtcBypassed (bool shouldBypass);
    bool isSpeakerModeActive() const noexcept { return speakerModeSelected.load() && spatialEnabled.load(); }
    bool isXtcBypassed() const noexcept;
    /** True when bypass is requested and either the callback completed its
        active-to-direct fade or a lifecycle/direct-output boundary guarantees
        that post-XTC audio cannot expose the replacement. */
    bool isStaticXtcBypassSettled() const noexcept;
    bool isXtcInputHeadroomUnsafe() const noexcept;
    std::optional<float> getActiveRecommendedXtcInputGainDb() const noexcept;
    const RoutingValidationResult& getRoutingValidationResult() const noexcept;
    RealtimeAudioDiagnostics getRealtimeAudioDiagnostics() const noexcept;

    void audioDeviceIOCallbackWithContext (const float* const* inputChannelData,
                                           int numInputChannels,
                                           float* const* outputChannelData,
                                           int numOutputChannels,
                                           int numSamples,
                                           const juce::AudioIODeviceCallbackContext&) override;
    void audioDeviceAboutToStart (juce::AudioIODevice* device) override;
    void audioDeviceStopped() override;
    void audioDeviceError (const juce::String&) override;

private:
    spatial::LiveSourcePort livePort;
    // Graph installs and rollback already exclude the callback. Only the
    // producer accesses these counters, never the message-thread consumer.
    std::uint64_t liveGeneration=0, lastLocalEpoch=0;
    bool lastWasScene=false;
    void adoptSpatialGraph(std::shared_ptr<spatial::SpatialGraph> graph) noexcept
    {
        spatialGraph=std::move(graph);
        ++liveGeneration;
    }
    void publishLiveSources(spatial::LiveSources frame,bool scene) noexcept
    {
        if(lastWasScene!=scene||lastLocalEpoch!=frame.epoch)++liveGeneration;
        lastWasScene=scene;
        lastLocalEpoch=frame.epoch;
        frame.epoch=liveGeneration;
        livePort.publish(frame);
    }
    const std::vector<spatial::SceneSource> displayLayout=spatial::pcmScene(16,false);
    static_assert(std::atomic<unsigned>::is_always_lock_free && std::atomic<std::uint64_t>::is_always_lock_free);
    std::unique_ptr<StereoPipeline> stereoPipeline = std::make_unique<StereoPipeline>();
    PersonalStereo personal;
    std::atomic<bool> headphoneOutput{false};
    std::atomic<bool> useStaticSeat{false}, trackSeat{true};
    std::atomic<unsigned> nextGenBits{NextGenDspSettings{}.bits()};
    std::atomic<std::uint64_t> nextGenSigma{head_tracking::PoseUncertaintySnapshot::invalid};
    head_tracking::RobustPoseTracker poseTracker;
    head_tracking::PoseUncertaintySnapshot callbackPose;
    NextGenDspSettings callbackSettings;
    spatial::ListenerRotation lastListener;
    double lastPoseTime=-1;
    void receiveListener(const spatial::ListenerPose&) noexcept;
    void beginNextGenBlock(double now,bool measurement) noexcept;
    void serviceFine32();
    std::weak_ptr<spatial::SpatialGraph> fineTarget;
    std::future<std::shared_ptr<const spatial::Fine32PackedBank>> fineBuild;
    std::atomic<bool> cancelFine{false};
    friend struct AudioEngineTestAccess;
#if defined(SPARC_GUARD_REVIEW_APP)
    int reviewDeviceChannels=0;
#endif
    friend struct AsioInputTestAccess;
    friend struct SpatialEngineTestAccess;

    struct RoutingFrontEndRuntime;
    static constexpr double routingFrontEndTransitionSeconds = 0.050;

    void recompileRoutingPlan (const RoutingState& source);
    void applyCompiledRoutingState();
    void prepareProcessingObjects (double sampleRate, int maximumBlockSize);
    void syncRuntimeStateToRouting();
    void copyInputChannelsToBuffer (const float* const* inputChannelData,
                                    int numInputChannels,
                                    int numSamples,
                                    juce::AudioBuffer<float>& destination);
    void restartLoopbackCaptureForCurrentDevice(bool authorizeAvr=false);
    void restartLoopbackCaptureWithCallbacksPaused();
    bool isUsingWasapiInput() const noexcept;
    void renderPostXtcBus (const juce::AudioBuffer<float>& programBus,
                           juce::AudioBuffer<float>& postXtc);
    void applyRequestedXtcInputGain() noexcept;
    bool installPreparedStaticFiltersLocked (
        PreparedStaticFilterInstall& prepared,
        bool startBypassed,
        std::unique_ptr<StaticStftProcessor>& previousProcessor,
        std::unique_ptr<StaticStftProcessor>& retiredTransitionProcessor);
    std::unique_ptr<StaticStftProcessor> cancelStaticFilterTransitionLocked (
        bool restoreOriginMetadata) noexcept;
    std::unique_ptr<StaticStftProcessor>
        enterDirectOutputOverrideLocked() noexcept;
    static constexpr double staticFilterTransitionSeconds = 0.050;
    int getActiveChannelCount (bool inputs) const noexcept;
    int getPrimaryOutputChannelCount() const noexcept;
    int getAuxOutputChannelCount() const noexcept;
    int getAuxOutputChannelCountBefore (int index) const noexcept;
    void syncAuxOutputsToPrimaryTiming();
    // Control/lifecycle only; primary -> independent aux callback -> ring mutation.
    void refreshOutputTransport (bool force = false);
    void dispatchOutputTransport (juce::AudioBuffer<float>& source, float* const* outputs,
                                  int channels, int samples, double callbackMs) noexcept;
    bool applyRequiredOutputSampleRate (juce::String& error);
    void requestRequiredOutputSampleRate();
    void handleAsyncUpdate() override;
    void timerCallback() override;
    void copyRenderedOutputToPrimaryDevice (const juce::AudioBuffer<float>& renderedOutput,
                                            float* const* outputChannelData,
                                            int numOutputChannels,
                                            int numSamples) noexcept;

    std::atomic<std::uint64_t> outputPlantRevision {0};
    juce::String lastOutputTopologyIdentifier;
    juce::AudioDeviceManager deviceManager;
    AudioDeviceRecovery deviceRecovery { deviceManager };
    std::atomic<int> confirmedPrimaryOutputChannels { 0 };
    bool manualRecoveryPending = false;
    double nextLoopbackRecoveryMs = 0.0;
    int loopbackRecoveryAttempts = 0;
    juce::AudioFormatManager formatManager;
    MeasurementAudioEngine measurementSession { MeasurementAudioEngine::ExternalProcessingTag {} };
    std::shared_ptr<spatial::SpatialGraph> spatialGraph, previousSpatialGraph;
    std::unique_ptr<StaticStftProcessor> setSpatialModeLocked (bool speaker, bool enabled) noexcept;
    // A mode change is a control-thread transaction. The callback owns only
    // its final-output envelope; publication and all destruction stay off it.
    enum class SpatialModePhase { idle, fadingOut, publishing, warming, fadingIn };
    struct PendingSpatialMode
    {
        enum class Kind { install, reuse, disable } kind = Kind::disable;
        std::shared_ptr<spatial::SpatialGraph> graph;
        std::uint64_t routingRevision = 0, geometryRevision = 0;
        bool enabled = false, upmixBypassed = false;
        std::function<bool()> shouldInstall;
    };
    std::unique_ptr<PendingSpatialMode> pendingSpatialMode;
    AcceptedSpatialState spatialModeOrigin;
    SpatialModePhase spatialModePhase = SpatialModePhase::idle;
    float spatialModeGain = 1.0f;
    int spatialModeSettleSamples = 0;
    bool spatialModeRolledBack = false, spatialModeClearRequested = false;
    std::atomic<int> pendingSpatialEnable { -1 };
    bool needsSpatialModeTransitionLocked(bool speaker, bool enabled) const noexcept;
    void queueSpatialModeLocked(std::unique_ptr<PendingSpatialMode>);
    void serviceSpatialModeTransition();
    void cancelSpatialModeForDevice();
    void applySpatialModeFade(juce::AudioBuffer<float>&, int samples) noexcept;
    bool publishSpatialGraph(std::shared_ptr<spatial::SpatialGraph>, std::uint64_t,
                             juce::String&, const std::function<bool()>&, bool modePublication,
                             const std::shared_ptr<SpatialGraphCalibration>& calibration = {});
    bool previousSpatialEnabled = false;
    std::atomic<bool> spatialEnabled { false };
    std::atomic<int> spatialFault { 0 }; // 1: processing fault; 2: output roles changed
    juce::AudioBuffer<float> spatialOutputBuffer, spatialInputBuffer, spatialUpmixBuffer;
    juce::AudioBuffer<float> spatialOriginalBuffer, spatialDelayedOriginalBuffer, spatialRoutedBuffer;
    spatial::SpatialOutputRouter spatialOutputRouter;
    spatial::SpatialOutputRouter previousSpatialOutputRouter;
    spatial::OutputMatrixRuntime outputMatrixRuntime;
    spatial::SpatialOutputRouter::Coefficients pendingSpatialOutputRouting{};
    bool spatialOutputRoutingPending=false, previousSpatialOutputRoutingValid=false;
    // Prepared storage for the downstream Stereo XTC reference delay on raw
    // Spatializer SUB/TR feeds. No allocation or resizing in the callback.
    juce::AudioBuffer<float> spatialAuxiliaryXtcDelay;
    int spatialAuxiliaryPosition=0, spatialAuxiliaryValid=0;
    int spatialAuxiliaryDelayFrom=0, spatialAuxiliaryDelayTo=0;
    float spatialAuxiliaryDelayMix=1.0f;
    juce::AudioBuffer<float> spatialInputView;
    int spatialWarmup = 0;
    float spatialGraphMix = 1.0f, spatialEnableMix = 0.0f;
    void renderSpatialGraph(const juce::AudioBuffer<float>&,int samples,bool decodedInput=true) noexcept;
    std::unique_ptr<RoutingFrontEndRuntime> frontEndRuntime;
    std::unique_ptr<RoutingFrontEndRuntime> fadingFrontEndRuntime;
    WasapiLoopbackCapture loopbackCapture;
    std::vector<std::unique_ptr<AuxOutputDeviceSink>> auxOutputSinks;
    std::unique_ptr<juce::AudioBuffer<float>> primaryTransportHistory;
    std::atomic<int> commonOutputPresentationFrames { 0 };
    std::uint64_t outputTransportSignature = 0;
    int primaryTransportDelay = 0, primaryTransportPosition = 0, primaryTransportValid = 0;
    double previousTransportCallbackMs = 0.0;
    int previousTransportBlockSize = 0, transportFadeSamples = 0;
    std::uint64_t observedAvrEpoch = 0;
    int observedAvrSource = 0; // 0 other, 1 AVR, 2 measurement, 3 unsupported renderer
    std::atomic<bool> avrSceneRequired{false};
    std::atomic<bool> avrSpatialBypassBlocked{false};
    std::atomic<bool> avrStereoFrontsBlocked{false};
    bool inputTransportEpochPending = false;
    AtmosProgrammeGain atmosProgrammeGain;
    bool retireAvrInputHistory(int source,std::uint64_t epoch) noexcept;
    std::unique_ptr<StaticStftProcessor> staticStftProcessor =
        std::make_unique<StaticStftProcessor>();
    // The prior FIR remains owned here after the callback completes a
    // transition. It is reclaimed only from a subsequent control/lifecycle
    // path, never from the audio callback.
    std::unique_ptr<StaticStftProcessor> staticStftTransitionOldProcessor;
    bool staticFilterTransitionActive = false;
    std::uint64_t nextStaticFilterTransitionId = 1;
    std::atomic<std::uint64_t> activeStaticFilterTransitionId { 0 };
    std::atomic<std::uint64_t> completedStaticFilterTransitionId { 0 };
    float staticFilterTransitionMix = 0.0f;
    float staticFilterTransitionStepPerSample = 0.0f;
    int staticFilterTransitionFadeRemainingSamples = 0;
    bool staticFilterTransitionBypassPending = false;
    float staticFilterTransitionOriginRecommendedXtcInputGainDb = 0.0f;
    bool staticFilterTransitionOriginHasRecommendedXtcInputGain = false;
    float staticFilterTransitionTargetRecommendedXtcInputGainDb = 0.0f;
    bool staticFilterTransitionTargetHasRecommendedXtcInputGain = false;
    BuiltinMultichannelPlayer player;
    juce::AudioBuffer<float> inputBuffer;
    juce::AudioBuffer<float> programBusBuffer;
    juce::AudioBuffer<float> fadingProgramBusBuffer;
    juce::AudioBuffer<float> postXtcBuffer;
    juce::AudioBuffer<float> staticTransitionOldPostXtcBuffer;
    juce::AudioBuffer<float> renderedOutputBuffer;
    juce::AudioBuffer<float> correctedExcitationBuffer, rawReferenceBuffer;
    struct OutputBlockViews
    {
        juce::AudioBuffer<float> rendered, excitation, reference;
    };
    std::vector<OutputBlockViews> outputViewsByWidth;
    juce::AudioBuffer<float> inputBlockView;
    juce::AudioBuffer<float> programBusBlockView;
    juce::AudioBuffer<float> fadingProgramBusBlockView;
    juce::AudioBuffer<float> postXtcBlockView;
    juce::AudioBuffer<float> staticTransitionOldPostXtcBlockView;
    RoutingState routingState;
    juce::String physicalResponseIdentity="physical-response-v1-neutral";
    CompiledRoutingPlan compiledRoutingPlan;
    RoutingValidationResult routingValidationResult;
    // Protected by the device-manager audio callback lock. A prepared routing
    // transaction may publish only if this revision still matches its snapshot.
    std::atomic<std::uint64_t> routingPlanRevision {0};
    float routingFrontEndTransitionMix = 1.0f;
    OutputChainProcessor outputChainProcessor;
    bool physicalSpeakerXtcInSignalPath() const noexcept; // callback lock or callback owner
    InputPeakBank inputPeaks;
    struct RmsJobState;
    std::shared_ptr<RmsJobState> rmsJob;
    std::shared_ptr<RmsJobState> preparedRmsSourceJob; // Retained until prepared EQ transition accepts or rolls back.
    float preparedRmsSourceTarget=1;
    juce::ThreadPool rmsPool{1};
    juce::String fixedRmsStatus{"Fixed RMS: inactive (legacy policy)"};
    bool fixedRmsPreparationPending=false; // Message thread only, after service.
    const spatial::SpatialGraph* rmsGraph=nullptr;
    const spatial::PreparedOutputMatrices* rmsMatrices=nullptr;
    const spatial::PreparedOutputMatrices* rmsTransitionMatrices=nullptr; // Exact identity equivalent, retained by the matrix transition.
    const spatial::RmsFirBank* rmsXtc=nullptr;
    std::uint64_t rmsRoutingRevision=0;
    bool rmsInstalled=false;
    float fixedRmsTarget=1, fixedRmsCurrent=0;
    float preparedRmsGainStep=0;
    int preparedRmsGainSamples=0;
    std::atomic<double> inputCeilingDb{12.0},recommendedInputDb{0.0};
    std::atomic<bool> inputCeilingReady{false};
    std::uint64_t automaticInputClampBaseRevision=0,automaticInputClampRevision=0;
    double automaticInputClampBeforeDb=0,automaticInputClampAfterDb=0;
    std::atomic<float> studioPeaks[2]{};
    RuntimePeakMonitor runtimePeakMonitor;
    ChainHeadroomMonitor chainHeadroom;
    void publishRawOutputPeak (const float* const*, int channels, int samples) noexcept;
    // Control-thread reclamation storage retains capacity between timer ticks.
    std::vector<OutputChainProcessor::RetiredOutputRuntime>
        completedOutputRuntimeReclamation;
    std::atomic<float> xtcInputGainLinear { 1.0f };
    std::atomic<float> requestedXtcInputGainLinear { 1.0f };
    std::atomic<float> xtcInputGainDb { 0.0f };
    std::atomic<float> recommendedXtcInputGainDb { 0.0f };
    std::atomic<bool> hasRecommendedXtcInputGain { false };
    std::atomic<float> bypassGainLinear { 1.0f };
    std::atomic<float> trGainOffsetDb { 0.0f };
    float currentTrGainLinear = 1.0f;
    bool isSpeakerOutputSuppressed() const noexcept { return isSpeakerModeActive() && speakerOutputSuppressed.load(); }
    std::atomic<bool> speakerOutputSuppressed { false };
    std::atomic<bool> playbackOutputHeld {false};
    std::atomic<bool> playbackOutputManaged{false},playbackOutputRevalidation{false};
    std::atomic<bool> playbackHoldSettled{false};
    std::array<std::atomic<float>,32> playbackOutputGains;
    std::array<float,32> playbackCurrentGains=[] {std::array<float,32> a;a.fill(1);return a;}();
    std::atomic<bool> systemPresetMuteRequested { false };
    std::atomic<float> systemPresetGain { 1.0f };
    std::atomic<std::uint64_t> processedOutputSamples {0};
    void applySystemPresetFade(float* const* outputs, int channels, int samples) noexcept;
    std::atomic<bool> xtcBypassed { false };
    std::atomic<bool> speakerModeSelected { false };
    std::atomic<bool> staticXtcBypassSettled { false };
    avr::VirtualAvrInput virtualAvrInput;
    std::atomic<bool> primaryIsVirtualAvr{false};
    std::atomic<int> inputSourceMode { (int) ProcessorInputSourceMode::physicalInput };
    std::atomic<double> loopbackTargetLatencyMs { 20.0 };
    std::atomic<int> recentNonFiniteInputSamples { 0 };
    std::atomic<int> recentProtectedOutputSamples { 0 };
    std::atomic<int> recentNonFiniteOutputSamples { 0 };
    std::atomic<float> recentInputPeakDb { -160.0f };
    std::atomic<float> recentProgramBusPeakDb { -160.0f };
    std::atomic<float> recentPostXtcPeakDb { -160.0f };
    std::atomic<float> recentRenderedOutputPeakDb { -160.0f };
    std::atomic<float> recentPrimaryDevicePeakDb { -160.0f }, dockPeakDb { -160.0f };
    std::atomic<bool> dockProtection { false };
    std::atomic<std::uint64_t> completedCallbackCount { 0 };
    std::atomic<double> recentCallbackDurationMs { 0.0 };
    std::atomic<double> maximumCallbackDurationMs{0};
    std::atomic<std::uint64_t> lateCallbackCount{0};
    std::atomic<std::uint64_t> sceneWorkerSubmitted{0},sceneWorkerConsumed{0},sceneWorkerFallback{0};
    std::atomic<int> sceneWorkers{0};
    std::atomic<double> recentCallbackBudgetMs { 0.0 };
    std::atomic<bool> recentCallbackLate { false };
    std::atomic<int> publishedPrimaryTransportDelayFrames { 0 };
    std::atomic<int> publishedSpatialWarmupSamples { 0 };
    std::atomic<int> publishedSpatialLatencySamples { 0 };
    std::atomic<int> publishedSpatialPluginLatencySamples { 0 };
    struct AtomicStageDiagnostics
    {
        std::atomic<int> state{0},latencySamples{0};
        std::atomic<double> processMs{0};
        std::atomic<float> peakDb{-160};
    };
    std::array<AtomicStageDiagnostics,7> publishedStages;
    std::atomic<bool> publishedUnifiedScene{false};
    std::atomic<int> publishedSpatialReference{0},publishedMatrixWarmup{0};
    std::atomic<int> appliedBrirTrim{0},appliedTargetTrim{0},suggestedBrirTrim{0},suggestedTargetTrim{0};
    std::atomic<double> publishedSpatialGain{0},publishedSpatialHeadroom{0};
    std::atomic<bool> publishedSpatialTransition{false};
    std::atomic<std::uint64_t> transportHistoryResetCount { 0 };
    std::atomic<std::uint64_t> transportHistoryPreserveCount { 0 };
    std::atomic<std::uint64_t> transportCallbackEpochResetCount { 0 };
    std::atomic<std::int64_t> lastTransportCallbackEpochMs { 0 };
    std::atomic<std::uint64_t> transportEventSequence { 0 };
    std::atomic<std::int64_t> lastTransportChangeMs { 0 };
    std::atomic<int> lastPrimaryBufferFrames { 0 }, lastPrimaryDriverLatencyFrames { 0 };
    std::atomic<int> lastLargestBufferFrames { 0 }, lastLargestDriverLatencyFrames { 0 };
    std::atomic<int> lastPresentationBeforeFrames { 0 }, lastPresentationAfterFrames { 0 };
    std::atomic<int> lastPrimaryDelayBeforeFrames { 0 }, lastPrimaryDelayAfterFrames { 0 };
    std::atomic<int> lastTransportTransitionReason { 0 };
    std::atomic<double> callbackSampleRate { 48000.0 };
    juce::String matrixCorrectionHash; // control reads/writes under callback lock
    std::atomic<int> callbackMaximumBlockSize { 512 };
    std::atomic<bool> audioDeviceRunning { false };
    // A callback at another rate must never run a runtime prepared for 48 kHz.
    // Reconfiguration is requested asynchronously from lifecycle/control paths.
    std::atomic<bool> requiredOutputSampleRateActive { true };
    std::atomic<bool> requiredOutputSampleRateCorrectionPending { false };
    std::atomic<bool> requiredOutputSampleRateCorrectionInProgress { false };
    // setAudioDeviceSetup may return before its replacement start notification.
    std::atomic<bool> requiredOutputSampleRateCorrectionAwaitingDeviceStart { false };
    std::atomic<bool> requiredOutputSampleRateCorrectionAttempted { false };
    // Even values identify a stable sample-rate/block-size pair. Odd values
    // mean audioDeviceAboutToStart is publishing a new geometry.
    std::atomic<std::uint64_t> xtcProcessorGeometryRevision { 0 };
    juce::String loopbackCaptureDeviceId, physicalCaptureDeviceId;
};
} // namespace xtc
