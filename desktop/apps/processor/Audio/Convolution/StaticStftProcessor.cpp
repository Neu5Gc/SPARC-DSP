#include "StaticStftProcessor.h"
#include "Xtc/Processing/FdrpCentreDesign.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace xtc
{
namespace
{
float sanitiseRealtimeSample (float sample) noexcept
{
    return std::isfinite (sample) ? sample : 0.0f;
}

float readInputSampleOrSilence (const juce::AudioBuffer<float>& input, int channel, int sample) noexcept
{
    if (! juce::isPositiveAndBelow (channel, input.getNumChannels()))
        return 0.0f;

    return sanitiseRealtimeSample (input.getSample (channel, sample));
}
}

int StaticStftProcessor::nextPowerOfTwo (int value)
{
    auto result = 1;
    while (result < value)
        result <<= 1;
    return result;
}

void StaticStftProcessor::prepare (double sampleRateToUse, int maximumBlockSizeToUse)
{
    externallyOwnedActiveTransition = false;
    readyForExternallyOwnedActiveTransition = false;
    sampleRate = sampleRateToUse;
    maximumBlockSize = juce::jmax (1, maximumBlockSizeToUse);
    partitionSize = nextPowerOfTwo (maximumBlockSize);
    fftSize = partitionSize * 2;
    processingLatencySamples = partitionSize;
    fft = std::make_unique<juce::dsp::FFT> ((int) std::log2 ((double) fftSize));

    bypassBlockBuffer.setSize (2, maximumBlockSize);
    processedBlockBuffer.setSize (2, maximumBlockSize);
    monoInputBuffer.setSize(2,maximumBlockSize);
    juce::String monoError;
    if((monoProfile && monoProfile->sampleRate!=sampleRate)
        ||!monoProcessor.prepare(monoProfile,maximumBlockSize,monoError))filtersLoaded=false;
    ensureBypassDelayCapacity();
    prepared = true;
    rebuildPartitionedFilters();
    resetRuntimeStatePreservingFilters();
    armFilterWarmupIfNeeded();
}

void StaticStftProcessor::reset()
{
    readyForExternallyOwnedActiveTransition = false;
    resetRuntimeStatePreservingFilters();
    armFilterWarmupIfNeeded();
}

bool StaticStftProcessor::resetInputHistory() noexcept
{
    readyForExternallyOwnedActiveTransition=false;
    // clearFilters publishes a fresh empty shell. It has no allocated history
    // and no audio to retire. Rejecting it prevents the entire AVR/Scene path
    // from advancing on every callback, even when physical XTC is not used.
    if(!prepared&&!filtersLoaded)return true;
    if(!resetRuntimeStatePreservingFiltersWithoutAllocation(true))return false;
    armFilterWarmupIfNeeded();return true;
}

void StaticStftProcessor::clear()
{
    monoProfile.reset();monoProcessor=MonoCorrection{};monoLatencySamples=0;
    loadedImpulses = {};
    rmsBank.reset();rmsReference.reset();
    filterPartitions = {};
    leftInputHistory.clear();
    rightInputHistory.clear();
    partitionCount = 0;
    validInputHistoryPartitions = 0;
    filtersLoaded = false;
    outputTrimLinear = 1.0f;
    filterDelaySamples = 0;
    activeTransitionReadyAfterRenderedSamples = 0;
    filterWarmupActive = false;
    externallyOwnedActiveTransition = false;
    readyForExternallyOwnedActiveTransition = false;
    resetRuntimeStatePreservingFilters();
}
bool StaticStftProcessor::shareUnpublishedLinearCoefficientIdentity(std::shared_ptr<const spatial::RmsFirBank> identity)
{
    if(!prepared||!filtersLoaded||!rmsBank||!identity||monoProfile||rmsBank->monoProfile||identity->monoProfile
        ||!std::isfinite(identity->trim)||identity->trim<=0
        ||std::memcmp(&rmsBank->trim,&identity->trim,sizeof(float))!=0)return false;
    for(size_t path=0;path<rmsBank->taps.size();++path)
    {
        const auto& actual=rmsBank->taps[path];const auto& expected=identity->taps[path];
        if(actual.empty()||actual.size()!=expected.size()||std::memcmp(actual.data(),expected.data(),actual.size()*sizeof(float))!=0)return false;
        for(float value:actual)if(!std::isfinite(value))return false;
    }
    rmsBank=std::move(identity);return true;
}

void StaticStftProcessor::loadFilters (const DesignedFilterSet& filters)
{
    if(!isFdrpCentrePlaybackSupported(filters))return; // retain the last accepted FIR
    juce::String monoError;auto profile=buildMonoCorrectionProfile(filters,monoError);
    if(monoError.isNotEmpty())return;
    MonoCorrection nextMono;
    if(prepared&&((profile&&profile->sampleRate!=sampleRate)||!nextMono.prepare(profile,maximumBlockSize,monoError)))return;
    monoProfile=std::move(profile);monoProcessor=std::move(nextMono);
    monoLatencySamples=monoProfile?monoProfile->latencySamples():0;
    loadedImpulses = filters.impulseResponses;
    filterDelaySamples = juce::jmax (0, filters.designDelaySamples);
    outputTrimLinear = juce::jlimit (0.0f, 1.0f,
                                     (float) (filters.outputTrimLinear > 0.0
                                                  ? filters.outputTrimLinear
                                                  : 1.0));
    auto rms=std::make_shared<spatial::RmsFirBank>();rms->taps=loadedImpulses;rms->trim=outputTrimLinear;rms->monoProfile=monoProfile;rmsBank=std::move(rms);
    filtersLoaded = filters.isValid()
                 && ! loadedImpulses[(size_t) FilterPath::speakerLeftFromLeft].empty();

    if (prepared)
    {
        ensureBypassDelayCapacity (true);
        rebuildPartitionedFilters();
        resetRuntimeStatePreservingFilters (false);
        armFilterWarmupIfNeeded();
    }
}

void StaticStftProcessor::adoptBypassDelayHistoryFrom (
    const StaticStftProcessor& source) noexcept
{
    if (! prepared || ! source.prepared
        || bypassDelayBufferLength <= 0
        || source.bypassDelayBufferLength <= 0
        || bypassDelayBuffer.getNumChannels() < 2
        || source.bypassDelayBuffer.getNumChannels() < 2)
        return;

    bypassDelayBuffer.clear();
    const auto samplesToCopy = juce::jmin (
        source.bypassDelayBufferLength, bypassDelayBufferLength);
    for (auto sample = 0; sample < samplesToCopy; ++sample)
    {
        auto sourcePosition = source.bypassDelayWritePosition
                            - samplesToCopy + sample;
        while (sourcePosition < 0)
            sourcePosition += source.bypassDelayBufferLength;
        sourcePosition %= source.bypassDelayBufferLength;

        for (auto channel = 0; channel < 2; ++channel)
            bypassDelayBuffer.setSample (
                channel, sample,
                source.bypassDelayBuffer.getSample (channel, sourcePosition));
    }
    bypassDelayWritePosition = samplesToCopy % bypassDelayBufferLength;
}

void StaticStftProcessor::configureBypassForStagedInstall (
    bool shouldBypass) noexcept
{
    externallyOwnedActiveTransition = false;
    readyForExternallyOwnedActiveTransition = false;
    const auto requestedMix = shouldBypass ? 1.0f : 0.0f;
    bypassMixRequested.store (requestedMix, std::memory_order_release);
    bypassMixCurrent = requestedMix;
    bypassMixTarget = requestedMix;
    bypassMixStepPerSample = 0.0f;
    bypassFadeRemainingSamples = 0;
    filterWarmupActive = filtersLoaded && prepared && ! shouldBypass;
    if (filterWarmupActive)
    {
        bypassMixCurrent = 1.0f;
        bypassMixTarget = 1.0f;
    }
    processingSuspendedForDirectBypass = shouldBypass;
    useDirectBypassForCrossfade = false;
}

void StaticStftProcessor::configureForActiveFilterTransition() noexcept
{
    // The engine keeps the prior FIR audible until this processor has real
    // convolver output. Avoid the normal internal bypass-to-filter fade: the
    // engine must fade from old FIR into the new FIR itself.
    bypassMixRequested.store (0.0f, std::memory_order_release);
    bypassMixCurrent = 1.0f;
    bypassMixTarget = 1.0f;
    bypassMixStepPerSample = 0.0f;
    bypassFadeRemainingSamples = 0;
    filterWarmupActive = filtersLoaded && prepared;
    externallyOwnedActiveTransition = filterWarmupActive;
    readyForExternallyOwnedActiveTransition = false;
    processingSuspendedForDirectBypass = false;
    useDirectBypassForCrossfade = false;
}

void StaticStftProcessor::setBypassed (bool shouldBypass)
{
    if (shouldBypass)
    {
        // A control-path bypass cancels any engine-owned active transition.
        externallyOwnedActiveTransition = false;
        readyForExternallyOwnedActiveTransition = false;
    }
    bypassMixRequested.store (shouldBypass ? 1.0f : 0.0f, std::memory_order_release);
}

bool StaticStftProcessor::hasFilters() const noexcept
{
    return filtersLoaded;
}

bool StaticStftProcessor::isReadyForActiveFilterTransition() const noexcept
{
    return readyForExternallyOwnedActiveTransition;
}

void StaticStftProcessor::rebuildPartitionedFilters()
{
    filterPartitions = {};
    leftInputHistory.clear();
    rightInputHistory.clear();
    partitionCount = 0;
    validInputHistoryPartitions = 0;
    activeTransitionReadyAfterRenderedSamples = processingLatencySamples;

    if (! filtersLoaded || fft == nullptr || partitionSize <= 0 || fftSize <= 0)
        return;

    auto maximumImpulseLength = 0;
    for (const auto& impulse : loadedImpulses)
        maximumImpulseLength = std::max (maximumImpulseLength, (int) impulse.size());

    partitionCount = juce::jmax (1, (maximumImpulseLength + partitionSize - 1) / partitionSize);
    // The new convolver starts with zeroed input spectra. An active old-to-new
    // transition must wait until every FIR partition is backed by post-install
    // input and that output has advanced through the processing queue. The
    // design delay is already embedded in the FIR; max() merely protects
    // externally supplied metadata-only delay without counting it twice.
    activeTransitionReadyAfterRenderedSamples =
        processingLatencySamples
        + juce::jmax (filterDelaySamples, partitionCount * partitionSize)
        + monoProcessor.warmupSamples();
    leftInputHistory.assign ((size_t) partitionCount, ComplexSpectrum ((size_t) fftSize));
    rightInputHistory.assign ((size_t) partitionCount, ComplexSpectrum ((size_t) fftSize));

    for (auto& pathPartitions : filterPartitions)
        pathPartitions.assign ((size_t) partitionCount, ComplexSpectrum ((size_t) fftSize));

    leftTimeScratch.assign ((size_t) fftSize, {});
    rightTimeScratch.assign ((size_t) fftSize, {});
    leftFrequencyScratch.assign ((size_t) fftSize, {});
    rightFrequencyScratch.assign ((size_t) fftSize, {});
    outputLeftFrequencyScratch.assign ((size_t) fftSize, {});
    outputRightFrequencyScratch.assign ((size_t) fftSize, {});
    outputLeftTimeScratch.assign ((size_t) fftSize, {});
    outputRightTimeScratch.assign ((size_t) fftSize, {});

    for (size_t pathIndex = 0; pathIndex < filterPartitions.size(); ++pathIndex)
    {
        const auto& impulse = loadedImpulses[pathIndex];
        for (int partitionIndex = 0; partitionIndex < partitionCount; ++partitionIndex)
        {
            std::fill (leftTimeScratch.begin(), leftTimeScratch.end(), Complex {});
            const auto segmentStart = partitionIndex * partitionSize;
            const auto segmentLength = juce::jmax (0,
                                                   juce::jmin (partitionSize,
                                                               (int) impulse.size() - segmentStart));

            for (int sample = 0; sample < segmentLength; ++sample)
                leftTimeScratch[(size_t) sample] = { impulse[(size_t) (segmentStart + sample)], 0.0f };

            fft->perform (leftTimeScratch.data(),
                          filterPartitions[pathIndex][(size_t) partitionIndex].data(),
                          false);
        }
    }
}

void StaticStftProcessor::ensureBypassDelayCapacity (bool preserveHistory)
{
    const auto totalDelay = getTotalLatencySamples();
    const auto requiredLength = juce::jmax (1, totalDelay + maximumBlockSize + 1);

    if (requiredLength == bypassDelayBufferLength)
        return;

    juce::AudioBuffer<float> previousDelayBuffer;
    const auto previousLength = bypassDelayBufferLength;
    const auto previousWritePosition = bypassDelayWritePosition;
    if (preserveHistory && previousLength > 0 && bypassDelayBuffer.getNumSamples() > 0)
        previousDelayBuffer.makeCopyOf (bypassDelayBuffer, true);

    bypassDelayBuffer.setSize (2, requiredLength);
    bypassDelayBuffer.clear();
    bypassDelayBufferLength = requiredLength;
    bypassDelayWritePosition = 0;

    if (! preserveHistory || previousLength <= 0 || previousDelayBuffer.getNumSamples() <= 0)
        return;

    const auto samplesToCopy = juce::jmin (previousLength, requiredLength);
    for (int sample = 0; sample < samplesToCopy; ++sample)
    {
        auto sourcePosition = previousWritePosition - samplesToCopy + sample;
        while (sourcePosition < 0)
            sourcePosition += previousLength;
        sourcePosition %= previousLength;

        for (int channel = 0; channel < 2; ++channel)
            bypassDelayBuffer.setSample (channel,
                                         sample,
                                         previousDelayBuffer.getSample (channel, sourcePosition));
    }

    bypassDelayWritePosition = samplesToCopy % requiredLength;
}

void StaticStftProcessor::resetRuntimeStatePreservingFilters (bool clearBypassDelay)
{
    monoProcessor.reset();
    historyCursor = 0;
    validInputHistoryPartitions = 0;
    inputStageFill = 0;
    processedOutputSamplesRenderedSinceReset = 0;

    for (auto& channelBuffer : inputStageBuffers)
        channelBuffer.assign ((size_t) juce::jmax (1, partitionSize), 0.0f);
    for (auto& overlapBuffer : overlapBuffers)
        overlapBuffer.assign ((size_t) juce::jmax (1, partitionSize), 0.0f);
    resetProcessedOutputRing();

    if (clearBypassDelay && bypassDelayBuffer.getNumSamples() > 0)
        bypassDelayBuffer.clear();
    if (clearBypassDelay)
        bypassDelayWritePosition = 0;
    bypassMixCurrent = bypassMixRequested.load (std::memory_order_acquire);
    bypassMixTarget = bypassMixCurrent;
    bypassMixStepPerSample = 0.0f;
    bypassFadeRemainingSamples = 0;
    processingSuspendedForDirectBypass = false;
    useDirectBypassForCrossfade = false;
    directBypassActive.store (false, std::memory_order_release);
}

bool StaticStftProcessor::resetRuntimeStatePreservingFiltersWithoutAllocation (
    bool clearBypassDelay) noexcept
{
    const auto requiredPartitionSize =
        (size_t) juce::jmax (1, partitionSize);
    const auto requiredRingCapacity = (size_t) juce::jmax (
        1, processingLatencySamples + partitionSize * 4
               + maximumBlockSize * 8);
    for (const auto& buffer : inputStageBuffers)
        if (buffer.size() != requiredPartitionSize)
            return false;
    for (const auto& buffer : overlapBuffers)
        if (buffer.size() != requiredPartitionSize)
            return false;
    for (const auto& ring : processedOutputRing)
        if (ring.size() != requiredRingCapacity)
            return false;
    monoProcessor.reset();

    historyCursor = 0;
    validInputHistoryPartitions = 0;
    inputStageFill = 0;
    processedOutputSamplesRenderedSinceReset = 0;
    // Stage samples are overwritten from index zero before the next partition
    // is transformed. Old spectra remain allocated but are logically invalid;
    // processPartition skips them until each ring slot has fresh input. This
    // keeps bypass reactivation bounded by the prepared block geometry instead
    // of clearing the complete FIR history on the audio callback.
    for (auto& buffer : overlapBuffers)
        std::fill (buffer.begin(), buffer.end(), 0.0f);
    if (! resetProcessedOutputRingWithoutAllocation())
        return false;

    if (clearBypassDelay && bypassDelayBuffer.getNumSamples() > 0)
        bypassDelayBuffer.clear();
    if (clearBypassDelay)
        bypassDelayWritePosition = 0;
    bypassMixCurrent = bypassMixRequested.load (std::memory_order_acquire);
    bypassMixTarget = bypassMixCurrent;
    bypassMixStepPerSample = 0.0f;
    bypassFadeRemainingSamples = 0;
    processingSuspendedForDirectBypass = false;
    useDirectBypassForCrossfade = false;
    directBypassActive.store (false, std::memory_order_release);
    return true;
}

void StaticStftProcessor::armFilterWarmupIfNeeded()
{
    const auto requestedMix = bypassMixRequested.load (std::memory_order_acquire);
    filterWarmupActive = filtersLoaded && prepared && requestedMix < 0.999f;

    if (! filterWarmupActive)
        return;

    // A freshly reset partitioned convolver has no processed samples ready yet.
    // Stay on the delay-matched bypass path until the first processed partition
    // is available, then crossfade into XTC using the normal bypass-mix ramp.
    bypassMixCurrent = 1.0f;
    bypassMixTarget = 1.0f;
    bypassMixStepPerSample = 0.0f;
    bypassFadeRemainingSamples = 0;
}

bool StaticStftProcessor::hasProcessedSamplesReady (int requiredSamples) const noexcept
{
    if (requiredSamples <= 0)
        return true;

    return processedOutputCount >= (size_t) requiredSamples;
}

bool StaticStftProcessor::hasReachedProcessedAudioAfterLatency() const noexcept
{
    // The processed queues are pre-padded by processingLatencySamples so that the
    // processed and bypass paths share the same latency. Those pre-roll samples
    // are alignment silence, not usable convolver output for a reload crossfade.
    return processedOutputSamplesRenderedSinceReset > (size_t) juce::jmax (0, processingLatencySamples+monoLatencySamples);
}

bool StaticStftProcessor::hasCompleteActiveTransitionHistory() const noexcept
{
    return processedOutputSamplesRenderedSinceReset
           >= (size_t) juce::jmax (
               processingLatencySamples,
               activeTransitionReadyAfterRenderedSamples);
}

void StaticStftProcessor::appendInputBlock (const juce::AudioBuffer<float>& input)
{
    const auto numSamples = input.getNumSamples();
    juce::AudioBuffer<float> monoView(monoInputBuffer.getArrayOfWritePointers(),2,numSamples);
    const juce::AudioBuffer<float>* source=&input;
    if(monoProfile)
    {
        if(input.getNumChannels()!=2 || numSamples>maximumBlockSize
            ||!monoProcessor.process(input.getReadPointer(0),input.getReadPointer(1),monoView.getWritePointer(0),monoView.getWritePointer(1),numSamples))
            monoView.clear();
        source=&monoView;
    }
    for (int sample = 0; sample < numSamples; ++sample)
    {
        inputStageBuffers[0][(size_t) inputStageFill] = readInputSampleOrSilence (*source, 0, sample);
        inputStageBuffers[1][(size_t) inputStageFill] = readInputSampleOrSilence (*source, 1, sample);
        ++inputStageFill;

        if (inputStageFill >= partitionSize)
        {
            processPartition();
            inputStageFill = 0;
        }
    }
}

void StaticStftProcessor::processPartition()
{
    if (! filtersLoaded || fft == nullptr || partitionCount <= 0)
        return;

    std::fill (leftTimeScratch.begin(), leftTimeScratch.end(), Complex {});
    std::fill (rightTimeScratch.begin(), rightTimeScratch.end(), Complex {});

    for (int sample = 0; sample < partitionSize; ++sample)
    {
        leftTimeScratch[(size_t) sample] = { inputStageBuffers[0][(size_t) sample], 0.0f };
        rightTimeScratch[(size_t) sample] = { inputStageBuffers[1][(size_t) sample], 0.0f };
    }

    fft->perform (leftTimeScratch.data(), leftFrequencyScratch.data(), false);
    fft->perform (rightTimeScratch.data(), rightFrequencyScratch.data(), false);

    leftInputHistory[(size_t) historyCursor] = leftFrequencyScratch;
    rightInputHistory[(size_t) historyCursor] = rightFrequencyScratch;
    validInputHistoryPartitions = juce::jmin (
        partitionCount, validInputHistoryPartitions + 1);

    std::fill (outputLeftFrequencyScratch.begin(), outputLeftFrequencyScratch.end(), Complex {});
    std::fill (outputRightFrequencyScratch.begin(), outputRightFrequencyScratch.end(), Complex {});

    for (int partitionIndex = 0;
         partitionIndex < validInputHistoryPartitions;
         ++partitionIndex)
    {
        auto historyIndex = historyCursor - partitionIndex;
        while (historyIndex < 0)
            historyIndex += partitionCount;

        const auto& leftSpectrum = leftInputHistory[(size_t) historyIndex];
        const auto& rightSpectrum = rightInputHistory[(size_t) historyIndex];
        const auto& hLl = filterPartitions[(size_t) FilterPath::speakerLeftFromLeft][(size_t) partitionIndex];
        const auto& hLr = filterPartitions[(size_t) FilterPath::speakerLeftFromRight][(size_t) partitionIndex];
        const auto& hRl = filterPartitions[(size_t) FilterPath::speakerRightFromLeft][(size_t) partitionIndex];
        const auto& hRr = filterPartitions[(size_t) FilterPath::speakerRightFromRight][(size_t) partitionIndex];

        for (int bin = 0; bin < fftSize; ++bin)
        {
            outputLeftFrequencyScratch[(size_t) bin] += hLl[(size_t) bin] * leftSpectrum[(size_t) bin]
                                                      + hLr[(size_t) bin] * rightSpectrum[(size_t) bin];
            outputRightFrequencyScratch[(size_t) bin] += hRl[(size_t) bin] * leftSpectrum[(size_t) bin]
                                                       + hRr[(size_t) bin] * rightSpectrum[(size_t) bin];
        }
    }

    fft->perform (outputLeftFrequencyScratch.data(), outputLeftTimeScratch.data(), true);
    fft->perform (outputRightFrequencyScratch.data(), outputRightTimeScratch.data(), true);

    for (int sample = 0; sample < partitionSize; ++sample)
    {
        const auto leftSample = outputLeftTimeScratch[(size_t) sample].real() + overlapBuffers[0][(size_t) sample];
        const auto rightSample = outputRightTimeScratch[(size_t) sample].real() + overlapBuffers[1][(size_t) sample];
        if (! enqueueProcessedSample (sanitiseRealtimeSample (leftSample * outputTrimLinear),
                                      sanitiseRealtimeSample (rightSample * outputTrimLinear)))
        {
            // A fixed ring prevents callback-time growth. Overflow should only be
            // reachable after an invalid lifecycle transition, so fall back to the
            // delay-matched path until a fresh partition is available.
            juce::ignoreUnused (
                resetProcessedOutputRingWithoutAllocation());
            filterWarmupActive = true;
            break;
        }
        overlapBuffers[0][(size_t) sample] = sanitiseRealtimeSample (outputLeftTimeScratch[(size_t) (sample + partitionSize)].real());
        overlapBuffers[1][(size_t) sample] = sanitiseRealtimeSample (outputRightTimeScratch[(size_t) (sample + partitionSize)].real());
    }

    historyCursor = (historyCursor + 1) % partitionCount;
}

void StaticStftProcessor::renderProcessedBlock (juce::AudioBuffer<float>& output)
{
    output.clear();

    const auto numSamples = output.getNumSamples();
    const auto renderSamples = juce::jmin (numSamples, (int) processedOutputCount);

    if (renderSamples > 0)
    {
        auto* left = output.getWritePointer (0);
        auto* right = output.getWritePointer (1);
        const auto capacity = processedOutputRing[0].size();
        for (int sample = 0; sample < renderSamples; ++sample)
        {
            left[sample] = processedOutputRing[0][processedOutputReadIndex];
            right[sample] = processedOutputRing[1][processedOutputReadIndex];
            processedOutputReadIndex = (processedOutputReadIndex + 1) % capacity;
        }
        processedOutputCount -= (size_t) renderSamples;
        processedOutputSamplesRenderedSinceReset += (size_t) renderSamples;
    }
}

void StaticStftProcessor::renderBypassedBlock (const juce::AudioBuffer<float>& input,
                                               juce::AudioBuffer<float>& output,
                                               float bypassGainLinear)
{
    output.clear();

    if (! prepared || input.getNumSamples() == 0)
        return;

    const auto numSamples = input.getNumSamples();
    const auto totalDelay = getTotalLatencySamples();
    auto* delayLeft = bypassDelayBuffer.getWritePointer (0);
    auto* delayRight = bypassDelayBuffer.getWritePointer (1);
    auto* outLeft = output.getWritePointer (0);
    auto* outRight = output.getWritePointer (1);

    for (int sample = 0; sample < numSamples; ++sample)
    {
        delayLeft[bypassDelayWritePosition] = readInputSampleOrSilence (input, 0, sample);
        delayRight[bypassDelayWritePosition] = readInputSampleOrSilence (input, 1, sample);

        auto readPosition = bypassDelayWritePosition - totalDelay;
        while (readPosition < 0)
            readPosition += bypassDelayBufferLength;

        outLeft[sample] = delayLeft[readPosition] * bypassGainLinear;
        outRight[sample] = delayRight[readPosition] * bypassGainLinear;

        bypassDelayWritePosition = (bypassDelayWritePosition + 1) % bypassDelayBufferLength;
    }
}

void StaticStftProcessor::renderDirectBypassedBlock (const juce::AudioBuffer<float>& input,
                                                     juce::AudioBuffer<float>& output,
                                                     float bypassGainLinear)
{
    output.clear();

    const auto numSamples = input.getNumSamples();
    for (int channel = 0; channel < 2; ++channel)
    {
        auto* out = output.getWritePointer (channel);
        for (int sample = 0; sample < numSamples; ++sample)
            out[sample] = readInputSampleOrSilence (input, channel, sample) * bypassGainLinear;
    }
}

void StaticStftProcessor::resetProcessedOutputRing()
{
    const auto requiredCapacity = (size_t) juce::jmax (1,
                                                        processingLatencySamples
                                                            + partitionSize * 4
                                                            + maximumBlockSize * 8);
    for (auto& ring : processedOutputRing)
        ring.assign (requiredCapacity, 0.0f);

    processedOutputReadIndex = 0;
    processedOutputWriteIndex = 0;
    processedOutputCount = 0;

    if (filtersLoaded)
        for (int sample = 0; sample < processingLatencySamples; ++sample)
            enqueueProcessedSample (0.0f, 0.0f);
}

bool StaticStftProcessor::resetProcessedOutputRingWithoutAllocation() noexcept
{
    const auto requiredCapacity = (size_t) juce::jmax (
        1, processingLatencySamples + partitionSize * 4
               + maximumBlockSize * 8);
    for (const auto& ring : processedOutputRing)
        if (ring.size() != requiredCapacity)
            return false;
    processedOutputReadIndex = 0;
    processedOutputWriteIndex = 0;
    processedOutputCount = 0;
    if (filtersLoaded)
    {
        for (int sample = 0; sample < processingLatencySamples; ++sample)
            if (! enqueueProcessedSample (0.0f, 0.0f))
                return false;
    }
    return true;
}

bool StaticStftProcessor::enqueueProcessedSample (float left, float right) noexcept
{
    if (processedOutputRing[0].empty() || processedOutputCount >= processedOutputRing[0].size())
        return false;

    processedOutputRing[0][processedOutputWriteIndex] = left;
    processedOutputRing[1][processedOutputWriteIndex] = right;
    processedOutputWriteIndex = (processedOutputWriteIndex + 1) % processedOutputRing[0].size();
    ++processedOutputCount;
    return true;
}

void StaticStftProcessor::process (const juce::AudioBuffer<float>& input,
                                   juce::AudioBuffer<float>& output,
                                   float bypassGainLinear)
{
    if (output.getNumChannels() < 2 || output.getNumSamples() < input.getNumSamples())
        return;

    output.clear();
    if(prepared&&input.getNumSamples()>maximumBlockSize)return;

    if (! hasFilters() || fft == nullptr || input.getNumSamples() == 0)
    {
        directBypassActive.store (
            bypassMixRequested.load (std::memory_order_acquire) >= 0.999f,
            std::memory_order_release);
        for (int channel = 0; channel < juce::jmin (2, input.getNumChannels()); ++channel)
            for (int sample = 0; sample < input.getNumSamples(); ++sample)
                output.setSample (channel, sample, readInputSampleOrSilence (input, channel, sample));
        return;
    }

    const auto requestedBypassMix = bypassMixRequested.load (std::memory_order_acquire);

    if (requestedBypassMix < 0.999f && processingSuspendedForDirectBypass)
    {
        // Stable clean bypass intentionally skips the FFT path. Restart its
        // history before reactivation so pre-bypass partitions cannot reappear.
        // The direct path remains audible until fresh processed audio is ready.
        if (! resetRuntimeStatePreservingFiltersWithoutAllocation (false))
        {
            renderDirectBypassedBlock (input, output, bypassGainLinear);
            directBypassActive.store (true, std::memory_order_release);
            return;
        }
        armFilterWarmupIfNeeded();
        useDirectBypassForCrossfade = true;
    }

    const auto effectivelyBypassed = requestedBypassMix >= 0.999f
                                  && bypassMixCurrent >= 0.999f
                                  && bypassFadeRemainingSamples <= 0;
    if (effectivelyBypassed)
    {
        // A fully dry warm-up can be abandoned without fading any wet sample.
        filterWarmupActive = false;
        renderDirectBypassedBlock (input, output, bypassGainLinear);
        processingSuspendedForDirectBypass = true;
        directBypassActive.store (true, std::memory_order_release);
        return;
    }

    directBypassActive.store (false, std::memory_order_release);

    appendInputBlock (input);
    // A nonlinear-stage fault is latched until a deliberate reset. Do not
    // expose a prior W tail or warmup bypass as successful active correction.
    // An explicit user bypass still follows the existing bypass/fade policy.
    if(monoProfile&&monoProcessor.hasFault()&&requestedBypassMix<.999f)return;
    const auto processedSamplesReady = hasProcessedSamplesReady (input.getNumSamples());
    if (processedBlockBuffer.getNumSamples() < input.getNumSamples()
        || bypassBlockBuffer.getNumSamples() < input.getNumSamples())
        return;

    juce::AudioBuffer<float> processedBlock (processedBlockBuffer.getArrayOfWritePointers(), 2, input.getNumSamples());
    juce::AudioBuffer<float> bypassBlock (bypassBlockBuffer.getArrayOfWritePointers(), 2, input.getNumSamples());
    processedBlock.clear();
    if (processedSamplesReady)
        renderProcessedBlock (processedBlock);

    if (requestedBypassMix >= 0.999f || useDirectBypassForCrossfade)
        renderDirectBypassedBlock (input, bypassBlock, bypassGainLinear);
    else
        renderBypassedBlock (input, bypassBlock, bypassGainLinear);

    const auto processedAudioIsUsable =
        hasReachedProcessedAudioAfterLatency()
        && (! externallyOwnedActiveTransition
            || hasCompleteActiveTransitionHistory());

    if (! filterWarmupActive
        && requestedBypassMix < 0.999f
        && (! processedSamplesReady || ! processedAudioIsUsable))
    {
        armFilterWarmupIfNeeded();
    }

    if (filterWarmupActive)
    {
        if (! processedSamplesReady || ! processedAudioIsUsable
            || requestedBypassMix >= 0.999f)
        {
            bypassMixCurrent = 1.0f;
            bypassMixTarget = 1.0f;
            bypassMixStepPerSample = 0.0f;
            bypassFadeRemainingSamples = 0;
        }
        else
        {
            filterWarmupActive = false;
            if (externallyOwnedActiveTransition)
            {
                // This block contains actual delayed convolver samples. The
                // engine starts its old-to-new 50 ms crossfade from here.
                readyForExternallyOwnedActiveTransition = true;
                bypassMixCurrent = 0.0f;
                bypassMixTarget = 0.0f;
                bypassMixStepPerSample = 0.0f;
                bypassFadeRemainingSamples = 0;
            }
        }
    }

    const auto effectiveRequestedBypassMix = filterWarmupActive ? 1.0f : requestedBypassMix;
    if (effectiveRequestedBypassMix != bypassMixTarget)
    {
        bypassMixTarget = effectiveRequestedBypassMix;
        bypassFadeRemainingSamples = juce::jmax (1, (int) std::round (sampleRate * crossfadeDurationSeconds));
        bypassMixStepPerSample = (bypassMixTarget - bypassMixCurrent) / (float) bypassFadeRemainingSamples;
    }

    for (int sample = 0; sample < input.getNumSamples(); ++sample)
    {
        if (bypassFadeRemainingSamples > 0)
        {
            bypassMixCurrent += bypassMixStepPerSample;
            --bypassFadeRemainingSamples;
            if (bypassFadeRemainingSamples <= 0)
            {
                bypassMixCurrent = bypassMixTarget;
                bypassMixStepPerSample = 0.0f;
                if (bypassMixCurrent <= 0.001f)
                    useDirectBypassForCrossfade = false;
            }
        }

        const auto mix = juce::jlimit (0.0f, 1.0f, bypassMixCurrent);
        for (int channel = 0; channel < 2; ++channel)
        {
            const auto processedSample = processedBlock.getSample (channel, sample);
            const auto bypassSample = bypassBlock.getSample (channel, sample);
            output.setSample (channel, sample, processedSample * (1.0f - mix) + bypassSample * mix);
        }
    }
}
} // namespace xtc
