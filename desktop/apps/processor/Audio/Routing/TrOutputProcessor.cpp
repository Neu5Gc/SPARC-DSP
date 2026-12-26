#include "TrOutputProcessor.h"
#include "Routing/TrOutputProcessing.h"
#include <cmath>
namespace xtc
{
TrOutputProcessor::TrOutputProcessor() = default;
void TrOutputProcessor::prepare(double rate,int block)
{
    currentSampleRate=std::isfinite(rate)&&rate>0?rate:48000;
    juce::ignoreUnused(block);
    deviceGain.reset(currentSampleRate,.02);
    prepared=true;setConfig(enabledForOutput,config);reset();
}
void TrOutputProcessor::reset()
{
    std::fill(history.begin(),history.end(),History{});
    gainReductionDb=0;
    deviceGain.setCurrentAndTargetValue(deviceGain.getTargetValue());
}
void TrOutputProcessor::setConfig(bool tr,const ChannelDspConfig& next)
{
    const bool enteringTr=tr&&!enabledForOutput;
    enabledForOutput=tr;config=next;
    config.trSlope=sanitiseTrSlopeShapingConfig(config.trSlope);
    config.trCompressor=sanitiseTrCompressorConfig(config.trCompressor);
    config.trDeviceGainDb=std::isfinite(config.trDeviceGainDb)?std::clamp(config.trDeviceGainDb,-60.0,12.0):0;
    const auto gain=juce::Decibels::decibelsToGain((float)config.trDeviceGainDb);
    // A new TR has no previous device level. Smooth only subsequent edits.
    if(enteringTr) deviceGain.setCurrentAndTargetValue(gain);
    else deviceGain.setTargetValue(gain);
    slopeActive=tr&&isTrSlopeShapingActive(config.trSlope);
    attackCoefficient=std::exp(-1.0/(.001*currentSampleRate*config.trCompressor.attackMs));
    releaseCoefficient=std::exp(-1.0/(.001*currentSampleRate*config.trCompressor.releaseMs));
    if(prepared)rebuildSlopeFilters();
}
bool TrOutputProcessor::isIdentity(bool bypass) const noexcept
{return !enabledForOutput||(!slopeActive&&(bypass||(!config.trCompressor.enabled&&config.trDeviceGainDb==0&&!deviceGain.isSmoothing())));}
void TrOutputProcessor::rebuildSlopeFilters()
{
    slope=slopeActive?makeTrSlopeResponse(config.trSlope,currentSampleRate):TrSlopeResponse{};
    history.assign(slope.sections.size(),{});
}
void TrOutputProcessor::process(juce::AudioBuffer<float>& mono,bool bypass)
{
    if(isIdentity(bypass)||mono.getNumChannels()==0)return;
    juce::ScopedNoDenormals noDenormals;
    auto* samples=mono.getWritePointer(0);
    for(int n=0;n<mono.getNumSamples();++n)if(!std::isfinite(samples[n]))samples[n]=0;
    if(slopeActive) for(int n=0;n<mono.getNumSamples();++n)
    {
        double x=samples[n]*slope.gain;
        for(size_t i=0;i<history.size();++i)
        {
            const auto& c=slope.sections[i];
            auto& state=history[i];
            const double y=c.b0*x+state.z1;
            state.z1=c.b1*x-c.a1*y+state.z2;
            state.z2=c.b2*x-c.a2*y;
            x=y;
        }
        samples[n]=(float)x;
    }
    if(bypass)return; // Measurement/reference level does not traverse dynamics or preference gain.
    for(int n=0;n<mono.getNumSamples();++n)
    {
        if(config.trCompressor.enabled)
        {
            const double level=20*std::log10(std::max(1.e-12,std::abs((double)samples[n])));
            const double target=trCompressorReductionDb(level,config.trCompressor);
            const double coefficient=target<gainReductionDb?attackCoefficient:releaseCoefficient;
            gainReductionDb=target+coefficient*(gainReductionDb-target);
            samples[n]*=juce::Decibels::decibelsToGain((float)(gainReductionDb+config.trCompressor.makeupDb));
        }
        else gainReductionDb=0;
        samples[n]*=deviceGain.getNextValue();
        if(!std::isfinite(samples[n]))samples[n]=0;
    }
}
}
