#pragma once

#include "JuceIncludes.h"
#include "Audio/Engine/RmsCoefficients.h"

#include "Xtc/Design/FilterDesignTypes.h"
#include "Xtc/Processing/MonoCorrection.h"

#include <array>
#include <atomic>
#include <complex>
#include <memory>
#include <vector>

namespace xtc
{
class StaticStftProcessor
{
public:
    StaticStftProcessor() = default;

    void prepare (double sampleRate, int maximumBlockSize);
    void reset();
    // Callback-only boundary, using already prepared storage.
    bool resetInputHistory() noexcept;
    void clear();
    void loadFilters (const DesignedFilterSet& filters);
    /** Copies only the delay-matched bypass history needed for a staged filter
        replacement. Both processors must already be prepared; this performs no
        allocation or FFT work. */
    void adoptBypassDelayHistoryFrom (const StaticStftProcessor&) noexcept;
    /** Reconciles a staged processor with the latest UI bypass request without
        clearing or reallocating its prepared convolution state. */
    void configureBypassForStagedInstall (bool shouldBypass) noexcept;
    /** Arms this already-prepared processor for an engine-owned active-filter
        transition. It keeps rendering its internal delay-matched bypass until
        real convolver output is available, then exposes processed samples
        immediately; AudioEngine owns the audible old-to-new fade. */
    void configureForActiveFilterTransition() noexcept;
    void setBypassed (bool shouldBypass);
    void process (const juce::AudioBuffer<float>& input,
                  juce::AudioBuffer<float>& output,
                  float bypassGainLinear);

    bool hasFilters() const noexcept;
    std::shared_ptr<const spatial::RmsFirBank> rmsCoefficients() const noexcept {return rmsBank;}
    // Control path, unpublished prepared processor ONLY. Reuse an accepted
    // graph's linear C identity after exact comparison; filters/history and the
    // separate tracking-centre calibration reference remain unchanged.
    bool shareUnpublishedLinearCoefficientIdentity(std::shared_ptr<const spatial::RmsFirBank>);
    // Prepared/control path only. A tracking bank shares its centre reference.
    void setRmsReference(std::shared_ptr<const spatial::RmsFirBank> reference) {rmsReference=std::move(reference);}
    std::shared_ptr<const spatial::RmsFirBank> rmsReferenceCoefficients() const noexcept {return rmsReference?rmsReference:rmsBank;}
    bool isDirectBypassActive() const noexcept
    {
        return directBypassActive.load (std::memory_order_acquire);
    }
    // Callback-only: both fresh-history warmup and internal bypass fades have settled.
    bool isPathSettled() const noexcept
    { return !filtersLoaded || (!filterWarmupActive && bypassFadeRemainingSamples == 0
        && bypassMixCurrent == bypassMixRequested.load(std::memory_order_acquire)
        && (bypassMixCurrent >= 1.0f || hasCompleteActiveTransitionHistory())); }
    int getTotalLatencySamples() const noexcept
    {
        return processingLatencySamples + filterDelaySamples + monoLatencySamples;
    }
    /** True only after a processor armed with configureForActiveFilterTransition()
        has produced non-preroll convolver output. Audio-thread only. */
    bool isReadyForActiveFilterTransition() const noexcept;

private:
    static constexpr double crossfadeDurationSeconds = 0.05;

    using Complex = std::complex<float>;
    using ComplexSpectrum = std::vector<Complex>;
    using ComplexSpectrumHistory = std::vector<ComplexSpectrum>;
    using FilterImpulseBank = std::array<std::vector<float>, 4>;
    using FilterPartitionBank = std::array<ComplexSpectrumHistory, 4>;

    static int nextPowerOfTwo (int value);

    void rebuildPartitionedFilters();
    void ensureBypassDelayCapacity (bool preserveHistory = false);
    void resetRuntimeStatePreservingFilters (bool clearBypassDelay = true);
    void appendInputBlock (const juce::AudioBuffer<float>& input);
    void processPartition();
    void renderProcessedBlock (juce::AudioBuffer<float>& output);
    void renderBypassedBlock (const juce::AudioBuffer<float>& input,
                              juce::AudioBuffer<float>& output,
                              float bypassGainLinear);
    void renderDirectBypassedBlock (const juce::AudioBuffer<float>& input,
                                    juce::AudioBuffer<float>& output,
                                    float bypassGainLinear);
    void resetProcessedOutputRing();
    bool resetProcessedOutputRingWithoutAllocation() noexcept;
    bool resetRuntimeStatePreservingFiltersWithoutAllocation (
        bool clearBypassDelay) noexcept;
    bool enqueueProcessedSample (float left, float right) noexcept;
    void armFilterWarmupIfNeeded();
    bool hasProcessedSamplesReady (int requiredSamples) const noexcept;
    bool hasReachedProcessedAudioAfterLatency() const noexcept;
    bool hasCompleteActiveTransitionHistory() const noexcept;

    double sampleRate = 0.0;
    int maximumBlockSize = 0;
    int partitionSize = 0;
    int fftSize = 0;
    int processingLatencySamples = 0;
    int filterDelaySamples = 0;
    int monoLatencySamples = 0;
    std::shared_ptr<const MonoCorrectionProfile> monoProfile;
    MonoCorrection monoProcessor;
    juce::AudioBuffer<float> monoInputBuffer;
    int activeTransitionReadyAfterRenderedSamples = 0;
    float outputTrimLinear = 1.0f;
    bool prepared = false;
    bool filtersLoaded = false;

    std::unique_ptr<juce::dsp::FFT> fft;
    FilterImpulseBank loadedImpulses;
    std::shared_ptr<const spatial::RmsFirBank> rmsBank;
    std::shared_ptr<const spatial::RmsFirBank> rmsReference;
    FilterPartitionBank filterPartitions;
    int partitionCount = 0;
    int historyCursor = 0;
    int validInputHistoryPartitions = 0;

    ComplexSpectrumHistory leftInputHistory;
    ComplexSpectrumHistory rightInputHistory;

    std::array<std::vector<float>, 2> inputStageBuffers;
    int inputStageFill = 0;

    std::array<std::vector<float>, 2> overlapBuffers;
    std::array<std::vector<float>, 2> processedOutputRing;
    size_t processedOutputReadIndex = 0;
    size_t processedOutputWriteIndex = 0;
    size_t processedOutputCount = 0;
    size_t processedOutputSamplesRenderedSinceReset = 0;

    ComplexSpectrum leftTimeScratch;
    ComplexSpectrum rightTimeScratch;
    ComplexSpectrum leftFrequencyScratch;
    ComplexSpectrum rightFrequencyScratch;
    ComplexSpectrum outputLeftFrequencyScratch;
    ComplexSpectrum outputRightFrequencyScratch;
    ComplexSpectrum outputLeftTimeScratch;
    ComplexSpectrum outputRightTimeScratch;

    juce::AudioBuffer<float> bypassDelayBuffer;
    juce::AudioBuffer<float> bypassBlockBuffer;
    juce::AudioBuffer<float> processedBlockBuffer;
    int bypassDelayBufferLength = 0;
    int bypassDelayWritePosition = 0;

    std::atomic<float> bypassMixRequested { 0.0f };
    float bypassMixTarget = 0.0f;
    float bypassMixCurrent = 0.0f;
    float bypassMixStepPerSample = 0.0f;
    int bypassFadeRemainingSamples = 0;
    bool filterWarmupActive = false;
    bool externallyOwnedActiveTransition = false;
    bool readyForExternallyOwnedActiveTransition = false;
    bool processingSuspendedForDirectBypass = false;
    bool useDirectBypassForCrossfade = false;
    std::atomic<bool> directBypassActive { false };
};
} // namespace xtc
