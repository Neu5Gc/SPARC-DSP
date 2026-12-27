#pragma once
#include "Xtc/Adaptive/AnchorXtcRenderer.h"
#include "HeadTracking/RobustPoseTracker.h"

#include "JuceIncludes.h"

#include "Audio/Routing/RoutingDsp.h"
#include "Audio/Routing/TrOutputProcessor.h"
#include "Audio/Routing/OutputMimoRuntime.h"
#include "Audio/Routing/PhysicalResponseCalibration.h"
#include "Routing/RoutingModel.h"

#include "Audio/Engine/RuntimePeakMonitor.h"

#include <atomic>
#include <memory>
#include <vector>

namespace xtc
{
class OutputChainProcessor
{
public:
    struct RetiredOutputRuntime;
    /** Complete hardware-output DSP state built off the audio callback path.
        It includes delay/PEQ, TR processing, convolution and its scratch
        buffer, so installing it is a pointer publication only. */
    struct PreparedOutputRuntime;

    explicit OutputChainProcessor (juce::AudioFormatManager& formatManager);

    void prepare (double sampleRate, int maximumBlockSize, size_t channelCount);
    // Replaces the stereo XTC bus before output routing and protection.
    bool renderAnchor(const juce::AudioBuffer<float>&,juce::AudioBuffer<float>&,
                      const head_tracking::PoseUncertaintySnapshot&,bool requested) noexcept;
    void resetAnchor() noexcept;
    void reset();
    // Audio callback: coefficients/transition ownership stay installed.
    void resetInputHistory() noexcept;
    std::vector<std::shared_ptr<const spatial::RmsOutputFir>> rmsCoefficients() const;
    std::vector<std::shared_ptr<const spatial::RmsOutputFir>> calibrationRmsCoefficients() const;
    juce::String calibrationIdentity(int index)const;
    // Control-thread snapshot of loaded FIR support and explicit output delays.
    int finiteHistorySamples() const noexcept;
    // Swap only while the owner's callback lock is held and media fade is at
    // zero. Caller destroys the returned runtime after releasing that lock.
    std::unique_ptr<OutputMimoRuntime> exchangeMimo(std::unique_ptr<OutputMimoRuntime>& next) noexcept
    {mimo.swap(next);resetInputHistory();correctionWarmup=finiteHistorySamples();return std::move(next);}
    const OutputMimoRuntime* matrixCorrection() const noexcept{return mimo.get();}
    void invalidateMimo() noexcept{if(mimo)mimo->fault=true;}
    int correctionWarmupSamples()const noexcept{return correctionWarmup;}
    void setConfig (const std::vector<OutputChannelConfig>& newConfig);
    void render (const std::vector<OutputChannelConfig>& outputChannels,
                 const juce::AudioBuffer<float>& postXtcBuffer,
                 float outputGainLinear,
                 float* const* outputChannelData,
                 int numOutputChannels,
                 int numSamples,
                 bool bypassTrLevelCorrection = false,
                 const juce::AudioBuffer<float>* directOutputInput = nullptr,
                 float trGainStart = 1.0f, float trGainEnd = 1.0f,
                 const juce::AudioBuffer<float>* spatialInput = nullptr,
                 float spatialMixStart = 0.0f, float spatialMixEnd = 0.0f,
                 float fixedRmsStart = 1.0f, float fixedRmsEnd = 1.0f,
                 bool deferPhysicalCalibration = false);
    // Exactly once, after any measurement excitation/reference replacement.
    // This is the final physical-speaker/TR response and protection boundary.
    void finishPhysicalOutputs(float* const*, int channels, int samples,
                               bool rawDeviceResponseAcquisition = false);
    const std::array<RuntimePeakBlock,2>& intermediatePeaks() const noexcept {return stagePeaks;}
    const RuntimePeakBlock& getRuntimePeakBlock() const noexcept { return runtimePeakBlock; }
    int getRecentProtectedSampleCount() const noexcept;
    int getRecentNonFiniteSampleCount() const noexcept;
    bool isOutputConvolutionInstalled (int outputIndex,
                                       const InputConvolutionConfig& expected,
                                       juce::String& error) const;
    std::optional<InputConvolutionConfig> getActiveOutputConvolution (int outputIndex) const;
    /** Builds the complete runtime for one changed hardware output. This may
        allocate and read FIR files, and must run outside the callback lock. */
    std::unique_ptr<PreparedOutputRuntime> prepareOutputRuntime (
        int outputIndex,
        const OutputChannelConfig&,
        double sampleRate,
        int maximumBlockSize,
        juce::String& error) const;

    /** All-or-nothing publication of complete output runtimes. It performs no
        allocation, configuration rebuild or destruction; call while the
        callback state is exclusively held, then reclaim retired transitions
        from a control thread. */
    bool installPreparedOutputRuntimes (
        std::vector<std::unique_ptr<PreparedOutputRuntime>>& batch,
        juce::String& error);

    /** Checks that a complete prepared batch covers every changed output in a
        pre-copied prospective config. It does not allocate or mutate state. */
    bool preparedRuntimeBatchCoversChangedOutputs (
        const std::vector<std::unique_ptr<PreparedOutputRuntime>>& batch,
        const std::vector<OutputChannelConfig>& prospectiveConfig,
        juce::String& error) const;

    /** Atomically publishes complete runtimes and a pre-copied output config.
        `retiredConfig` receives the old vector for destruction after releasing
        the callback lock. The batch must cover all changed outputs. */
    bool installPreparedOutputRuntimesAndConfig (
        std::vector<std::unique_ptr<PreparedOutputRuntime>>& batch,
        std::vector<OutputChannelConfig>& prospectiveConfig,
        std::vector<OutputChannelConfig>& retiredConfig,
        juce::String& error);

    /** Moves completed transition runtimes to a caller-pre-reserved container.
        Call while holding the callback lock; destroy or clear `retired` only
        after releasing that lock. Returns false without mutation when the
        caller did not reserve enough capacity. */
    bool takeCompletedOutputRuntimeTransitions (
        std::vector<RetiredOutputRuntime>& retired,
        bool forceComplete = false);

    /** True only when a prepared full runtime, rather than the legacy chain,
        is active for this exact complete output configuration. */
    bool hasPreparedOutputRuntime (int outputIndex,
                                   const OutputChannelConfig&) const noexcept;
    // Control thread, while holding the owner's callback lock. Completed
    // fades also wait until control-thread reclamation has removed the old slot.
    bool hasPendingRuntimeTransitions() const noexcept
    {
        for (const auto& slot : preparedRuntimeSlots)
            if (slot.fading != nullptr)
                return true;
        return false;
    }
    size_t getPreparedOutputRuntimeCount() const noexcept
    {
        return preparedRuntimeSlots.size();
    }

public:
private:
    adaptive::AnchorXtcRenderer anchor;
    bool anchorReady=false;
    int anchorPriming=0;
    float anchorMix=0;
public:
    struct SourceFadeState
    {
        OutputSourceSelect previous = OutputSourceSelect::off;
        OutputSourceSelect current = OutputSourceSelect::off;
        float mix = 1.0f;
    };

    static constexpr double sourceRampSeconds = 0.015;
    static constexpr double runtimeTransitionSeconds = 0.050;

    struct OutputRuntime
    {
        explicit OutputRuntime (juce::AudioFormatManager&);

        void prepare (const OutputChannelConfig&, double sampleRate, int maximumBlockSize);
        void reset();
        void process (const juce::AudioBuffer<float>& source,
                      juce::AudioBuffer<float>& destination,
                      int numSamples,
                      bool bypassTrLevelCorrection);
        bool isIdentity (bool bypassTrLevelCorrection) const noexcept;
        bool matchesConvolution (const InputConvolutionConfig&) const noexcept;

        OutputChannelConfig config;
        std::array<RuntimePeakBlock,2> stagePeaks;
        MonoDspChain dsp;
        TrOutputProcessor tr;
        MonoConvolutionBlock convolution;
        PhysicalResponseCalibration calibration;
        juce::AudioBuffer<float> scratchBuffer;
    };

    struct RetiredOutputRuntime
    {
        std::unique_ptr<OutputRuntime> runtime;
    };

    struct PreparedOutputRuntime
    {
        int outputIndex = -1;
        OutputChannelConfig config;
        std::unique_ptr<OutputRuntime> runtime;
    };

private:
    struct OutputRuntimeSlot
    {
        std::unique_ptr<OutputRuntime> active;
        std::unique_ptr<OutputRuntime> fading;
        float transitionMix = 1.0f;
        float calibrationMix = 1.0f;
    };

    void ensureRuntimeCapacity (size_t channelCount);
    void applyRuntimeSpecToRuntimes();
    void applyConfigToRuntimes();
    float readSourceSample (OutputSourceSelect source,
                            const juce::AudioBuffer<float>& postXtcBuffer,
                            int sample) const noexcept;
    void fillSourceBuffer (juce::AudioBuffer<float>& destination,
                           int outputChannel,
                           const OutputChannelConfig& channelConfig,
                           const juce::AudioBuffer<float>& postXtcBuffer,
                           int numSamples);
    void fillDirectSourceBuffer (juce::AudioBuffer<float>& destination,
                                 OutputSourceSelect source,
                                 const juce::AudioBuffer<float>& postXtcBuffer,
                                 int numSamples) const;
    void protectOutputBuffer (juce::AudioBuffer<float>& monoBuffer, int numSamples);
    void protectOutputSamples (float* samples, int numSamples);

    juce::AudioFormatManager& formatManager;
    std::vector<OutputChannelConfig> config;
    std::vector<MonoDspChain> channelProcessors;
    std::vector<TrOutputProcessor> trProcessors;
    std::vector<std::unique_ptr<MonoConvolutionBlock>> convolutionProcessors;
    std::vector<std::unique_ptr<PhysicalResponseCalibration>> calibrationProcessors;
    std::vector<OutputRuntimeSlot> preparedRuntimeSlots;
    std::vector<SourceFadeState> sourceFadeStates;
    juce::AudioBuffer<float> monoWorkingBuffer;
    juce::AudioBuffer<float> convolutionWorkingBuffer;
    juce::AudioBuffer<float> transitionWorkingBuffer;
    juce::AudioBuffer<float> transitionSourceBuffer;
    std::unique_ptr<OutputMimoRuntime> mimo;
    int correctionWarmup=0;
    bool physicalCalibrationWasRaw=false;
    double currentSampleRate = 48000.0;
    int currentBlockSize = 512;
    size_t configuredOutputCount = 0;
    std::array<RuntimePeakBlock,2> stagePeaks;
    RuntimePeakBlock runtimePeakBlock; // Callback-owned; read by AudioEngine in the same callback.
    std::atomic<int> recentProtectedSampleCount { 0 };
    std::atomic<int> recentNonFiniteSampleCount { 0 };
};
} // namespace xtc
