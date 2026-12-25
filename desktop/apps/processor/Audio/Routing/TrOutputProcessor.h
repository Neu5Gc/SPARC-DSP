#pragma once
#include "JuceIncludes.h"
#include "Routing/RoutingModel.h"
#include "Routing/TrOutputProcessing.h"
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
    void rebuildSlopeFilters();
    bool enabledForOutput=false,prepared=false,slopeActive=false;
    ChannelDspConfig config;
    double currentSampleRate=48000,attackCoefficient=0,releaseCoefficient=0,gainReductionDb=0;
    juce::SmoothedValue<float> deviceGain{1.f};
    TrSlopeResponse slope;
    struct History { double z1=0, z2=0; };
    std::vector<History> history;
};
}
