#include "OutputChainProcessor.h"

namespace xtc
{
namespace
{
constexpr float safetySoftClipThreshold = 0.98f;
void observeBuffer(RuntimePeakBlock& block,const juce::AudioBuffer<float>& buffer,int samples)
{for(int c=0;c<buffer.getNumChannels();++c)for(int n=0;n<samples;++n)block.observe(buffer.getSample(c,n));}
void mergePeak(RuntimePeakBlock& a,const RuntimePeakBlock& b)
{a.peak=std::max(a.peak,b.peak);a.nonFiniteSamples+=b.nonFiniteSamples;}


float protectOutputSample (float sample, int& protectedCount, int& nonFiniteCount)
{
    if (! std::isfinite (sample))
    {
        ++nonFiniteCount;
        ++protectedCount;
        return 0.0f;
    }

    const auto magnitude = std::abs (sample);
    if (magnitude <= safetySoftClipThreshold)
        return sample;

    ++protectedCount;
    const auto sign = sample < 0.0f ? -1.0f : 1.0f;
    const auto over = (magnitude - safetySoftClipThreshold) / (1.0f - safetySoftClipThreshold);
    const auto compressed = safetySoftClipThreshold + (1.0f - safetySoftClipThreshold) * std::tanh (over);
    return sign * juce::jlimit (0.0f, 1.0f, compressed);
}

bool samePeqBand (const PeqBandConfig& a, const PeqBandConfig& b) noexcept
{
    return a.enabled == b.enabled && a.type == b.type
        && a.frequencyHz == b.frequencyHz && a.gainDb == b.gainDb && a.q == b.q;
}

bool sameChannelDsp (const ChannelDspConfig& a, const ChannelDspConfig& b) noexcept
{
    if (a.gainDb != b.gainDb || a.delayMs != b.delayMs
        || a.peqBands.size() != b.peqBands.size()
        || a.trSlope.enabled != b.trSlope.enabled
        || a.trSlope.pivotFrequencyHz != b.trSlope.pivotFrequencyHz
        || a.trSlope.slopeDbPerOct != b.trSlope.slopeDbPerOct
        || a.trSlope.maxBoostDb != b.trSlope.maxBoostDb
        || a.trSlope.minCutDb != b.trSlope.minCutDb
        || a.trCompressor != b.trCompressor
        || a.trDeviceGainDb != b.trDeviceGainDb)
        return false;

    for (size_t index = 0; index < a.peqBands.size(); ++index)
        if (! samePeqBand (a.peqBands[index], b.peqBands[index]))
            return false;
    return true;
}

bool sameOutputConfig (const OutputChannelConfig& a, const OutputChannelConfig& b) noexcept
{
    return a.source == b.source && a.role == b.role
        && a.convolution.mode == b.convolution.mode
        && a.convolution.filePath == b.convolution.filePath
        && a.convolution.sourceChannelIndex == b.convolution.sourceChannelIndex
        && sameChannelDsp (a.dsp, b.dsp)
        && a.speakerCalibration==b.speakerCalibration && a.trCalibration==b.trCalibration;
}

bool sameOutputConfigExceptSource (const OutputChannelConfig& a,
                                   const OutputChannelConfig& b) noexcept
{
    return a.role == b.role
        && a.convolution.mode == b.convolution.mode
        && a.convolution.filePath == b.convolution.filePath
        && a.convolution.sourceChannelIndex == b.convolution.sourceChannelIndex
        && sameChannelDsp (a.dsp, b.dsp)
        && a.speakerCalibration==b.speakerCalibration && a.trCalibration==b.trCalibration;
}
}

OutputChainProcessor::OutputChainProcessor (juce::AudioFormatManager& formatManagerToUse)
    : formatManager (formatManagerToUse)
{
}

OutputChainProcessor::OutputRuntime::OutputRuntime (juce::AudioFormatManager& formatManagerToUse)
    : convolution (formatManagerToUse, 1, 0), calibration(formatManagerToUse)
{
}

void OutputChainProcessor::OutputRuntime::prepare (const OutputChannelConfig& newConfig,
                                                    double sampleRate,
                                                    int maximumBlockSize)
{
    config = newConfig;
    const auto blockSize = juce::jmax (64, maximumBlockSize);
    scratchBuffer.setSize (1, blockSize, false, false, true);
    dsp.prepare (sampleRate, blockSize);
    dsp.setConfig (config.role==OutputRole::none?ChannelDspConfig{}:config.dsp);
    tr.prepare (sampleRate, blockSize);
    tr.setConfig (isTrOutput (config.role), config.dsp);
    convolution.prepare (sampleRate, blockSize);
    convolution.setConfig (config.role==OutputRole::none?InputConvolutionConfig{}:config.convolution);
    calibration.prepare(config,sampleRate,blockSize);
}

void OutputChainProcessor::OutputRuntime::reset()
{
    dsp.reset();
    tr.reset();
    convolution.reset();
    calibration.reset();
}

void OutputChainProcessor::OutputRuntime::process (const juce::AudioBuffer<float>& source,
                                                    juce::AudioBuffer<float>& destination,
                                                    int numSamples,
                                                    bool bypassTrLevelCorrection)
{
    if (numSamples <= 0 || numSamples > scratchBuffer.getNumSamples())
        return;

    if(config.role==OutputRole::none){destination.clear();stagePeaks={};return;}
    juce::AudioBuffer<float> scratch (scratchBuffer.getArrayOfWritePointers(), 1, numSamples);
    scratch.copyFrom (0, 0, source, 0, 0, numSamples);
    stagePeaks={};dsp.process (scratch);observeBuffer(stagePeaks[0],scratch,numSamples);
    convolution.process (scratch, destination);observeBuffer(stagePeaks[1],destination,numSamples);
    tr.process (destination, bypassTrLevelCorrection);
}

bool OutputChainProcessor::OutputRuntime::isIdentity (bool bypassTrLevelCorrection) const noexcept
{
    return dsp.isIdentity()
        && convolution.isOff()
        && tr.isIdentity (bypassTrLevelCorrection);
}

bool OutputChainProcessor::OutputRuntime::matchesConvolution (
    const InputConvolutionConfig& expected) const noexcept
{
    // None has no FIR dependency, including stale paths in imported state.
    return config.role==OutputRole::none?convolution.isOff():convolution.matchesLoadedConfig (expected);
}

namespace
{
// Conservative single centre anchor for stereo speakers. AnchorXtcRenderer
// adds its residual to dry at sample 200. Cancel a delayed contralateral
// component (0.25 ms) and taper it to zero at either uncertainty limit.
using Anchor=adaptive::AnchorXtcRenderer;
constexpr float mmAxis[]{0,65}, degreeAxis[]{0,10};
constexpr auto stereoAnchor=[]
{
    std::array<Anchor::Filter,4> cells{};
    cells[0].z[0][1][Anchor::dryDelay-96+12]=-.15f;
    cells[0].z[2][0][Anchor::dryDelay-96+12]=-.15f;
    return cells;
}();
}

void OutputChainProcessor::resetAnchor() noexcept
{
    if(anchorMix!=0||anchorPriming!=0)anchor.reset();
    anchorMix=0;
    anchorPriming=0;
}

bool OutputChainProcessor::renderAnchor(const juce::AudioBuffer<float>& input,
    juce::AudioBuffer<float>& output,const head_tracking::PoseUncertaintySnapshot& pose,bool requested) noexcept
{
    if(!anchorReady||input.getNumChannels()<2||output.getNumChannels()<2
        ||output.getNumSamples()<input.getNumSamples())return false;
    if(!requested&&anchorMix==0){resetAnchor();return false;}
    if(anchorMix==0&&anchorPriming==0)anchorPriming=Anchor::dryDelay;
    using Snap=head_tracking::PoseUncertaintySnapshot;
    Anchor::Config config;
    config.enabled=requested&&pose.sequence!=0&&!(pose.flags&(Snap::invalid|Snap::warmup|Snap::blind|Snap::stale|Snap::clipped));
    config.sigma_pos_mm=float(pose.sigmaPositionMillimetres);
    config.sigma_rot_deg=float(pose.sigmaRotationDegrees);
    anchor.setConfig(config); // invalid or out-of-bank sigma also fades to delayed dry
    for(int offset=0;offset<input.getNumSamples();offset+=128)
    {
        const int count=std::min(128,input.getNumSamples()-offset);
        float scratch[3][128];
        float* dst[]{scratch[0],scratch[1],scratch[2]};
        const float* src[]{input.getReadPointer(0,offset),input.getReadPointer(1,offset)};
        if(!anchor.process(src,dst,count))return false;
        for(int n=0;n<count;++n)
        {
            if(anchorPriming>0){if(--anchorPriming==0)anchorPriming=-1;continue;}
            anchorMix=std::clamp(anchorMix+(requested?1.f:-1.f)/384.f,0.f,1.f);
            for(int ear=0;ear<2;++ear)
            {
                const float dry=output.getSample(ear,offset+n);
                output.setSample(ear,offset+n,anchorMix==1?scratch[2*ear][n]:dry+anchorMix*(scratch[2*ear][n]-dry));
            }
        }
    }
    if(!requested&&anchorMix==0)resetAnchor();
    return anchorMix>0;
}

void OutputChainProcessor::prepare (double sampleRate, int maximumBlockSize, size_t channelCount)
{
    resetAnchor();
    anchorReady=sampleRate==48000&&juce::SystemStats::hasAVX2()&&juce::SystemStats::hasFMA3()
        &&anchor.prepare({stereoAnchor.data(),stereoAnchor.size(),{mmAxis,2},{degreeAxis,2}},sampleRate);
    currentSampleRate = std::isfinite (sampleRate) && sampleRate > 0.0 ? sampleRate : currentSampleRate;
    currentBlockSize = juce::jmax (64, maximumBlockSize);
    if(mimo)
    {mimo->reset();if(currentSampleRate!=48000||currentBlockSize>mimo->maximumBlock||channelCount!=mimo->bindings.size())mimo->fault=true;}
    monoWorkingBuffer.setSize (1, currentBlockSize, false, false, true);
    convolutionWorkingBuffer.setSize (1, currentBlockSize, false, false, true);
    transitionWorkingBuffer.setSize (1, currentBlockSize, false, false, true);
    transitionSourceBuffer.setSize (1, currentBlockSize, false, false, true);

    // This is a stopped-device lifecycle path: reconcile both growth and
    // shrink before callbacks resume, including destruction of retired slots.
    if (preparedRuntimeSlots.size() != channelCount)
    {
        config.resize (channelCount);
        channelProcessors.resize (channelCount);
        trProcessors.resize (channelCount);
        convolutionProcessors.resize (channelCount);
        calibrationProcessors.resize (channelCount);
        sourceFadeStates.resize (channelCount);
        preparedRuntimeSlots.resize (channelCount);
        for (auto& processor : convolutionProcessors)
            if (processor == nullptr)
                processor = std::make_unique<MonoConvolutionBlock> (formatManager, 1, 0);
        for(auto& processor:calibrationProcessors)
            if(!processor)processor=std::make_unique<PhysicalResponseCalibration>(formatManager);
        configuredOutputCount = juce::jmin (configuredOutputCount, channelCount);
    }

    ensureRuntimeCapacity (channelCount);
    applyRuntimeSpecToRuntimes();
    for (auto& slot : preparedRuntimeSlots)
    {
        // Audio is stopped here, so retirement/destruction is lifecycle-safe.
        slot.fading.reset();
        slot.transitionMix = 1.0f; slot.calibrationMix = 1.0f;
        if (slot.active != nullptr)
            slot.active->prepare (slot.active->config, currentSampleRate, currentBlockSize);
    }
}

void OutputChainProcessor::reset()
{
    resetAnchor();
    resetInputHistory();
    for (auto& slot : preparedRuntimeSlots)
    {
        slot.transitionMix = slot.fading != nullptr ? 0.0f : 1.0f;
        slot.calibrationMix = slot.transitionMix;
    }
    for (auto& fade : sourceFadeStates)
    {
        fade.previous = fade.current;
        fade.mix = 1.0f;
    }
}

void OutputChainProcessor::resetInputHistory() noexcept
{
    resetAnchor();
    if(mimo)mimo->reset();
    for (auto& processor : channelProcessors)
        processor.reset();
    for(auto& processor:calibrationProcessors)if(processor)processor->reset();
    for (auto& processor : trProcessors)
        processor.reset();
    for (auto& processor : convolutionProcessors)
        processor->reset();
    for (auto& slot : preparedRuntimeSlots)
    {
        if (slot.active != nullptr)
            slot.active->reset();
        if (slot.fading != nullptr)
            slot.fading->reset();
    }
}

int OutputChainProcessor::finiteHistorySamples() const noexcept
{
    const int mimoHistory = mimo ? mimo->processor.warmupSamples() : 0;
    int longest = mimoHistory;
    const auto include = [&](const OutputChannelConfig& channel, const MonoConvolutionBlock& convolution,
                             const PhysicalResponseCalibration& calibration)
    {
        const auto delay = std::isfinite(channel.dsp.delayMs) ? std::max(0.0, channel.dsp.delayMs) : 0.0;
        const auto monoHistory = (int) std::ceil (delay * currentSampleRate / 1000.0) + convolution.finiteHistorySamples();
        longest = std::max (longest, std::max (monoHistory, mimoHistory) + calibration.finiteHistorySamples());
        if(mimo)longest=std::max(longest,mimo->processor.warmupSamples()+calibration.finiteHistorySamples());
    };
    for (size_t i=0;i<config.size();++i)
    {
        if (i<convolutionProcessors.size() && convolutionProcessors[i]) include(config[i],*convolutionProcessors[i],*calibrationProcessors[i]);
        if (i<preparedRuntimeSlots.size())
        {
            const auto& slot=preparedRuntimeSlots[i];
            if(slot.active)include(slot.active->config,slot.active->convolution,slot.active->calibration);
            if(slot.fading)include(slot.fading->config,slot.fading->convolution,slot.fading->calibration);
        }
    }
    return longest;
}

std::vector<std::shared_ptr<const spatial::RmsOutputFir>> OutputChainProcessor::rmsCoefficients() const
{
    std::vector<std::shared_ptr<const spatial::RmsOutputFir>> result;
    for(size_t i=0;i<config.size();++i)result.push_back(i<preparedRuntimeSlots.size()&&preparedRuntimeSlots[i].active
        ?preparedRuntimeSlots[i].active->convolution.rmsCoefficients():convolutionProcessors[i]->rmsCoefficients());
    return result;
}

std::vector<std::shared_ptr<const spatial::RmsOutputFir>> OutputChainProcessor::calibrationRmsCoefficients() const
{
    std::vector<std::shared_ptr<const spatial::RmsOutputFir>> result;
    for(size_t i=0;i<config.size();++i)result.push_back(i<preparedRuntimeSlots.size()&&preparedRuntimeSlots[i].active
        ?preparedRuntimeSlots[i].active->calibration.rmsCoefficients():calibrationProcessors[i]->rmsCoefficients());
    return result;
}

juce::String OutputChainProcessor::calibrationIdentity(int index)const
{
    if(!juce::isPositiveAndBelow(index,(int)config.size()))return {};
    if(preparedRuntimeSlots[(size_t)index].active)return preparedRuntimeSlots[(size_t)index].active->calibration.identity();
    return calibrationProcessors[(size_t)index]->identity();
}

void OutputChainProcessor::setConfig (const std::vector<OutputChannelConfig>& newConfig)
{
    const auto previousConfig = config;
    // This setter belongs to the stopped-device lifecycle, unlike prepared
    // runtime publication. The final configuration can be smaller than the
    // topology reserved earlier. Retire removed slots here, otherwise every
    // later atomic publication rejects the config/slot count mismatch.
    if (preparedRuntimeSlots.size() != newConfig.size())
        prepare (currentSampleRate, currentBlockSize, newConfig.size());
    config = newConfig;
    ensureRuntimeCapacity (config.size());

    for (size_t index = 0; index < config.size(); ++index)
    {
        auto& fade = sourceFadeStates[index];
        const auto newSource = config[index].source;

        if (index >= configuredOutputCount)
        {
            fade.previous = newSource;
            fade.current = newSource;
            fade.mix = 1.0f;
            continue;
        }

        const auto oldSource = previousConfig[index].source;
        if (oldSource != newSource)
        {
            fade.previous = oldSource;
            fade.current = newSource;
            fade.mix = 0.0f;
        }
    }

    configuredOutputCount = config.size();
    applyConfigToRuntimes();
}

void OutputChainProcessor::render (const std::vector<OutputChannelConfig>& outputChannels,
                                   const juce::AudioBuffer<float>& postXtcBuffer,
                                   float outputGainLinear,
                                   float* const* outputChannelData,
                                   int numOutputChannels,
                                   int numSamples,
                                   bool bypassTrLevelCorrection,
                                   const juce::AudioBuffer<float>* directOutputInput,
                                   float trGainStart, float trGainEnd,
                                   const juce::AudioBuffer<float>* spatialInput,
                                   float spatialMixStart, float spatialMixEnd,
                                   float fixedRmsStart, float fixedRmsEnd, bool deferPhysicalCalibration)
{
    runtimePeakBlock = {};stagePeaks={};
    recentProtectedSampleCount.store (0, std::memory_order_release);
    recentNonFiniteSampleCount.store (0, std::memory_order_release);

    if (outputChannelData == nullptr || numOutputChannels <= 0 || numSamples <= 0)
        return;

    for (int outputChannel = 0; outputChannel < numOutputChannels; ++outputChannel)
    {
        if (outputChannelData[outputChannel] != nullptr)
            juce::FloatVectorOperations::clear (outputChannelData[outputChannel], numSamples);
    }

    // A caller may supply additional cleared transport slots. They are never
    // logical outputs and must not participate in MIMO or calibration.
    numOutputChannels = std::min (numOutputChannels, (int) outputChannels.size());
    if(mimo)
    {
        if(currentSampleRate!=48000||numSamples>mimo->maximumBlock||!mimo->matches(outputChannels)
            ||numOutputChannels!=(int)mimo->bindings.size()||mimo->fault)
        {mimo->fault=true;return;}
        for(int lane=0;lane<(int)mimo->inputs.size();++lane)
        {
            const int physical=mimo->inputs[(size_t)lane];
            juce::AudioBuffer<float> view(mimo->input.getArrayOfWritePointers()+lane,1,numSamples);
            if(directOutputInput)
            {
                if(physical>=directOutputInput->getNumChannels()||numSamples>directOutputInput->getNumSamples()){mimo->fault=true;return;}
                view.copyFrom(0,0,*directOutputInput,physical,0,numSamples);
            }
            else
            {
                fillSourceBuffer(view,physical,outputChannels[(size_t)physical],postXtcBuffer,numSamples);
                if(spatialInput)
                {
                    const auto* from=physical<spatialInput->getNumChannels()&&numSamples<=spatialInput->getNumSamples()?spatialInput->getReadPointer(physical):nullptr;
                    auto* to=view.getWritePointer(0);
                    for(int n=0;n<numSamples;++n){const float mix=std::clamp(spatialMixStart+(spatialMixEnd-spatialMixStart)*(float)(n+1)/numSamples,0.f,1.f);to[n]=to[n]*(1-mix)+(from?from[n]:0.f)*mix;}
                }
            }
        }
        if(!mimo->processor.process(mimo->input.getArrayOfReadPointers(),mimo->input.getNumChannels(),
            mimo->output.getArrayOfWritePointers(),mimo->output.getNumChannels(),numSamples))
        {mimo->fault=true;return;}
        mimo->warmup=std::max(0,mimo->warmup-numSamples);
    }

    for (int outputChannel = 0; outputChannel < numOutputChannels; ++outputChannel)
    {
        if(mimo&&mimo->owns(outputChannel))
        {
            // Dormant mono transitions must still become reclaimable. No mono
            // coefficients are evaluated in matrix mode, including DirectEQ.
            if((size_t)outputChannel<preparedRuntimeSlots.size())preparedRuntimeSlots[(size_t)outputChannel].transitionMix=1.f;
            continue;
        }
        if (outputChannelData[outputChannel] == nullptr)
            continue;

        if (! juce::isPositiveAndBelow (outputChannel, (int) outputChannels.size()))
            continue;

        if (directOutputInput != nullptr
            && (outputChannel >= directOutputInput->getNumChannels() || numSamples > directOutputInput->getNumSamples()))
            continue;
        if (numSamples > monoWorkingBuffer.getNumSamples()
            || numSamples > convolutionWorkingBuffer.getNumSamples()
            || numSamples > transitionWorkingBuffer.getNumSamples()
            || numSamples > transitionSourceBuffer.getNumSamples())
            continue;

        juce::AudioBuffer<float> monoWorkingView (monoWorkingBuffer.getArrayOfWritePointers(), 1, numSamples);
        juce::AudioBuffer<float> convolutionWorkingView (convolutionWorkingBuffer.getArrayOfWritePointers(), 1, numSamples);
        juce::AudioBuffer<float> transitionWorkingView (transitionWorkingBuffer.getArrayOfWritePointers(), 1, numSamples);
        juce::AudioBuffer<float> transitionSourceView (transitionSourceBuffer.getArrayOfWritePointers(), 1, numSamples);
        monoWorkingView.clear();
        const auto& channelConfig = outputChannels[(size_t) outputChannel];
        // Complete an already-installed fade to/from silence so None cannot
        // strand a retired runtime and block the next layout change.
        const bool retiring=juce::isPositiveAndBelow(outputChannel,(int)preparedRuntimeSlots.size())
            &&preparedRuntimeSlots[(size_t)outputChannel].fading
            &&preparedRuntimeSlots[(size_t)outputChannel].transitionMix<0.999999f;
        if(channelConfig.role==OutputRole::none&&!retiring)continue;
        const auto applyFixedRms=[&](float* samples)
        {
            if(directOutputInput)return;
            for(int n=0;n<numSamples;++n)samples[n]*=fixedRmsStart+(fixedRmsEnd-fixedRmsStart)*(float)(n+1)/(float)numSamples;
        };
        const auto applyTrOffset = [&] (float* samples, OutputRole role)
        {
            // Measurement/reference excitation retains its calibrated level.
            if (role != OutputRole::tr || directOutputInput != nullptr || bypassTrLevelCorrection) return;
            const auto start = std::isfinite (trGainStart) ? juce::jlimit (0.0f, 4.0f, trGainStart) : 1.0f;
            const auto end = std::isfinite (trGainEnd) ? juce::jlimit (0.0f, 4.0f, trGainEnd) : 1.0f;
            const auto step = (end - start) / (float) numSamples;
            for (int n = 0; n < numSamples; ++n) samples[n] *= start + step * (float) (n + 1);
        };
        auto* preparedSlot = juce::isPositiveAndBelow (outputChannel, (int) preparedRuntimeSlots.size())
                           ? &preparedRuntimeSlots[(size_t) outputChannel]
                           : nullptr;
        auto* activePreparedRuntime = preparedSlot != nullptr ? preparedSlot->active.get() : nullptr;
        const auto& effectiveConfig = activePreparedRuntime != nullptr ? activePreparedRuntime->config : channelConfig;
        const auto sourceFadeActive = juce::isPositiveAndBelow (outputChannel, (int) sourceFadeStates.size())
                                   && sourceFadeStates[(size_t) outputChannel].mix < 0.999999f;
        const auto dspIsIdentity = activePreparedRuntime != nullptr
                                ? activePreparedRuntime->isIdentity (bypassTrLevelCorrection)
                                : juce::isPositiveAndBelow (outputChannel, (int) channelProcessors.size())
                                ? channelProcessors[(size_t) outputChannel].isIdentity()
                                : true;
        const auto convolutionIsOff = juce::isPositiveAndBelow (outputChannel, (int) convolutionProcessors.size())
                                   ? convolutionProcessors[(size_t) outputChannel]->isOff()
                                   : true;
        const auto trIsIdentity = activePreparedRuntime != nullptr
                                ? true
                                : juce::isPositiveAndBelow (outputChannel, (int) trProcessors.size())
                                ? trProcessors[(size_t) outputChannel].isIdentity (bypassTrLevelCorrection)
                                : true;

        if (directOutputInput == nullptr && spatialInput == nullptr && activePreparedRuntime == nullptr
            && ! sourceFadeActive && dspIsIdentity && convolutionIsOff && trIsIdentity)
        {
            auto* outputSamples = outputChannelData[outputChannel];

            switch (channelConfig.source)
            {
                case OutputSourceSelect::off:
                    break;
                case OutputSourceSelect::programBusLeft:
                    juce::FloatVectorOperations::copy (outputSamples, postXtcBuffer.getReadPointer (0), numSamples);
                    break;
                case OutputSourceSelect::programBusRight:
                    juce::FloatVectorOperations::copy (outputSamples, postXtcBuffer.getReadPointer (1), numSamples);
                    break;
                case OutputSourceSelect::both:
                    juce::FloatVectorOperations::copy (outputSamples, postXtcBuffer.getReadPointer (0), numSamples);
                    juce::FloatVectorOperations::add (outputSamples, postXtcBuffer.getReadPointer (1), numSamples);
                    break;
                default:
                    for (int channel = 0; channel < juce::jmin (maximumProcessorInputChannels, postXtcBuffer.getNumChannels()); ++channel)
                        if (outputSourceIncludesProgramBus (channelConfig.source, channel))
                            juce::FloatVectorOperations::add (outputSamples, postXtcBuffer.getReadPointer (channel), numSamples);
                    break;
            }

            juce::FloatVectorOperations::multiply (outputSamples, outputGainLinear, numSamples);
            applyTrOffset (outputSamples, channelConfig.role);
            applyFixedRms(outputSamples);
            continue;
        }

        // Spatial feeds replace only source selection. Existing output gain,
        // delay, correction, TR processing and protection remain downstream.
        const auto blendSpatial = [&](juce::AudioBuffer<float>& buffer)
        {
            if (directOutputInput != nullptr || spatialInput == nullptr) return;
            const bool available = outputChannel < spatialInput->getNumChannels()
                                && numSamples <= spatialInput->getNumSamples();
            const float* spatial = available ? spatialInput->getReadPointer(outputChannel) : nullptr;
            auto* target = buffer.getWritePointer(0);
            const float step = (spatialMixEnd - spatialMixStart) / (float)numSamples;
            for (int n=0; n<numSamples; ++n)
            {
                const float mix = juce::jlimit(0.0f,1.0f,spatialMixStart + step*(float)(n+1));
                target[n] = target[n]*(1.0f-mix) + (spatial ? spatial[n] : 0.0f)*mix;
            }
        };
        if (activePreparedRuntime != nullptr)
        {
            if (directOutputInput != nullptr)
            {
                monoWorkingView.copyFrom (0, 0, *directOutputInput, outputChannel, 0, numSamples);
                if (preparedSlot->fading != nullptr)
                    transitionSourceView.copyFrom (0, 0, *directOutputInput, outputChannel, 0, numSamples);
            }
            else if (preparedSlot->fading != nullptr)
            {
                // A full-chain transition owns source selection itself. Feeding
                // each chain its own source avoids nesting the 15 ms source
                // ramp inside the 50 ms runtime crossfade.
                fillDirectSourceBuffer (monoWorkingView,
                                        activePreparedRuntime->config.source,
                                        postXtcBuffer,
                                        numSamples);
                fillDirectSourceBuffer (transitionSourceView,
                                        preparedSlot->fading->config.source,
                                        postXtcBuffer,
                                        numSamples);
            }
            else
            {
                // Source-only changes retain the established short source ramp
                // while preserving the active FIR/DSP state.
                fillSourceBuffer (monoWorkingView, outputChannel, effectiveConfig, postXtcBuffer, numSamples);
            }

            blendSpatial(monoWorkingView);
            if (preparedSlot->fading != nullptr) blendSpatial(transitionSourceView);
            convolutionWorkingView.clear();
            activePreparedRuntime->process (monoWorkingView,
                                            convolutionWorkingView,
                                            numSamples,
                                            bypassTrLevelCorrection);
            for(int i=0;i<2;++i)mergePeak(stagePeaks[(size_t)i],activePreparedRuntime->stagePeaks[(size_t)i]);
            applyTrOffset (convolutionWorkingView.getWritePointer (0), activePreparedRuntime->config.role);

            if (preparedSlot->fading != nullptr)
            {
                transitionWorkingView.clear();
                preparedSlot->fading->process (transitionSourceView,
                                                transitionWorkingView,
                                                numSamples,
                                                bypassTrLevelCorrection);
                applyTrOffset (transitionWorkingView.getWritePointer (0), preparedSlot->fading->config.role);

                const auto transitionSamples = juce::jmax (1.0, currentSampleRate * runtimeTransitionSeconds);
                auto mix = preparedSlot->transitionMix;
                const auto step = 1.0f / (float) transitionSamples;
                auto* currentSamples = convolutionWorkingView.getWritePointer (0);
                const auto* oldSamples = transitionWorkingView.getReadPointer (0);
                for (int sample = 0; sample < numSamples; ++sample)
                {
                    mix = juce::jmin (1.0f, mix + step);
                    currentSamples[sample] = oldSamples[sample] * (1.0f - mix)
                                         + currentSamples[sample] * mix;
                }
                preparedSlot->transitionMix = mix;
            }

            convolutionWorkingView.applyGain (outputGainLinear);
            applyFixedRms(convolutionWorkingView.getWritePointer(0));
            juce::FloatVectorOperations::copy (outputChannelData[outputChannel], convolutionWorkingView.getReadPointer (0), numSamples);
            continue;
        }

        if (directOutputInput != nullptr)
            monoWorkingView.copyFrom (0, 0, *directOutputInput, outputChannel, 0, numSamples);
        else
            fillSourceBuffer (monoWorkingView, outputChannel, channelConfig, postXtcBuffer, numSamples);

        blendSpatial(monoWorkingView);
        if (juce::isPositiveAndBelow (outputChannel, (int) channelProcessors.size()))
            channelProcessors[(size_t) outputChannel].process (monoWorkingView);

        observeBuffer(stagePeaks[0],monoWorkingView,numSamples);
        convolutionWorkingView.clear();

        if (juce::isPositiveAndBelow (outputChannel, (int) convolutionProcessors.size()))
            convolutionProcessors[(size_t) outputChannel]->process (monoWorkingView, convolutionWorkingView);
        else
            convolutionWorkingView.copyFrom (0, 0, monoWorkingView, 0, 0, numSamples);

        observeBuffer(stagePeaks[1],convolutionWorkingView,numSamples);
        if (juce::isPositiveAndBelow (outputChannel, (int) trProcessors.size()))
            trProcessors[(size_t) outputChannel].process (convolutionWorkingView, bypassTrLevelCorrection);

        convolutionWorkingView.applyGain (outputGainLinear);
        applyTrOffset (convolutionWorkingView.getWritePointer (0), channelConfig.role);
        applyFixedRms(convolutionWorkingView.getWritePointer(0));
        juce::FloatVectorOperations::copy (outputChannelData[outputChannel], convolutionWorkingView.getReadPointer (0), numSamples);
    }
    if(mimo)
    {
        for(int row=0;row<(int)mimo->outputs.size();++row)
        {
            auto* samples=mimo->output.getWritePointer(row);
            for(int n=0;n<numSamples;++n)samples[n]*=outputGainLinear*(directOutputInput?1.f:fixedRmsStart+(fixedRmsEnd-fixedRmsStart)*(float)(n+1)/numSamples);
            for(int n=0;n<numSamples;++n)stagePeaks[1].observe(samples[n]);
            if(auto* target=outputChannelData[mimo->outputs[(size_t)row]])juce::FloatVectorOperations::copy(target,samples,numSamples);
        }
        // Unselected paths retain their mono correction. Align them to the
        // matrix's common processing/reference delay once, never helper onset.
        const int delay=mimo->alignmentSamples();
        if(delay>0)for(int n=0;n<numSamples;++n)
        {
            for(int c=0;c<numOutputChannels;++c)if(!mimo->owns(c)&&outputChannelData[c])
            {auto* history=mimo->otherDelay.getWritePointer(c);const float value=outputChannelData[c][n];outputChannelData[c][n]=history[mimo->delayPosition];history[mimo->delayPosition]=value;}
            mimo->delayPosition=(mimo->delayPosition+1)%delay;
        }
    }
    correctionWarmup=std::max(0,correctionWarmup-numSamples);
    if(!deferPhysicalCalibration)finishPhysicalOutputs(outputChannelData,numOutputChannels,numSamples);
}

void OutputChainProcessor::finishPhysicalOutputs(float* const* outputs,int channels,int samples,bool rawDeviceResponseAcquisition)
{
    runtimePeakBlock={};
    recentProtectedSampleCount.store(0,std::memory_order_release);
    recentNonFiniteSampleCount.store(0,std::memory_order_release);
    if(!outputs||samples<=0)return;
    if(rawDeviceResponseAcquisition!=physicalCalibrationWasRaw)
    {
        for(auto& processor:calibrationProcessors)if(processor)processor->reset();
        for(auto& slot:preparedRuntimeSlots)
        {if(slot.active)slot.active->calibration.reset();if(slot.fading)slot.fading->calibration.reset();}
        physicalCalibrationWasRaw=rawDeviceResponseAcquisition;
    }
    for(int channel=0;channel<channels;++channel)
    {
        if(!outputs[channel])continue;
        if((size_t)channel<config.size()&&samples<=monoWorkingBuffer.getNumSamples())
        {
            auto& slot=preparedRuntimeSlots[(size_t)channel];
            juce::AudioBuffer<float> current(monoWorkingBuffer.getArrayOfWritePointers(),1,samples);
            juce::AudioBuffer<float> previous(transitionWorkingBuffer.getArrayOfWritePointers(),1,samples);
            current.copyFrom(0,0,outputs[channel],samples);
            if(!rawDeviceResponseAcquisition)
            {
                if(slot.fading)previous.copyFrom(0,0,current,0,0,samples);
                if(slot.active)slot.active->calibration.process(current,samples);
                else calibrationProcessors[(size_t)channel]->process(current,samples);
                if(slot.fading)
                {
                    slot.fading->calibration.process(previous,samples);
                    const auto step=1.f/(float)juce::jmax(1.0,currentSampleRate*runtimeTransitionSeconds);
                    auto mix=slot.calibrationMix;
                    for(int n=0;n<samples;++n)
                    {mix=std::min(1.f,mix+step);current.setSample(0,n,previous.getSample(0,n)*(1-mix)+current.getSample(0,n)*mix);}
                    slot.calibrationMix=mix;
                }
            }
            // Raw acquisition has no response history to fade; the next normal
            // request still uses its own capture purpose and calibrated output.
            else slot.calibrationMix=1.f;
            juce::FloatVectorOperations::copy(outputs[channel],current.getReadPointer(0),samples);
        }
        else if((size_t)channel<config.size())
            juce::FloatVectorOperations::clear(outputs[channel],samples);
        protectOutputSamples(outputs[channel],samples);
    }
}

void OutputChainProcessor::ensureRuntimeCapacity (size_t channelCount)
{
    if (channelProcessors.size() >= channelCount)
        return;

    const auto previousSize = channelProcessors.size();
    channelProcessors.resize (channelCount);
    trProcessors.resize (channelCount);
    convolutionProcessors.resize (channelCount);
    calibrationProcessors.resize (channelCount);
    sourceFadeStates.resize (channelCount);
    preparedRuntimeSlots.resize (channelCount);

    for (size_t index = previousSize; index < channelProcessors.size(); ++index)
    {
        convolutionProcessors[index] = std::make_unique<MonoConvolutionBlock> (formatManager, 1, 0);
        calibrationProcessors[index] = std::make_unique<PhysicalResponseCalibration> (formatManager);
    }
}

void OutputChainProcessor::applyRuntimeSpecToRuntimes()
{
    for (auto& processor : channelProcessors)
        processor.prepare (currentSampleRate, currentBlockSize);
    for (auto& processor : trProcessors)
        processor.prepare (currentSampleRate, currentBlockSize);
    for (auto& processor : convolutionProcessors)
        if (processor != nullptr)
            processor->prepare (currentSampleRate, currentBlockSize);
}

void OutputChainProcessor::applyConfigToRuntimes()
{
    for (size_t index = 0; index < config.size() && index < channelProcessors.size(); ++index)
    {
        calibrationProcessors[index]->prepare(config[index],currentSampleRate,currentBlockSize);
        channelProcessors[index].setConfig (config[index].role==OutputRole::none?ChannelDspConfig{}:config[index].dsp);
        if (index < trProcessors.size())
            trProcessors[index].setConfig (isTrOutput (config[index].role), config[index].dsp);
        if (convolutionProcessors[index] != nullptr)
            convolutionProcessors[index]->setConfig (config[index].role==OutputRole::none?InputConvolutionConfig{}:config[index].convolution);
    }
}

float OutputChainProcessor::readSourceSample (OutputSourceSelect source,
                                              const juce::AudioBuffer<float>& postXtcBuffer,
                                              int sample) const noexcept
{
    switch (source)
    {
        case OutputSourceSelect::off:
            return 0.0f;
        case OutputSourceSelect::programBusLeft:
            return postXtcBuffer.getSample (0, sample);
        case OutputSourceSelect::programBusRight:
            return postXtcBuffer.getSample (1, sample);
        case OutputSourceSelect::both:
            return postXtcBuffer.getSample (0, sample) + postXtcBuffer.getSample (1, sample);
    }

    float sum = 0.0f;
    for (int channel = 0; channel < juce::jmin (maximumProcessorInputChannels, postXtcBuffer.getNumChannels()); ++channel)
        if (outputSourceIncludesProgramBus (source, channel)) sum += postXtcBuffer.getSample (channel, sample);
    return sum;
}

void OutputChainProcessor::fillSourceBuffer (juce::AudioBuffer<float>& destination,
                                             int outputChannel,
                                             const OutputChannelConfig& channelConfig,
                                             const juce::AudioBuffer<float>& postXtcBuffer,
                                             int numSamples)
{
    destination.clear();

    if (! juce::isPositiveAndBelow (outputChannel, (int) sourceFadeStates.size()))
    {
        for (int sample = 0; sample < numSamples; ++sample)
            destination.setSample (0, sample, readSourceSample (channelConfig.source, postXtcBuffer, sample));
        return;
    }

    auto& fade = sourceFadeStates[(size_t) outputChannel];
    if (fade.mix >= 0.999999f)
    {
        fade.previous = channelConfig.source;
        fade.current = channelConfig.source;
        for (int sample = 0; sample < numSamples; ++sample)
            destination.setSample (0, sample, readSourceSample (channelConfig.source, postXtcBuffer, sample));
        return;
    }

    const auto rampSamples = juce::jmax (1.0, currentSampleRate * sourceRampSeconds);
    const auto step = 1.0f / (float) rampSamples;
    auto mix = fade.mix;
    auto* samples = destination.getWritePointer (0);

    for (int sample = 0; sample < numSamples; ++sample)
    {
        mix = juce::jmin (1.0f, mix + step);
        const auto previousSample = readSourceSample (fade.previous, postXtcBuffer, sample);
        const auto currentSample = readSourceSample (fade.current, postXtcBuffer, sample);
        samples[sample] = previousSample * (1.0f - mix) + currentSample * mix;
    }

    fade.mix = mix;
    if (fade.mix >= 0.999999f)
    {
        fade.previous = channelConfig.source;
        fade.current = channelConfig.source;
        fade.mix = 1.0f;
    }
}

void OutputChainProcessor::fillDirectSourceBuffer (
    juce::AudioBuffer<float>& destination,
    OutputSourceSelect source,
    const juce::AudioBuffer<float>& postXtcBuffer,
    int numSamples) const
{
    destination.clear();
    if (destination.getNumChannels() == 0 || numSamples <= 0)
        return;

    auto* samples = destination.getWritePointer (0);
    for (int sample = 0; sample < numSamples; ++sample)
        samples[sample] = readSourceSample (source, postXtcBuffer, sample);
}

void OutputChainProcessor::protectOutputBuffer (juce::AudioBuffer<float>& monoBuffer, int numSamples)
{
    if (monoBuffer.getNumChannels() == 0 || numSamples <= 0)
        return;

    protectOutputSamples (monoBuffer.getWritePointer (0), numSamples);
}

void OutputChainProcessor::protectOutputSamples (float* samples, int numSamples)
{
    if (samples == nullptr || numSamples <= 0)
        return;

    int protectedCount = 0;
    int nonFiniteCount = 0;

    for (int sampleIndex = 0; sampleIndex < numSamples; ++sampleIndex)
    {
        runtimePeakBlock.observe (samples[sampleIndex], safetySoftClipThreshold);
        samples[sampleIndex] = protectOutputSample (samples[sampleIndex], protectedCount, nonFiniteCount);
    }

    recentProtectedSampleCount.fetch_add (protectedCount, std::memory_order_release);
    recentNonFiniteSampleCount.fetch_add (nonFiniteCount, std::memory_order_release);
}

int OutputChainProcessor::getRecentProtectedSampleCount() const noexcept
{
    return recentProtectedSampleCount.load (std::memory_order_acquire);
}

int OutputChainProcessor::getRecentNonFiniteSampleCount() const noexcept
{
    return recentNonFiniteSampleCount.load (std::memory_order_acquire);
}

std::optional<InputConvolutionConfig> OutputChainProcessor::getActiveOutputConvolution (int index) const
{
    if (juce::isPositiveAndBelow (index, (int) preparedRuntimeSlots.size())
        && preparedRuntimeSlots[(size_t) index].active != nullptr)
        return preparedRuntimeSlots[(size_t) index].active->convolution.getActiveConvolutionConfig();
    if (juce::isPositiveAndBelow (index, (int) convolutionProcessors.size())
        && convolutionProcessors[(size_t) index] != nullptr)
        return convolutionProcessors[(size_t) index]->getActiveConvolutionConfig();
    return std::nullopt;
}

bool OutputChainProcessor::isOutputConvolutionInstalled (
    int outputIndex,
    const InputConvolutionConfig& expected,
    juce::String& error) const
{
    if (juce::isPositiveAndBelow (outputIndex, (int) preparedRuntimeSlots.size())
        && preparedRuntimeSlots[(size_t) outputIndex].active != nullptr)
    {
        const auto& runtime = *preparedRuntimeSlots[(size_t) outputIndex].active;
        if (! runtime.matchesConvolution (expected))
        {
            error = "The audio runtime did not activate the requested FIR.";
            return false;
        }

        error.clear();
        return true;
    }

    if (! juce::isPositiveAndBelow (outputIndex,
                                    (int) convolutionProcessors.size())
        || convolutionProcessors[(size_t) outputIndex] == nullptr)
    {
        error = "The selected hardware output has no convolution runtime.";
        return false;
    }

    const auto& processor = *convolutionProcessors[(size_t) outputIndex];
    if (! processor.matchesLoadedConfig (expected))
    {
        error = processor.getLastLoadError();
        if (error.isEmpty())
            error = "The audio runtime did not activate the requested FIR.";
        return false;
    }

    error.clear();
    return true;
}

bool OutputChainProcessor::hasPreparedOutputRuntime (
    int outputIndex,
    const OutputChannelConfig& expected) const noexcept
{
    return juce::isPositiveAndBelow (outputIndex, (int) preparedRuntimeSlots.size())
        && preparedRuntimeSlots[(size_t) outputIndex].active != nullptr
        && sameOutputConfig (preparedRuntimeSlots[(size_t) outputIndex].active->config, expected);
}

std::unique_ptr<OutputChainProcessor::PreparedOutputRuntime>
OutputChainProcessor::prepareOutputRuntime (
    int outputIndex,
    const OutputChannelConfig& newConfig,
    double sampleRate,
    int maximumBlockSize,
    juce::String& error) const
{
    if (outputIndex < 0)
    {
        error = "The selected hardware output index is invalid.";
        return nullptr;
    }

    auto prepared = std::make_unique<PreparedOutputRuntime>();
    prepared->outputIndex = outputIndex;
    prepared->config = newConfig;
    prepared->runtime = std::make_unique<OutputRuntime> (formatManager);
    prepared->runtime->prepare (newConfig, sampleRate, maximumBlockSize);

    if (!validOutputResponseCalibration(newConfig.speakerCalibration)||!validOutputResponseCalibration(newConfig.trCalibration)
        || !prepared->runtime->calibration.ready(newConfig) || ! prepared->runtime->matchesConvolution (newConfig.convolution))
    {
        error = prepared->runtime->convolution.getLastLoadError();
        if (error.isEmpty())
            error = "The requested hardware-output runtime could not be prepared.";
        return nullptr;
    }

    error.clear();
    return prepared;
}

bool OutputChainProcessor::installPreparedOutputRuntimes (
    std::vector<std::unique_ptr<PreparedOutputRuntime>>& batch,
    juce::String& error)
{
    for (size_t index = 0; index < batch.size(); ++index)
    {
        const auto& prepared = batch[index];
        if (prepared == nullptr || prepared->runtime == nullptr)
        {
            error = "The prepared hardware-output batch contains an empty runtime.";
            return false;
        }

        if (! juce::isPositiveAndBelow (prepared->outputIndex, (int) preparedRuntimeSlots.size()))
        {
            error = "The selected hardware output has no prepared runtime slot.";
            return false;
        }

        if (!prepared->runtime->calibration.ready(prepared->config) || ! prepared->runtime->matchesConvolution (prepared->config.convolution))
        {
            error = "A prepared hardware-output runtime does not match its requested FIR.";
            return false;
        }

        if (preparedRuntimeSlots[(size_t) prepared->outputIndex].fading != nullptr)
        {
            error = "A previous hardware-output transition is awaiting control-thread reclamation.";
            return false;
        }

        for (size_t previousIndex = 0; previousIndex < index; ++previousIndex)
        {
            if (batch[previousIndex] != nullptr
                && batch[previousIndex]->outputIndex == prepared->outputIndex)
            {
                error = "The prepared hardware-output batch assigns the same output more than once.";
                return false;
            }
        }
    }

    for (auto& prepared : batch)
    {
        auto& slot = preparedRuntimeSlots[(size_t) prepared->outputIndex];
        const auto newSource = prepared->config.source;
        auto& sourceFade = sourceFadeStates[(size_t) prepared->outputIndex];
        const auto sourceOnlyChange = slot.active != nullptr
                                   && sameOutputConfigExceptSource (slot.active->config, prepared->config)
                                   && slot.active->config.source != newSource;
        if (sourceOnlyChange)
        {
            // Preserve the live DSP/FIR instance and its tail. The unused
            // prepared replacement remains owned by the caller's batch until
            // after the callback lock is released.
            sourceFade.previous = slot.active->config.source;
            sourceFade.current = newSource;
            sourceFade.mix = 0.0f;
            slot.active->config.source = newSource;
            continue;
        }

        // Full-chain changes use only the 50 ms chain crossfade. Do not leave
        // a second shared source fade active inside it.
        sourceFade.previous = newSource;
        sourceFade.current = newSource;
        sourceFade.mix = 1.0f;

        if (slot.active == nullptr)
        {
            slot.transitionMix = 1.0f; slot.calibrationMix = 1.0f;
        }

        slot.fading = std::move (slot.active);
        slot.active = std::move (prepared->runtime);
        slot.transitionMix = slot.fading != nullptr ? 0.0f : 1.0f;
        slot.calibrationMix = slot.transitionMix;
    }

    error.clear();
    return true;
}

bool OutputChainProcessor::preparedRuntimeBatchCoversChangedOutputs (
    const std::vector<std::unique_ptr<PreparedOutputRuntime>>& batch,
    const std::vector<OutputChannelConfig>& prospectiveConfig,
    juce::String& error) const
{
    if (prospectiveConfig.size() != config.size()
        || prospectiveConfig.size() != preparedRuntimeSlots.size())
    {
        error = "The hardware-output topology changed and must be prepared through the lifecycle path. Requested "
            + juce::String ((int) prospectiveConfig.size()) + ", configured " + juce::String ((int) config.size())
            + ", prepared slots " + juce::String ((int) preparedRuntimeSlots.size()) + ".";
        return false;
    }

    for (size_t outputIndex = 0; outputIndex < prospectiveConfig.size(); ++outputIndex)
    {
        if (sameOutputConfig (config[outputIndex], prospectiveConfig[outputIndex]))
            continue;

        auto found = false;
        for (const auto& prepared : batch)
        {
            if (prepared != nullptr && prepared->outputIndex == (int) outputIndex
                && sameOutputConfig (prepared->config, prospectiveConfig[outputIndex]))
            {
                found = true;
                break;
            }
        }

        if (! found)
        {
            error = "Every changed hardware output must have a matching prepared runtime.";
            return false;
        }
    }

    error.clear();
    return true;
}

bool OutputChainProcessor::installPreparedOutputRuntimesAndConfig (
    std::vector<std::unique_ptr<PreparedOutputRuntime>>& batch,
    std::vector<OutputChannelConfig>& prospectiveConfig,
    std::vector<OutputChannelConfig>& retiredConfig,
    juce::String& error)
{
    if (! retiredConfig.empty())
    {
        error = "The caller must reclaim the previous hardware-output config before another publication.";
        return false;
    }

    if (! preparedRuntimeBatchCoversChangedOutputs (batch, prospectiveConfig, error))
        return false;

    if (! installPreparedOutputRuntimes (batch, error))
        return false;

    retiredConfig.swap (config);
    config.swap (prospectiveConfig);
    configuredOutputCount = config.size();
    error.clear();
    return true;
}

bool OutputChainProcessor::takeCompletedOutputRuntimeTransitions (
    std::vector<RetiredOutputRuntime>& retired,
    bool forceComplete)
{
    size_t completedCount = 0;
    for (const auto& slot : preparedRuntimeSlots)
        if (slot.fading != nullptr && (forceComplete || (slot.transitionMix >= 0.999999f && slot.calibrationMix >= 0.999999f)))
            ++completedCount;

    if (retired.capacity() - retired.size() < completedCount)
        return false;

    for (auto& slot : preparedRuntimeSlots)
    {
        if (slot.fading != nullptr && (forceComplete || (slot.transitionMix >= 0.999999f && slot.calibrationMix >= 0.999999f)))
        {
            retired.emplace_back();
            retired.back().runtime = std::move (slot.fading);
            slot.transitionMix = 1.0f; slot.calibrationMix = 1.0f;
        }
    }

    return true;
}
} // namespace xtc
