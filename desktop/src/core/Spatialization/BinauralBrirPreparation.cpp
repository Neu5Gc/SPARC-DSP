// SPDX-License-Identifier: AGPL-3.0-only
#include "BinauralBrirPreparation.h"
#include <utility>

namespace xtc::spatial
{
BrirSourcePreparationResult prepareBinauralBrirs(BrirSourcePreparationResult source,
                                                const std::function<bool()>& cancel)
{
    return prepareBinauralBrirs(std::move(source),cancel,nullptr);
}

BrirSourcePreparationResult prepareBinauralBrirs(BrirSourcePreparationResult source,
                                                const std::function<bool()>& cancel,
                                                BinauralPreparationStatus* status)
{
    using Outcome = acoustic::BinauralMimoOutcome;
    if(status)*status={};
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
    if(status)
    {
        status->overall=result.outcome;
        status->directions.assign(source.responses.size(),Outcome::excluded);
        for(size_t i=0;i<indices.size();++i)status->directions[indices[i]]=result.fits[i].outcome;
    }
    juce::StringArray skipped;
    for(size_t i=0;i<indices.size();++i)
        if(result.fits[i].outcome==Outcome::nothingToFit)
            skipped.add(source.responses[indices[i]].direction.id);
    juce::String summary;
    if(result.outcome==Outcome::nothingToFit)
        summary=juce::String::fromUTF8("보정할 잔향이 없어 입력 응답을 유지했습니다. 더 긴 측정 응답을 선택하세요.");
    else if(result.outcome==Outcome::lateEnergyFallback)
        summary=juce::String::fromUTF8("보정 후 저역 잔향이 늘어 입력 응답을 유지했습니다. 측정 구간을 확인하세요.");
    else if(result.outcome==Outcome::identity)
        summary=juce::String::fromUTF8("저역 보정을 적용하지 않았습니다. 측정 응답을 확인하세요.");
    else
        summary=juce::String::fromUTF8("양귀 저역 MIMO 보정 완료 · 공간 구성에서 적용하세요.");
    if(!skipped.isEmpty())
        summary+=juce::String::fromUTF8(" · 보정할 잔향이 없는 방향 ") + skipped.joinIntoString(", ");
    source.report+=juce::String(result.report)+"\n"+summary+"\n";
    return source;
}

juce::String binauralPreparationSummary(const BrirSourcePreparationResult& source)
{
    return source.report.trimEnd().fromLastOccurrenceOf("\n",false,false);
}
}
