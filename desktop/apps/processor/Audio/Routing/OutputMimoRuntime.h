#pragma once
#include "JuceIncludes.h"
#include "Routing/LowbandMimoCorrection.h"
#include "Routing/RoutingModel.h"

namespace xtc
{
// Prepared off the callback. Physical bindings are explicit; matrix output rows
// replace, rather than cascade with, dormant mono calibration on those rows.
struct OutputMimoRuntime final
{
    LowbandMimoCorrection processor;
    std::shared_ptr<const LowbandMimoArtifact> artifact;
    std::vector<int> inputs, outputs;
    std::vector<OutputChannelConfig> bindings;
    juce::AudioBuffer<float> input, output, otherDelay;
    int delayPosition=0, warmup=0, maximumBlock=0;
    bool fault=false;

    static std::unique_ptr<OutputMimoRuntime> prepare(std::shared_ptr<const LowbandMimoArtifact>,
        const std::vector<OutputChannelConfig>&,int maximumBlock,juce::String&);
    bool matches(const std::vector<OutputChannelConfig>&) const noexcept;
    bool owns(int physicalOutput) const noexcept;
    void reset() noexcept;
    int alignmentSamples() const noexcept{return processor.alignmentSamples();}
};
}
