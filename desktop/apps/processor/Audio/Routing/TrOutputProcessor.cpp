#include "TrOutputProcessor.h"
#include "Routing/TrOutputProcessing.h"
#include <cmath>
namespace xtc
{
TrOutputProcessor::TrOutputProcessor()
{
    lowShelf.state=Coefficients::makeLowShelf(48000,80.f,.70710678f,1.f);
    highShelf.state=Coefficients::makeHighShelf(48000,80.f,.70710678f,1.f);
}
void TrOutputProcessor::prepare(double rate,int block)
{
    currentSampleRate=std::isfinite(rate)&&rate>0?rate:48000;
    const juce::dsp::ProcessSpec spec{currentSampleRate,(juce::uint32)std::max(64,block),1};
    lowShelf.prepare(spec);highShelf.prepare(spec);deviceGain.reset(currentSampleRate,.02);
    prepared=true;setConfig(enabledForOutput,config);reset();
}
void TrOutputProcessor::reset()
{lowShelf.reset();highShelf.reset();gainReductionDb=0;deviceGain.setCurrentAndTargetValue(deviceGain.getTargetValue());}
void TrOutputProcessor::setConfig(bool tr,const ChannelDspConfig& next)
{
    enabledForOutput=tr;config=next;
    config.trSlope=sanitiseTrSlopeShapingConfig(config.trSlope);
    config.trCompressor=sanitiseTrCompressorConfig(config.trCompressor);
    config.trDeviceGainDb=std::isfinite(config.trDeviceGainDb)?std::clamp(config.trDeviceGainDb,-60.0,12.0):0;
    deviceGain.setTargetValue(juce::Decibels::decibelsToGain((float)config.trDeviceGainDb));
    slopeActive=tr&&isTrSlopeShapingActive(config.trSlope);
    attackCoefficient=std::exp(-1.0/(.001*currentSampleRate*config.trCompressor.attackMs));
    releaseCoefficient=std::exp(-1.0/(.001*currentSampleRate*config.trCompressor.releaseMs));
    if(prepared)rebuildSlopeFilters();
}
bool TrOutputProcessor::isIdentity(bool bypass) const noexcept
{return !enabledForOutput||(!slopeActive&&(bypass||(!config.trCompressor.enabled&&config.trDeviceGainDb==0&&!deviceGain.isSmoothing())));}
void TrOutputProcessor::rebuildSlopeFilters()
{
    const float pivot=(float)std::clamp(config.trSlope.pivotFrequencyHz,10.0,currentSampleRate*.45);
    const double lo=slopeActive?evaluateTrSlopeGainDbAtFrequency(config.trSlope,10,currentSampleRate):0;
    const double hi=slopeActive?evaluateTrSlopeGainDbAtFrequency(config.trSlope,currentSampleRate*.45,currentSampleRate):0;
    *lowShelf.state=*Coefficients::makeLowShelf(currentSampleRate,pivot,.70710678f,juce::Decibels::decibelsToGain((float)lo));
    *highShelf.state=*Coefficients::makeHighShelf(currentSampleRate,pivot,.70710678f,juce::Decibels::decibelsToGain((float)hi));
}
void TrOutputProcessor::process(juce::AudioBuffer<float>& mono,bool bypass)
{
    if(isIdentity(bypass)||mono.getNumChannels()==0)return;
    juce::ScopedNoDenormals noDenormals;
    auto* samples=mono.getWritePointer(0);
    for(int n=0;n<mono.getNumSamples();++n)if(!std::isfinite(samples[n]))samples[n]=0;
    if(slopeActive){juce::dsp::AudioBlock<float> block(mono);juce::dsp::ProcessContextReplacing<float> context(block);lowShelf.process(context);highShelf.process(context);}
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
