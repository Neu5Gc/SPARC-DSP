#pragma once
#include "Audio/Routing/RoutingDsp.h"
#include "Routing/RoutingModel.h"
#include <juce_cryptography/juce_cryptography.h>
#include <algorithm>

namespace xtc
{
// Prepared with the complete output transaction, rendered only at the physical
// output boundary. It must never process the logical inputs of a room matrix.
class PhysicalResponseCalibration
{
public:
    explicit PhysicalResponseCalibration(juce::AudioFormatManager& formats):convolution(formats,1,0){}
    void prepare(const OutputChannelConfig& channel,double rate,int block)
    {
        const auto* requested=physicalResponseCalibration(channel);
        enabled=requested&&requested->enabled;
        ChannelDspConfig dspConfig;
        if(enabled){dspConfig.gainDb=requested->gainDb;dspConfig.peqBands=requested->peqBands;}
        dsp.prepare(rate,block);dsp.setConfig(dspConfig);
        convolution.prepare(rate,block);convolution.setConfig(enabled?requested->convolution:InputConvolutionConfig{});
        usable=(!requested||validOutputResponseCalibration(*requested))&&ready(channel);
        scratch.setSize(1,block,false,false,true);
        fingerprint.clear();
        if(enabled && (requested->gainDb!=0 || requested->convolution.mode!=InputConvolutionMode::off
            ||std::any_of(requested->peqBands.begin(),requested->peqBands.end(),[](const auto& band){return band.enabled;})))
        {
            auto response=*requested;response.convolution.filePath.clear();
            auto value=serialiseOutputResponseCalibration(response);auto* object=value.getDynamicObject();
            if(const auto fir=convolution.rmsCoefficients())
            {
                object->setProperty("sampleRate",fir->sampleRate);
                object->setProperty("firSha256",juce::SHA256(fir->taps.data(),fir->taps.size()*sizeof(float)).toHexString());
            }
            object->setProperty("usable",usable);const auto json=juce::JSON::toString(value,false);
            fingerprint=juce::SHA256(json.toRawUTF8(),(size_t)json.getNumBytesAsUTF8()).toHexString();
        }
    }
    void reset() noexcept {dsp.reset();convolution.reset();}
    bool ready(const OutputChannelConfig& channel) const noexcept
    {
        const auto* requested=physicalResponseCalibration(channel);
        return convolution.matchesLoadedConfig(requested&&requested->enabled?requested->convolution:InputConvolutionConfig{});
    }
    int finiteHistorySamples()const noexcept{return enabled?convolution.finiteHistorySamples():0;}
    std::shared_ptr<const spatial::RmsOutputFir> rmsCoefficients()const{return convolution.rmsCoefficients();}
    const juce::String& identity()const noexcept{return fingerprint;}
    void process(juce::AudioBuffer<float>& buffer,int samples)
    {
        if(!enabled)return;
        if(!usable||samples>scratch.getNumSamples()){buffer.clear();return;}
        dsp.process(buffer);
        juce::AudioBuffer<float> view(scratch.getArrayOfWritePointers(),1,samples);
        // MonoConvolutionBlock mixes into its destination, including its dry
        // and one-tap paths. Reused scratch must start empty for every block.
        view.clear();
        convolution.process(buffer,view);buffer.copyFrom(0,0,view,0,0,samples);
    }
private:
    bool enabled=false;
    bool usable=true;
    MonoDspChain dsp;
    MonoConvolutionBlock convolution;
    juce::AudioBuffer<float> scratch;
    juce::String fingerprint;
};

// Control preparation only. Neither capture start nor callbacks hash or walk
// coefficients. Empty per-output fingerprints describe the neutral chain.
inline juce::String makePhysicalResponseCalibrationIdentity(const std::vector<OutputChannelConfig>& channels,
    const std::vector<juce::String>& fingerprints)
{
    juce::Array<juce::var> outputs;
    for(size_t index=0;index<channels.size()&&index<fingerprints.size();++index)
    {
        if(fingerprints[index].isEmpty())continue;
        auto* entry=new juce::DynamicObject;entry->setProperty("output",(int)index);
        entry->setProperty("role",toPersistentString(channels[index].role));entry->setProperty("speakerPosition",channels[index].speakerPosition);
        entry->setProperty("response",fingerprints[index]);outputs.add(entry);
    }
    if(outputs.isEmpty())return "physical-response-v1-neutral";
    const auto json=juce::JSON::toString(outputs,false);
    return "physical-response-v1-"+juce::SHA256(json.toRawUTF8(),(size_t)json.getNumBytesAsUTF8()).toHexString();
}
}
