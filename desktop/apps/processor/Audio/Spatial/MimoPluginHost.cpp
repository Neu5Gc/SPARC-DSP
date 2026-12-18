#include "MimoPluginHost.h"
#include <algorithm>
namespace xtc::spatial
{
MimoPluginHost::~MimoPluginHost(){if(plugin)plugin->releaseResources();}
bool MimoPluginHost::prepare(std::unique_ptr<juce::AudioPluginInstance> candidate,int in,int out,int maximumBlockSize,const juce::MemoryBlock& state,juce::String& error)
{
    if(!candidate||in<1||out<1||in>32||out>32||maximumBlockSize<1||maximumBlockSize>8192){error="Invalid MIMO plugin channel capacity.";return false;}
    if(state.getSize()>0)candidate->setStateInformation(state.getData(),(int)state.getSize());
    auto original=candidate->getBusesLayout();
    if(candidate->getTotalNumInputChannels()!=in||candidate->getTotalNumOutputChannels()!=out)
    {
        if(candidate->getBusCount(true)<1||candidate->getBusCount(false)<1){error="The plugin has no audio input/output bus.";return false;}
        auto layout=original;
        for(auto&b:layout.inputBuses)b=juce::AudioChannelSet::disabled();
        for(auto&b:layout.outputBuses)b=juce::AudioChannelSet::disabled();
        // A channel count alone is insufficient for height-aware VST3 plugins.
        // Prefer named layouts, then ask the candidate about bounded alternatives.
        const auto options=[](int n)
        {
            juce::Array<juce::AudioChannelSet> result;
            if(n==10)result.add(juce::AudioChannelSet::create5point1point4());
            if(n==12)result.add(juce::AudioChannelSet::create7point1point4());
            if(n==14)result.add(juce::AudioChannelSet::create9point1point4());
            if(n==16)result.add(juce::AudioChannelSet::create9point1point6());
            result.addIfNotAlreadyThere(juce::AudioChannelSet::canonicalChannelSet(n));
            for(const auto& set:juce::AudioChannelSet::channelSetsWithNumberOfChannels(n))
                if(set.getAmbisonicOrder()<0)result.addIfNotAlreadyThere(set);
            result.addIfNotAlreadyThere(juce::AudioChannelSet::discreteChannels(n));
            return result;
        };
        bool accepted=false;
        for(const auto& input:options(in))
        {
            for(const auto& output:options(out))
            {
                layout.inputBuses.set(0,input);layout.outputBuses.set(0,output);
                if(candidate->setBusesLayout(layout)){accepted=true;break;}
            }
            if(accepted)break;
        }
        if(!accepted){error="Plugin rejected the requested input/output layout. Select its supported bus sizes.";return false;}
    }
    if(candidate->getTotalNumInputChannels()!=in||candidate->getTotalNumOutputChannels()!=out){error="Plugin negotiated different channel counts.";return false;}
    candidate->setRateAndBufferSizeDetails(48000.0,maximumBlockSize);candidate->prepareToPlay(48000.0,maximumBlockSize);
    const int reportedLatency=candidate->getLatencySamples();
    if(reportedLatency<0||reportedLatency>480000){candidate->releaseResources();error="Plugin latency is outside the supported range.";return false;}
    if(plugin)plugin->releaseResources();plugin=std::move(candidate);inputs=in;outputs=out;capacity=maximumBlockSize;latency=reportedLatency;
    scratch.setSize(std::max(in,out),capacity);block.setDataToReferTo(scratch.getArrayOfWritePointers(),scratch.getNumChannels(),capacity);midi.ensureSize(65536);fault=false;inNames.clear();outNames.clear();
    for(int side=0;side<2;++side){auto&names=side==0?inNames:outNames;const bool isInput=side==0;for(int bus=0;bus<plugin->getBusCount(isInput);++bus){auto*b=plugin->getBus(isInput,bus);for(int c=0;c<b->getNumberOfChannels();++c)names.add(b->getName()+" / "+b->getCurrentLayout().getChannelTypeName(b->getCurrentLayout().getTypeOfChannel(c)));}}
    error.clear();return true;
}
bool MimoPluginHost::process(const juce::AudioBuffer<float>& source,juce::AudioBuffer<float>& destination,int samples) noexcept
{
    if(!plugin||samples<0||samples>capacity||source.getNumSamples()<samples||destination.getNumSamples()<samples||destination.getNumChannels()<outputs)return false;
    for(int c=0;c<outputs;++c)destination.clear(c,0,samples);
    if(fault)return false;
    // Changed plugin topology/latency needs control-thread preparation, never a
    // callback-time resize or an unnoticed change in LFE/TR alignment.
    if(plugin->getTotalNumInputChannels()!=inputs||plugin->getTotalNumOutputChannels()!=outputs||plugin->getLatencySamples()!=latency){fault=true;return false;}
    scratch.clear();for(int c=0;c<std::min(inputs,source.getNumChannels());++c)scratch.copyFrom(c,0,source,c,0,samples);
    block.setDataToReferTo(scratch.getArrayOfWritePointers(),scratch.getNumChannels(),samples);
    midi.clear();
    try {plugin->processBlock(block,midi);}catch(...){fault=true;return false;}
    for(int c=0;c<outputs;++c)for(int n=0;n<samples;++n)if(!std::isfinite(block.getSample(c,n))){fault=true;return false;}
    for(int c=0;c<outputs;++c)destination.copyFrom(c,0,block,c,0,samples);
    return true;
}
void MimoPluginHost::reset(){if(plugin)plugin->reset();scratch.clear();midi.clear();fault=false;}
}
