#pragma once
#include "JuceIncludes.h"
#include "Routing/RoutingModel.h"
namespace xtc
{
class TrOutputProcessor
{
public:
    TrOutputProcessor();
    void prepare(double sampleRate,int maximumBlockSize);
    void reset();
    void setConfig(bool outputIsTr,const ChannelDspConfig&);
    void process(juce::AudioBuffer<float>&,bool bypassLevelCorrection=false);
    bool isIdentity(bool bypassLevelCorrection=false) const noexcept;
private:
    using Coefficients=juce::dsp::IIR::Coefficients<float>;
    using IirFilter=juce::dsp::ProcessorDuplicator<juce::dsp::IIR::Filter<float>,Coefficients>;
    void rebuildSlopeFilters();
    bool enabledForOutput=false,prepared=false,slopeActive=false;
    ChannelDspConfig config;
    double currentSampleRate=48000,attackCoefficient=0,releaseCoefficient=0,gainReductionDb=0;
    juce::SmoothedValue<float> deviceGain{1.f};
    IirFilter lowShelf,highShelf;
};
}
