// SPDX-License-Identifier: AGPL-3.0-only
#include "BinauralBrirPreparation.h"
#include "../../../../src/core/Measurements/BinauralLowBandMimo.h"

namespace xtc::spatial
{
BrirSourcePreparationResult prepareBinauralBrirs(BrirSourcePreparationResult source,
                                                const std::function<bool()>& cancel)
{
    auto fail=[](const juce::String& message)
    {
        BrirSourcePreparationResult failure;
        failure.error="BRIR MIMO: "+message;
        return failure;
    };
    if(!source)return source;
    std::vector<acoustic::BinauralMimoChannel> inputs;
    std::vector<size_t> indices;
    for(size_t i=0;i<source.responses.size();++i)
    {
        const auto& r=source.responses[i];
        if(r.direction.lowFrequencyEffects)continue;
        if(cancel&&cancel())return fail("Cancelled.");
        if(r.sampleRate!=48000.0)return fail("48 kHz BRIR required.");
        acoustic::BinauralMimoChannel channel;
        channel.id=r.direction.id.toStdString();
        channel.ears=r.ears;
        for(size_t ear=0;ear<2;++ear)
        {
            // Capture indices become invalid after trim, alignment or bass replacement.
            const auto direct=detectBrirDirectArrival(r.ears[ear],12,cancel);
            if(!direct)return fail(r.direction.id+(ear==0?" L: ":" R: ")+direct.error);
            channel.directSamples[ear]=direct.peakSample;
        }
        indices.push_back(i);
        inputs.push_back(std::move(channel));
    }
    if(inputs.size()<2||inputs.size()>16)
        return fail(juce::String::fromUTF8("LFE를 제외하고 2~16방향의 양귀 응답을 선택하세요."));
    auto result=acoustic::designBinauralLowBandMimo(inputs,48000.0,{},cancel);
    if(result.cancelled||(cancel&&cancel()))return fail("Cancelled.");
    if(!result)return fail(juce::String(result.error));
    for(size_t i=0;i<indices.size();++i)
    {
        auto& ears=result.responses[i].ears;
        if(ears[0].size()!=ears[1].size()||ears[0].size()>262144)
            return fail("Corrected BRIR exceeds playback support. Select a shorter measured prefix.");
        source.responses[indices[i]].ears=std::move(ears);
    }
    source.report+=juce::String(result.report)+"\n";
    return source;
}
}
