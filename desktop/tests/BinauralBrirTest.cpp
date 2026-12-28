// SPDX-License-Identifier: AGPL-3.0-only
#include "Spatialization/SourceOrirMimoPolicy.h"
#include "Audio/Spatial/PreparedBrirSourceCache.h"
#include "Brir/BrirItdAlignment.h"
#include <stdexcept>

void checkBinauralBrir()
{
    using namespace xtc::spatial;
    auto check=[](bool ok,const juce::String& message)
    {
        if(!ok)throw std::runtime_error(message.toStdString());
    };
    std::array<std::vector<float>,4> channels;
    for(auto& channel:channels)
    {
        channel.resize(128);
        channel[40]=1.f;
        channel[127]=.75f;
    }
    const auto edge=xtc::analyseBrirItd(channels,48000,{131,4});
    check(edge.valid&&edge.leftDirectPeakWindowed&&edge.fllPeakSample==127,"Last direct sample excluded");
    const auto outside=xtc::analyseBrirItd(channels,48000,{132,4});
    check(outside.valid&&!outside.leftDirectPeakWindowed&&!outside.rightDirectPeakWindowed
          &&outside.fllPeakSample==40&&outside.frrPeakSample==40&&outside.warning.isNotEmpty(),
          "Disjoint direct window selected the last sample");

    SpatialConfiguration c,restored;
    c.rawBrirPlayback=true;
    c.destination=RenderDestination::headphones;
    c.sharedModel=false;
    c.brirPreparation.alignDirectSound=false;
    juce::String error,report;
    const auto original=serialise(c);
    const auto key=brirSourceRecipe(c);
    check(deserialise(original,restored,error)&&!restored.brirPreparation.binauralMimo,"Legacy default: "+error);
    c.brirPreparation.binauralMimo=true;
    check(deserialise(serialise(c),restored,error)&&restored.brirPreparation.binauralMimo,"Round trip: "+error);
    check(key!=brirSourceRecipe(restored),"Stale source cache");
    auto bad=serialise(c);
    bad["brirPreparation"].getDynamicObject()->setProperty("binauralMimo","yes");
    check(!deserialise(bad,restored,error),"Malformed flag accepted");

    std::vector<StereoBrir> input(3);
    for(size_t i=0;i<3;++i)
    {
        auto& r=input[i];
        r.direction.id=i==0?"FL":i==1?"LFE":"FR";
        r.direction.lowFrequencyEffects=i==1;
        for(size_t ear=0;ear<2;++ear)
        {
            auto& v=r.ears[ear];
            v.resize(12000);
            const size_t direct=500+((i==0)==(ear==0)?0:14);
            v[direct]=1.f;
            for(size_t k=direct+512;k<v.size();++k)
                v[k]=float(.08*std::sin((k-direct)*.011+i*.6)*std::exp(-double(k-direct)/7200.0));
        }
    }
    auto result=prepareProcessedBrirSource(input,c,{},report);
    check(bool(result),"BRIR processing: "+result.error);
    check(result.responses.size()==3&&result.responses[1].ears==input[1].ears,"LFE changed");
    check(result.delaySamples==0&&result.report.contains("Direct binaural 2 x 2"),"Missing design or delay");
    for(size_t i:{0u,2u})for(size_t ear:{0u,1u})
    {
        const auto& a=input[i].ears[ear];
        const auto& b=result.responses[i].ears[ear];
        check(b.size()>=a.size()&&std::equal(a.begin(),a.begin()+693,b.begin()),"Early signal changed");
        check(!std::equal(a.begin()+693,a.end(),b.begin()+693),"No correction");
    }
    check(!prepareProcessedBrirSource(input,c,{},report,[]{return true;}),"Cancellation ignored");
    c.correctionMode=3;
    check(!prepareProcessedBrirSource(input,c,{},report),"ORIR and binaural correction stacked");
    c.correctionMode=0;
    check(!prepareProcessedBrirSource({input[0]},c,{},report),"Single speaker accepted");
    c.brirPreparation.binauralMimo=false;
    auto dry=prepareProcessedBrirSource(input,c,{},report);
    check(bool(dry)&&dry.responses[0].ears==input[0].ears,"Bypass differs");
}
