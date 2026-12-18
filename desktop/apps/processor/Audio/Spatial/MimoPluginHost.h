#pragma once
#include "JuceIncludes.h"

namespace xtc::spatial
{
/** Owns a configured plugin. Loading/bus negotiation/state belong on the control
    thread; process only reuses prepared storage. Never reconfigure a live host. */
class MimoPluginHost final
{
public:
    ~MimoPluginHost();
    bool prepare(std::unique_ptr<juce::AudioPluginInstance>, int inputs, int outputs,
                 int maximumBlockSize, const juce::MemoryBlock& state, juce::String& error);
    bool process(const juce::AudioBuffer<float>& source, juce::AudioBuffer<float>& destination, int samples) noexcept;
    void reset();
    int inputCount() const noexcept {return inputs;}
    int outputCount() const noexcept {return outputs;}
    int latencySamples() const noexcept {return latency;}
    juce::AudioPluginInstance* instance() const noexcept {return plugin.get();}
    const juce::StringArray& inputNames() const noexcept {return inNames;}
    const juce::StringArray& outputNames() const noexcept {return outNames;}
    bool hasFault() const noexcept {return fault;}
private:
    std::unique_ptr<juce::AudioPluginInstance> plugin;
    juce::AudioBuffer<float> scratch, block;
    juce::MidiBuffer midi;
    juce::StringArray inNames,outNames;
    int inputs=0,outputs=0,capacity=0,latency=0;
    bool fault=false;
};
}
