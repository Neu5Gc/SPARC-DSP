#include "OutputMimoRuntime.h"
#include <algorithm>

namespace xtc
{
std::unique_ptr<OutputMimoRuntime> OutputMimoRuntime::prepare(std::shared_ptr<const LowbandMimoArtifact> artifact,
    const std::vector<OutputChannelConfig>& channels,int maximumBlock,juce::String& error)
{
    if(!artifact||channels.empty()||channels.size()>32||maximumBlock<=0||maximumBlock>8192)
    {error="Matrix correction needs a prepared 48 kHz output with at most 32 channels.";return {};}
    auto result=std::make_unique<OutputMimoRuntime>();result->artifact=artifact;result->bindings=channels;
    const auto bind=[&](const auto& ids,auto& indices)
    {
        for(const auto& id:ids)
        {
            int found=-1;
            for(int i=0;i<(int)channels.size();++i)if(channels[(size_t)i].speakerPosition.toStdString()==id
                &&(channels[(size_t)i].role==OutputRole::speaker||channels[(size_t)i].role==OutputRole::lfe))
            {if(found>=0)return false;found=i;}
            if(found<0||std::find(indices.begin(),indices.end(),found)!=indices.end())return false;
            indices.push_back(found);
        }
        return true;
    };
    if(!bind(artifact->inputIds,result->inputs)||!bind(artifact->outputIds,result->outputs))
    {error="Matrix input/output IDs must each match one active speaker or SUB output.";return {};}
    for(int input:result->inputs)if(!result->owns(input))
    {error="Each matrix input must have its primary output inside the replaced rows.";return {};}
    LowbandMimoCorrection::Binding binding;binding.inputIds=artifact->inputIds;binding.outputIds=artifact->outputIds;
    std::string why;
    if(!result->processor.prepare(artifact,48000,maximumBlock,binding,why)){error=why;return {};}
    result->maximumBlock=maximumBlock;
    result->input.setSize((int)result->inputs.size(),maximumBlock);
    result->output.setSize((int)result->outputs.size(),maximumBlock);
    result->otherDelay.setSize((int)channels.size(),std::max(1,result->alignmentSamples()));
    result->reset();error.clear();return result;
}
bool OutputMimoRuntime::owns(int physicalOutput) const noexcept
{return std::find(outputs.begin(),outputs.end(),physicalOutput)!=outputs.end();}
bool OutputMimoRuntime::matches(const std::vector<OutputChannelConfig>& channels) const noexcept
{
    if(channels.size()!=bindings.size())return false;
    for(int i:outputs)
        if(channels[(size_t)i].role!=bindings[(size_t)i].role||channels[(size_t)i].speakerPosition!=bindings[(size_t)i].speakerPosition)return false;
    return true;
}
void OutputMimoRuntime::reset() noexcept
{processor.reset();input.clear();output.clear();otherDelay.clear();delayPosition=0;warmup=processor.warmupSamples();fault=false;}
}
