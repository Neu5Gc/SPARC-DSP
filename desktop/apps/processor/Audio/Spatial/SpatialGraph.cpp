#include "SpatialGraph.h"
#include "MeasuredYawGraph.h"
#include "Xtc/Processing/FdrpCentreDesign.h"
#include "PreparedBrirSourceCache.h"
#include "Spatialization/SourceOmniCorrection.h"
#include "Spatialization/HeadTurnPlayback.h"
#include "Spatialization/SourceOrirMimoPolicy.h"
#include "Spatialization/SpatialModePolicy.h"
#include "Spatialization/SpatialPreparationAnalysis.h"
#include "Spatialization/SpatialBrir.h"
#include "Spatialization/BandDistributedXtc.h"
#include "Spatialization/SpatialSharedHrtf.h"
#include "Spatialization/SpatialGain.h"
#include "Spatialization/ResponseDefaults.h"
#include "Xtc/SharedDummyHead/SharedDummyHeadSofaSource.h"
#include <limits>
#include <map>
#include <set>
#include <span>

namespace xtc::spatial
{
namespace
{
SpatialDirection direction(const SpeakerDirection& p,double distance)
{return {juce::String(p.id),p.azimuthDegrees,p.elevationDegrees,distance,p.isLfe};}
const BrirAssignment* assignment(const std::vector<BrirAssignment>& list,const std::string& id)
{for(const auto& a:list)if(a.channelId==id)return &a;return nullptr;}
HeadphoneRoomSettings sourceRoomSettings(const SpatialConfiguration& request)
{
    auto room=request.headphoneRoom;
    if(request.field.enabled||request.destination!=RenderDestination::headphones)room.mode=0;
    return room;
}
SpatialLayout sourceResponseLayout(const SpatialConfiguration& request,const HeadphoneRoomSettings& room)
{
    auto needed=listeningLayoutFor(request);
    const bool sourceMimo=request.correctionMode==3||request.correctionMode==4;
    if(request.field.enabled||sourceMimo)
    {
        needed.channels.clear();const auto catalogue=channelCatalogue();
        for(const auto& entry:request.virtualBrirs)
        {
            const auto index=findChannel(catalogue,entry.channelId);
            if(index>=0&&!catalogue.channels[(size_t)index].isLfe&&entry.stereoFile.isNotEmpty())
                needed.channels.push_back(catalogue.channels[(size_t)index]);
        }
    }
    if(room.mode==1&&!sourceMimo)needed=makeLayout(LayoutKind::stereo);
    else if(room.mode==2)for(const auto& point:makeLayout(LayoutKind::stereo).channels)
        if(findChannel(needed,point.id)<0)needed.channels.push_back(point);
    return measuredResponseLayout(std::move(needed),request.virtualBrirs);
}
juce::String loadRawSourceResponses(const SpatialConfiguration& request,const SpatialLayout& needed,
    juce::AudioFormatManager& formats,size_t& importedTapBytes,std::vector<StereoBrir>& rawResponses,
    juce::String& report,const std::function<bool()>& cancelled)
{
    for(const auto& channel:needed.channels)
    {
        if(cancelled&&cancelled())return "Spatial design superseded.";
        if(channel.isLfe)continue; // Physical SUB/TR retain their independent Mix feeds.
        const auto* entry=assignment(request.virtualBrirs,channel.id);
        if(!entry)return "Missing BRIR: "+juce::String(channel.id);
        auto raw=loadStereoBrir(direction(channel,channel.distanceMetres),juce::File(entry->stereoFile),formats,entry->leftChannel,entry->rightChannel,
            request.brirPlaybackTaps,cancelled,entry->stereoSha256);
        if(!raw)return raw.error;
        if(request.correctionMode!=0)
        {
            juce::String error;
            if(entry->omniFile.isEmpty())return "Attach a matching ORIR response for source correction: "+juce::String(channel.id);
            if(!loadOmnidirectionalImpulse(raw.response,juce::File(entry->omniFile),formats,error,entry->omniChannel))return error;
        }
        if(raw.sourceSamples>(juce::int64)raw.response.ears[0].size())
            report+=juce::String(channel.id)+": tail truncated from "+juce::String(raw.sourceSamples)
                +" to "+juce::String((int)raw.response.ears[0].size())+" samples.\n";
        importedTapBytes+=(2*raw.response.ears[0].size()+raw.response.omnidirectionalImpulse.size())*sizeof(float);
        if(importedTapBytes>64u*1024u*1024u)return "Raw BRIR coefficient memory exceeds 64 MiB.";
        rawResponses.push_back(std::move(raw.response));
    }
    return {};
}
std::vector<MimoConvolver::Path> flatten(const std::map<std::pair<int,int>,std::vector<float>>& matrix)
{std::vector<MimoConvolver::Path> result;for(const auto&[key,taps]:matrix)result.push_back({key.second,key.first,taps});return result;}
void add(std::map<std::pair<int,int>,std::vector<float>>& m,int out,int in,const std::vector<float>& fir,double gain)
{if(gain==0)return;auto& v=m[{out,in}];v.resize(std::max(v.size(),fir.size()),0);for(size_t n=0;n<fir.size();++n)v[n]+=(float)(gain*fir[n]);}
std::vector<float> delta(int delay,float gain=1){std::vector<float> v((size_t)std::max(0,delay)+1);v.back()=gain;return v;}
bool directSpeakerMode(const SpatialConfiguration& config)
{return !config.rawBrirPlayback&&config.destination==RenderDestination::speakers&&!config.speakerXtcEnabled;}
bool effectiveHeadphoneEq(const SpatialConfiguration& c)
{return c.rawHeadphoneEqEnabled&&((!c.field.enabled&&c.rendererMode==RendererMode::legacy)||c.destination==RenderDestination::headphones);}
bool admitFrontalPostEq(const SpatialGraphDesign& graph,juce::String& error)
{
    const auto& c=graph.configuration;auto eq=c.postEq;
    if(!eq.headphone.frontalReferenceEnabled||!eq.headphone.enabled)return true;
    if(graph.sceneGraph)eq.enabled=c.rawHeadphoneEqEnabled&&c.destination==RenderDestination::headphones
        &&(!c.spatialBypassed||std::any_of(graph.outputBindings.begin(),graph.outputBindings.end(),[](const auto& o){return o.role==OutputRole::headphone;}));
    else if(c.rawBrirPlayback)eq.enabled=effectiveHeadphoneEq(c);
    else if(c.destination!=RenderDestination::headphones)eq.enabled=false;
    const bool hasFilters=std::any_of(graph.postEqFilters.begin(),graph.postEqFilters.end(),[](const auto& bank){return !bank.empty();});
    if(!eq.enabled&&c.destination==RenderDestination::headphones&&hasFilters)
    {error="Disabled personal frontal correction contains prepared filters. Regenerate the playback plan.";return false;}
    if(!eq.enabled)return true;
    // Do not trust a copied flag: this must be the actual named PCM identity graph.
    bool dry=graph.sceneGraph&&c.spatialBypassed&&c.inputCount==2&&graph.binaural.empty()&&!graph.trackedField&&!graph.trackedStereo
        &&!graph.physicalXtc&&graph.physicalXtcHash.isEmpty()&&graph.referenceDelaySamples==0;
    const auto expected=spatialBypassSources(c);
    dry=dry&&graph.sceneSources==expected&&graph.upmix.size()==expected.size()
        &&graph.sceneBasis.channels.size()==expected.size()&&graph.matrixInputs==c.inputCount;
    if(dry)for(size_t i=0;i<expected.size();++i)
    {const auto& p=graph.upmix[i];dry=dry&&p.input==(int)i&&p.output==(int)i&&p.taps==std::vector<float>{1}&&graph.sceneBasis.channels[i].id==expected[i].id.toStdString();}
    size_t routes=0;
    if(dry)for(size_t out=0;out<graph.outputBindings.size();++out)
    {
        const auto id=spatialBypassOutputIdentity(graph.outputBindings[out]);
        const int in=id.isEmpty()?-1:findChannel(graph.sceneBasis,id.toStdString());
        if(in<0)continue;++routes;
        dry=dry&&std::any_of(graph.outputs.begin(),graph.outputs.end(),[&](const auto& p){return p.input==in&&p.output==(int)out&&p.taps==std::vector<float>{1};});
    }
    dry=dry&&routes==graph.outputs.size();
    return validatePostEqSourceContext(eq,dry?PostEqSourceContext::dryStereoHeadphones:PostEqSourceContext::unknown,error);
}
bool samePostEqSettings(const SpatialConfiguration& a,const SpatialConfiguration& b)
{
    return a.rawHeadphoneEqEnabled==b.rawHeadphoneEqEnabled
        && juce::JSON::toString(serialisePostEq(a.postEq))==juce::JSON::toString(serialisePostEq(b.postEq));
}
juce::String headphoneGainStatus(const SpatialGraphDesign& graph)
{
    const auto& c=graph.configuration;
    if(c.fixedRmsGain)return "\nFixed RMS: combined Renderer / physical XTC / Room-output calibration is prepared by the audio engine. No separate Renderer trim.\n";
    return "\nHeadphone EQ: "+juce::String(effectiveHeadphoneEq(c)?"ON":"OFF")+".\n"
        +"Renderer Auto Gain: "+juce::String(c.spatialAutoGain?"ON":"OFF")
        +" | estimate "+juce::String(graph.recommendedGainDb,1)+" dB | manual trim "+juce::String(c.spatialGainTrimDb,1)
        +" dB | applied "+juce::String(graph.appliedGainDb,1)+" dB.\n";
}
bool attachPostEq(SpatialGraphDesign& graph,const std::function<bool()>& cancelled)
{
    auto settings=graph.configuration.postEq;
    if(graph.configuration.rawBrirPlayback)settings.enabled=effectiveHeadphoneEq(graph.configuration);
    auto eq=designSpatialPostEq(settings,graph.configuration.rawBrirPlayback||graph.configuration.destination==RenderDestination::headphones,cancelled);
    if(!eq){graph.error=eq.error;return false;}
    graph.postEqFilters=std::move(eq.filters);
    const int start=graph.report.indexOf("\nPost EQ:\n");
    if(start>=0)graph.report=graph.report.substring(0,start);
    graph.report+="\nPost EQ:\n"+eq.report;
    if(graph.brirReview)
    {
        auto review=std::make_shared<SpatialBrirExportData>(*graph.brirReview);
        review->configuration=graph.configuration;review->postEqFilters=graph.postEqFilters;review->report=graph.report;
        graph.brirReview=std::move(review);
    }
    return true;
}

}
juce::String preflightSourceOrirMimoAdmission(const SpatialConfiguration& request,const std::function<bool()>& cancelled)
{
    if(request.correctionMode!=4)return "Source MIMO admission requires a reviewed complete matrix.";
    if(const auto error=sourceOrirMimoUnavailable(request);error.isNotEmpty())return error;
    if(!validBrirPlaybackTaps(request.brirPlaybackTaps)||!validFilterLatencySettings(request.filterLatency))
        return "Invalid source import length or recording-prefix policy.";
    const auto effectiveIdentity=effectiveBrirSourceIdentity(request,cancelled);
    if(effectiveIdentity.isEmpty())return "Cannot verify effective source inputs.";
    juce::String error;const auto sourceKey=brirSourceKey(request,cancelled,error);
    if(error.isNotEmpty())return error;
    std::shared_ptr<const LowbandMimoArtifact> artifact;
    if(const auto failure=loadSourceOrirMimoArtifact(request,artifact,cancelled);failure.isNotEmpty())return failure;
    juce::AudioFormatManager formats;formats.registerBasicFormats();
    size_t importedTapBytes=0;std::vector<StereoBrir> raw;juce::String report;
    const auto needed=sourceResponseLayout(request,sourceRoomSettings(request));
    if(const auto failure=loadRawSourceResponses(request,needed,formats,importedTapBytes,raw,report,cancelled);failure.isNotEmpty())return failure;
    std::vector<float> target;
    if(request.brirPreparation.bassEnabled)
        if(!loadBassResponseTarget(request.brirPreparation.bassTargetFile,request.brirPreparation.bassTargetChannel,
            target,report,error,cancelled))return error;
    auto timing=prepareFilterLatency(raw,target,request.filterLatency,cancelled);
    if(!timing)return timing.error;
    if(!applyBrirSourceOmniPrefix(timing.responses,timing.appliedBrirTrimSamples,error,cancelled))return error;
    auto effective=prepareEffectiveBrirSource(timing.responses,request,timing.target,report,cancelled);
    if(!effective)return effective.error;
    const auto admission=admitSourceOrirMimo(effective.responses,*artifact,cancelled);
    if(!admission)return admission.error;
    const auto after=brirSourceKey(request,cancelled,error);
    if(error.isNotEmpty())return error;
    if(after!=sourceKey||effectiveBrirSourceIdentity(request,cancelled)!=effectiveIdentity)
        return "Source responses or preparation changed during admission; apply again.";
    return {};
}
bool migrateRawOutputRouting(SpatialGraphDesign& design)
{
    if(design.configuration.explicitOutputRouting)return true;
    if(!design.configuration.rawBrirPlayback||(design.outputs.size()!=2&&design.outputs.size()!=4))return false;
    std::array<int,2> ears{{-1,-1}};
    if(design.outputs.size()==2)
    {
        for(const auto& path:design.outputs)
        {if(path.input<0||path.input>1||ears[(size_t)path.input]>=0)return false;ears[(size_t)path.input]=path.output;}
    }
    else
    {
        // Older paired-room archives already contain H*C's four cross paths.
        // Rebind their OUTPUT ears; neither input index identifies that ear.
        const bool phones=std::any_of(design.outputBindings.begin(),design.outputBindings.end(),
            [](const auto& b){return b.role==OutputRole::headphone;});
        for(int o=0;o<(int)design.outputBindings.size();++o)
        {
            const auto& b=design.outputBindings[(size_t)o];int ear=-1;
            if(phones&&b.role==OutputRole::headphone)
            {const auto mask=outputSourceInputMask(b.source);ear=mask==1?0:mask==2?1:-1;}
            else if(!phones&&b.role==OutputRole::speaker)ear=b.speakerPosition=="FL"?0:b.speakerPosition=="FR"?1:-1;
            if(ear>=0){if(ears[(size_t)ear]>=0)return false;ears[(size_t)ear]=o;}
        }
    }
    if(ears[0]<0||ears[1]<0||ears[0]==ears[1]||ears[0]>=design.physicalOutputs||ears[1]>=design.physicalOutputs)return false;
    for(const auto& path:design.outputs)
        if(path.input<0||path.input>1||(path.output!=ears[0]&&path.output!=ears[1]))return false;
    auto& config=design.configuration;
    config.spatialToVirtual.clear();config.virtualToHardware.clear();
    for(int lane=0;lane<18;++lane)config.spatialToVirtual.push_back({lane,lane,1});
    for(int ear=0;ear<2;++ear)config.virtualToHardware.push_back({ear,ears[(size_t)ear],1});
    for(int output=0;output<(int)design.outputBindings.size();++output)
    {
        if(output==ears[0]||output==ears[1])continue;
        const auto& binding=design.outputBindings[(size_t)output];
        if(binding.role!=OutputRole::lfe&&binding.role!=OutputRole::tr)continue;
        const auto mask=outputSourceInputMask(binding.source);
        for(int input=0;input<maximumProcessorInputChannels;++input)
            if(mask&(1u<<input))config.virtualToHardware.push_back({input+2,output,1});
    }
    for(auto& path:design.outputs)path.output=path.output==ears[0]?0:1;
    config.explicitOutputRouting=true;
    design.report+="\nExact ear filters and SUB/TR feeds retained in C/D output matrices.\n";
    return true;
}
// Worker only. Every pose uses the existing fixed renderer, including its
// virtual FL/FR XTC design when selected. Only the neutral source cache can
// be reused. A failed or superseded pose invalidates the entire new plan.
static SpatialGraphDesign designMeasuredYaw(const SpatialConfiguration& request,const RoutingState& routing,
    const std::function<bool()>& cancelled,std::shared_ptr<const PreparedBrirSourceCache> sourceCache)
{
    const auto fail=[&](const juce::String& message)
    {SpatialGraphDesign rejected;rejected.configuration=request;rejected.error=message;return rejected;};
    SpatialConfiguration checked;juce::String error;
    if(!deserialise(serialise(request),checked,error))return fail(error);
    if(usesModelledBrir(request)||request.stereoXtcTracking||request.learnedHrtfEnabled)
        return fail(juce::String::fromUTF8("각도별 실측을 사용하려면 모델 기반 회전과 가상 XTC의 자세 추적을 끄세요. 실측 각도로 추적합니다."));
    if(!request.fixedRmsGain||request.sharedModel||!request.customOutputRoutes.empty())
        return fail("Measured yaw requires measured responses, fixed RMS and a dedicated HPL/HPR pair.");
    auto fixed=request;fixed.brirPreparation=effectiveBrirPreparation(request);fixed.measuredYawPoses.clear();
    auto result=designUnifiedSceneGraph(fixed,routing,cancelled,{},std::move(sourceCache));
    if(!result)return result;
    if(!measuredYawEndpoints(result,result.trackedEars))
        return fail("Measured yaw requires one headphone pair without a mono correction stage.");
    auto design=std::make_shared<MeasuredYawDesign>();
    auto& bank=design->bank;
    bank.sourceStates=result.virtualChannels;
    bank.listenerStates=(int)request.measuredYawPoses.size();
    bank.responses.resize((size_t)(bank.sourceStates*bank.listenerStates));
    std::vector<int> delays;
    HeadTurnLength length{0,bank.listenerStates};
    for(const auto& channel:result.sceneBasis.channels)length.directions+=!channel.isLfe;
    // All takes share one length: the longest allowed one whose complete bank fits.
    int cut=std::numeric_limits<int>::max();
    const auto shorten=[&]() -> juce::String
    {
        for(;;)
        {
            for(size_t i=0;i<bank.responses.size();++i)for(size_t ear=0;ear<2;++ear)
            {
                auto& ir=bank.responses[i].ears[ear];
                if((int)ir.size()<=cut)continue;
                // Inspect the complete path before every cut, including after
                // latency padding. Noise before the arrival is not a usable ear.
                // Without a trusted onset, conservatively protect the main peak.
                const auto arrival=detectBrirDirectArrival(ir,12,cancelled);
                if(cancelled&&cancelled())return "Measured scene superseded.";
                const int peak=arrival?arrival.peakSample:arrival.globalPeakSample;
                if(peak<0||peak>=cut)
                    return juce::String(result.sceneBasis.channels[i/(size_t)bank.listenerStates].id)
                        +(ear==0?" L ":" R ")+juce::String(design->yawDegrees[i%(size_t)bank.listenerStates],1)
                        +juce::String::fromUTF8("° 측정에서 메모리 한도로 재생 길이를 ")+HeadTurnLength::milliseconds(cut)
                        +juce::String::fromUTF8("로 줄이면 직접음이 잘립니다. 자세나 방향 수를 줄이세요.");
                ir=std::vector<float>(ir.begin(),ir.begin()+cut);
            }
            const auto size=headTurnBank(bank);
            if(headTurnFits(size))return {};
            cut=shorterHeadTurnTaps(size.longest);
            if(cut==0)return length.text();
        }
    };
    for(size_t index=0;index<request.measuredYawPoses.size();++index)
    {
        if(cancelled&&cancelled())return fail("Measured scene superseded.");
        const auto& pose=request.measuredYawPoses[index];
        design->yawDegrees.push_back(pose.yawDegrees);
        const bool centre=pose.targetYawDegrees==0;
        SpatialGraphDesign alternate;
        if(centre)design->neutral=(int)index;
        else
        {
            fixed.virtualBrirs=pose.assignments;
            alternate=designUnifiedSceneGraph(fixed,routing,cancelled,{},{});
            if(!alternate)return fail(juce::String(pose.yawDegrees,1)+" deg: "+alternate.error);
        }
        const auto& cell=centre?result:alternate;
        std::array<int,2> pair;
        if(!measuredYawEndpoints(cell,pair)||pair!=result.trackedEars||cell.sceneSources!=result.sceneSources
            ||cell.sceneBasis.channels.size()!=(size_t)bank.sourceStates)
            return fail("Incompatible measured yaw routing or scene input ports.");
        if(cell.referenceDelaySamples<0||cell.referenceDelaySamples>130304)
            return fail("Measured angle exceeds renderer latency capacity.");
        delays.push_back(cell.referenceDelaySamples);
        if(cell.virtualXtcTrim!=result.virtualXtcTrim
            ||cell.appliedBrirTrimSamples!=result.appliedBrirTrimSamples||cell.appliedTargetTrimSamples!=result.appliedTargetTrimSamples)
            return fail(juce::String(pose.yawDegrees,1)+juce::String::fromUTF8("° 측정의 트림이 다릅니다. 모든 자세에 트림 끔 또는 같은 수동 트림을 사용하세요."));
        for(const auto& p:cell.outputs)
        {
            const int ear=p.output==pair[0]?0:p.output==pair[1]?1:-1;
            if(ear<0||p.input<0||p.input>=bank.sourceStates||p.taps.empty())
                return fail("Measured yaw currently supports HPL/HPR only. Remove SUB, tactile or additional outputs.");
            auto& ir=bank.responses[(size_t)(p.input*bank.listenerStates)+index].ears[(size_t)ear];
            if(!ir.empty())return fail("Duplicate path in the measured yaw bank.");
            ir=p.taps;
            if(!cell.sceneBasis.channels[(size_t)p.input].isLfe)length.original=std::max(length.original,(int)ir.size());
        }
        for(size_t src=0;src<cell.sceneBasis.channels.size();++src)
        {
            const auto& a=result.sceneBasis.channels[src];const auto& b=cell.sceneBasis.channels[src];
            if(a.id!=b.id||a.isLfe!=b.isLfe||std::abs(a.azimuthDegrees-b.azimuthDegrees)>.001
               ||std::abs(a.elevationDegrees-b.elevationDegrees)>.001||std::abs(a.distanceMetres-b.distanceMetres)>.001)
                return fail("Inconsistent room coordinates across measured angles.");
            for(auto& ir:bank.responses[src*request.measuredYawPoses.size()+index].ears)
                if(ir.empty())
                {
                    if(!b.isLfe)return fail("Missing directional ear response in measured yaw bank.");
                    ir.push_back(0.f);
                }
        }
        if(const auto why=shorten();why.isNotEmpty())return fail(why);
    }
    // Align *reported design latency*, never individual ear peaks. Add the
    // same causal prefix to all paths for a given pose, preserving ITD.
    const int common=*std::max_element(delays.begin(),delays.end());
    for(size_t i=0;i<delays.size();++i)
    {
        const size_t pad=(size_t)(common-delays[i]);
        if(!pad)continue;
        for(int src=0;src<bank.sourceStates;++src)
            for(auto& ir:bank.responses[(size_t)src*delays.size()+i].ears)
            {
                if(ir.size()==1&&ir.front()==0.f)continue;
                if(ir.size()+pad>RetargetableBrirConvolver::maximumTaps)
                    return fail("Aligned yaw bank exceeds storage or impulse length limits.");
                std::vector<float> aligned(ir.size()+pad,0.f);
                std::copy(ir.begin(),ir.end(),aligned.begin()+pad);ir.swap(aligned);
            }
        if(const auto why=shorten();why.isNotEmpty())return fail(why);
    }
    for(size_t i=0;i<bank.responses.size();++i)
        if(!result.sceneBasis.channels[i/delays.size()].isLfe)
            for(const auto& ear:bank.responses[i].ears)length.played=std::max(length.played,(int)ear.size());
    if(length.played<length.original&&result.roomImpulsePreview)
    {
        auto preview=std::make_shared<SpatialImpulsePreview>(*result.roomImpulsePreview);
        preview->scope+=juce::String::fromUTF8(" 재생은 앞 ")+HeadTurnLength::milliseconds(length.played)+juce::String::fromUTF8("까지입니다.");
        result.roomImpulsePreview=std::move(preview);
    }
    for(auto& p:result.outputs)
    {
        const size_t ear=p.output==result.trackedEars[0]?0:1;
        p.taps=bank.responses[(size_t)(p.input*bank.listenerStates+design->neutral)].ears[ear];
    }
    result.report+="\nMeasured yaw common delay: "+juce::String(common)+" samples. Per-pose leading zeros:";
    for(const int delay:delays)result.report+=" "+juce::String(common-delay);
    result.report+="\n";
    result.referenceDelaySamples=common;
    result.configuration.measuredYawPoses=request.measuredYawPoses;
    result.configuration.brirPreparation=request.brirPreparation;
    result.measuredYaw=std::move(design);
    if(!measuredYawMatches(result))return fail("Measured yaw neutral transfer mismatch.");
    result.report=juce::String::fromUTF8("실측 회전 추적 · ")+juce::String(bank.listenerStates)
        +juce::String::fromUTF8("개 자세 중 가까운 각도로 전환합니다. 분석과 기준 레벨은 정면 기준입니다.\n")+length.text()+"\n"+result.report;
    return result;
}

SpatialGraphDesign designSpatialGraph(const SpatialConfiguration& request,const RoutingState& routing,const std::function<bool()>& cancelled,bool recordingLatencyOnly,std::shared_ptr<const RmsFirBank> physicalXtc,std::shared_ptr<const PreparedBrirSourceCache> sourceCache)
{
    if(!recordingLatencyOnly&&usesMeasuredYaw(request))
        return designMeasuredYaw(request,routing,cancelled,std::move(sourceCache));
    if(!request.spatialBypassed&&request.rendererMode==RendererMode::legacy&&request.headphoneRoom.mode!=0
       &&request.headphoneRoom.generator.monoCorrection!=generation::MonoCorrectionMode::off)
    {SpatialGraphDesign rejected;rejected.configuration=request;rejected.error="Mono correction requires the fixed Stereo XTC Scene renderer; the legacy room route cannot omit its nonlinear stage.";return rejected;}
    if(request.rendererMode!=RendererMode::legacy&&!recordingLatencyOnly)return designUnifiedSceneGraph(request,routing,cancelled,std::move(physicalXtc),std::move(sourceCache));
    return designSpatialBasis(request,routing,cancelled,recordingLatencyOnly,true,std::move(sourceCache));
}
SpatialGraphDesign designSpatialBasis(const SpatialConfiguration& request,const RoutingState& routing,const std::function<bool()>& cancelled,bool recordingLatencyOnly,bool estimateLegacyGain,std::shared_ptr<const PreparedBrirSourceCache> sourceCache,bool sourcePreparationOnly,DecoderReferenceContext decoderContext)
{
    SpatialGraphDesign result;result.configuration=request;result.outputBindings=routing.outputChannels;
    auto fail=[&](const juce::String& message){result.error=message;result.decoderReferenceFingerprint.clear();return result;};
    SpatialConfiguration check;juce::String validation;
    if(!deserialise(serialise(request),check,validation))return fail(validation);
    if(!recordingLatencyOnly)
        if(const auto why=sourceOrirMimoUnavailable(request);why.isNotEmpty())return fail(why);
    const auto policy=modePolicy(request);
    if(!request.rawBrirPlayback)
        if(const auto why=modeUnavailableReason(request);why.isNotEmpty())return fail(why);
    if(routing.outputChannels.empty()||routing.outputChannels.size()>32)return fail("Spatial rendering requires 1 to 32 assigned hardware outputs.");
    const auto virtualLayout=measuredResponseLayout(makeLayout(request.virtualLayout),request.virtualBrirs),listening=measuredResponseLayout(listeningLayoutFor(request),request.virtualBrirs),physicalLayout=makeLayout(request.speakerLayout);
    const int virtualCount=(int)virtualLayout.channels.size();
    if(!recordingLatencyOnly && request.upmixMode==UpmixMode::vst3 && request.pluginPath.isEmpty())
        return fail("Choose a VST3 plugin for Upmix, or enable Bypass Upmix.");
    result.matrixInputs=usesUpmixPlugin(request)?request.pluginOutputChannels:request.inputCount;
    result.virtualChannels=virtualCount;result.physicalOutputs=(int)routing.outputChannels.size();
    juce::AudioFormatManager formats;formats.registerBasicFormats();
    size_t importedTapBytes=0;
    if(request.rendererMode==RendererMode::direct || request.rendererMode==RendererMode::xtcOnly)
    {
        // Source channels retain their identity. No Scene projection, BRIR,
        // plugin or input FIR is evaluated in Direct / XTC-only playback.
        result.virtualChannels=std::max(2,request.inputCount);
        for(int i=0;i<request.inputCount;++i)result.upmix.push_back({i,i,{1.f}});
        const float gain=request.fixedRmsGain?1.f:juce::Decibels::decibelsToGain((float)request.spatialGainTrimDb);
        result.binaural={{0,0,{gain}},{1,1,{gain}}};
        result.outputs={{0,0,{1.f}},{1,1,{1.f}}};
        result.appliedGainDb=request.fixedRmsGain?0.0:request.spatialGainTrimDb;
        result.report=request.rendererMode==RendererMode::direct
            ?"Renderer: Direct input. Spatial synthesis and XTC are inactive.\n"
            :"Renderer: XTC only. Stereo inputs are the ear target; no spatial synthesis or BRIR required.\n";
        result.report+="Renderer L/R and original input auxiliaries -> Room/output processing -> hardware. No legacy Upmix.\n";
        attachPostEq(result,cancelled);return result;
    }
    if(recordingLatencyOnly||request.upmixMode==UpmixMode::bypass)
        for(int i=0;i<std::min(request.inputCount,virtualCount);++i)
            result.upmix.push_back({i,i,{1.0f}});
    else for(const auto& cell:request.matrix)
    {
        const int out=findChannel(virtualLayout,cell.destinationId);
        if(out<0)continue; // Retain hidden assignments across layout changes.
        if(cell.input>=result.matrixInputs)continue; // Inactive mappings survive bus reductions.
        std::vector<float> impulse{cell.gain};
        if(request.rendererMode!=RendererMode::legacy && cell.impulseFile.isNotEmpty())
            return fail("Renderer Scene input routes accept level and position only. Remove the legacy input FIR before applying.");
        if(cell.impulseFile.isNotEmpty())
        {
            std::unique_ptr<juce::AudioFormatReader> reader(formats.createReaderFor(juce::File(cell.impulseFile)));
            if(const auto why=matrixFirFileError(reader.get(),cell.impulseChannel);why.isNotEmpty())
                return fail(why+"\n"+cell.impulseFile);
            importedTapBytes += (size_t)reader->lengthInSamples*sizeof(float);
            if(importedTapBytes>64u*1024u*1024u) return fail(juce::String::fromUTF8("업믹스 FIR 계수 메모리 한도(64 MiB)를 초과했습니다. 필터 길이나 연결 수를 줄이세요."));
            juce::AudioBuffer<float> buffer((int)reader->numChannels,4096);
            impulse.resize((size_t)reader->lengthInSamples);
            for(int offset=0;offset<(int)impulse.size();offset+=4096)
            {
                if(cancelled&&cancelled())return fail("Spatial design superseded.");
                const int count=std::min(4096,(int)impulse.size()-offset);
                if(!reader->read(buffer.getArrayOfWritePointers(),buffer.getNumChannels(),offset,count))return fail("Could not read Upmix FIR.");
                for(int n=0;n<count;++n){const float value=buffer.getSample(cell.impulseChannel,n)*cell.gain;
                    if(!std::isfinite(value))return fail("Upmix FIR contains non-finite coefficients.");impulse[(size_t)(offset+n)]=value;}
            }
        }
        result.upmix.push_back({cell.input,out,std::move(impulse)});
    }
    if(result.upmix.empty())return fail("Connect at least one Upmix matrix cell.");
    if(request.rawBrirPlayback && request.destination==RenderDestination::speakers && !request.field.enabled)
    {
        // Speaker mode retains the prepared Upmix but never convolves a BRIR.
        // The engine applies its existing stereo XTC once after this identity.
        result.binaural={{0,0,{1.0f}},{1,1,{1.0f}}};
        result.outputs={{0,0,{1.0f}},{1,1,{1.0f}}};
        result.report="Speaker mode: Upmix -> Stereo XTC -> BUS2 -> Hardware Output.\n";
        return result;
    }
    if(request.rawBrirPlayback && !request.enabled && request.upmixInstalled)
    {
        // Keep Input -> BUS1 usable without a BRIR file. The graph prepares the
        // Upmix/VST stage, while the Spatializer's ear matrix stays silent;
        // the engine takes BUS1's L/R as the dry feed into the next stage.
        result.report="Input to BUS1 Upmix is installed; BRIR Renderer is bypassed. "
            "A BRIR import is needed only when enabling Renderer.\n";
        return result;
    }
    if(request.rawBrirPlayback)
    {
        auto roomSettings=sourceRoomSettings(request);
        auto sourceSettings=effectiveBrirPreparation(request);
        const bool sourceActive=sourceSettings.bassEnabled||sourceSettings.alignDirectSound||sourceSettings.binauralMimo;
        const bool roomActive=recordingLatencyOnly||sourceActive||request.correctionMode!=0||roomSettings.mode!=0||roomSettings.decayEnabled
            ||(request.field.enabled&&request.filterLatency.mode!=0);
        DownmixOptions options;options.missingLfe=MissingLfePolicy::retainSeparately;
        const auto downmix=makeDownmix(virtualLayout,listening,options);
        if(!downmix)return fail(juce::String(downmix.error));
        std::map<std::pair<int,int>,std::vector<float>> ears;
        juce::String truncationReport;
        std::vector<StereoBrir> rawResponses;
        auto needed=sourceResponseLayout(request,roomSettings);
        if(request.field.enabled)
        {
            for(const auto& path:result.upmix)
            {
                const auto& point=virtualLayout.channels[(size_t)path.output];
                const bool audible=std::any_of(path.taps.begin(),path.taps.end(),[](float v){return v!=0;});
                if(audible&&!point.isLfe&&findChannel(needed,point.id)<0)
                    return fail("Attach a field response for active Scene direction: "+juce::String(point.id));
            }
        }
        juce::String sourceKeyError,latencyReport;
        const bool sourceMimo=request.correctionMode==3||request.correctionMode==4;
        const auto effectiveIdentity=sourceMimo&&!recordingLatencyOnly?effectiveBrirSourceIdentity(request,cancelled):juce::String{};
        if(sourceMimo&&!recordingLatencyOnly&&effectiveIdentity.isEmpty())return fail("Cannot verify effective source inputs.");
        const auto sourceKey=recordingLatencyOnly?juce::String{}:brirSourceKey(request,cancelled,sourceKeyError);
        if(sourceKeyError.isNotEmpty())return fail(sourceKeyError);
        BrirSourcePreparationResult source;
        const bool sourceReused=sourceCache&&sourceKey.isNotEmpty()&&sourceCache->key==sourceKey;
        if(sourceReused)
        {
            source=sourceCache->source;
            truncationReport=sourceCache->importReport;
            latencyReport=sourceCache->latencyReport;
            result.appliedBrirTrimSamples=sourceCache->appliedBrirTrim;
            result.appliedTargetTrimSamples=sourceCache->appliedTargetTrim;
            result.suggestedBrirTrimSamples=sourceCache->suggestedBrirTrim;
            result.suggestedTargetTrimSamples=sourceCache->suggestedTargetTrim;
            result.preparedSource=sourceCache;
            truncationReport+="Verified processed source reused; reconstruction and its references use the same post-MIMO BRIRs.\n";
        }
        else
        {
            if(const auto error=loadRawSourceResponses(request,needed,formats,importedTapBytes,rawResponses,truncationReport,cancelled);error.isNotEmpty())return fail(error);
            std::vector<float> bassTarget;
            if(sourceSettings.bassEnabled)
            {
                juce::String report,error;
                if(!loadBassResponseTarget(sourceSettings.bassTargetFile,sourceSettings.bassTargetChannel,bassTarget,report,error,cancelled))return fail(error);
                truncationReport+=report;
            }
            if(roomActive)
            {
                auto timing=prepareFilterLatency(rawResponses,bassTarget,request.filterLatency,cancelled);
                if(!timing)return fail(timing.error);
                if(sourceMimo&&!applyBrirSourceOmniPrefix(timing.responses,timing.appliedBrirTrimSamples,validation,cancelled))return fail(validation);
                rawResponses=std::move(timing.responses);bassTarget=std::move(timing.target);
                result.appliedBrirTrimSamples=timing.appliedBrirTrimSamples;
                result.appliedTargetTrimSamples=timing.appliedTargetTrimSamples;
                result.suggestedBrirTrimSamples=timing.suggestedBrirTrimSamples;
                result.suggestedTargetTrimSamples=timing.suggestedTargetTrimSamples;
                latencyReport="Prefix analysis source: "+(sourceSettings.bassEnabled?sourceSettings.bassTargetFile
                    +" | WAV channel "+juce::String(sourceSettings.bassTargetChannel+1):juce::String("no active bass replacement response"))+"\n"+timing.report;
                if(recordingLatencyOnly)
                {
                    result.report="Latency analysis only: installed audio and configuration are unchanged.\n"+latencyReport;
                    return result;
                }
            }
            auto sourceRequest=request;sourceRequest.brirPreparation=sourceSettings;
            source=prepareProcessedBrirSource(rawResponses,sourceRequest,bassTarget,truncationReport,cancelled);
            if(!source)return fail(source.error);
            if(sourceKey.isNotEmpty()&&brirSourceCacheFits(source))
            {
                juce::String verifyError;
                const auto after=brirSourceKey(request,cancelled,verifyError);
                if(verifyError.isNotEmpty()||after!=sourceKey)return fail(verifyError.isNotEmpty()?verifyError:"Source responses changed during preparation; apply again.");
                auto cache=std::make_shared<PreparedBrirSourceCache>();
                cache->key=sourceKey;cache->source=source;cache->importReport=truncationReport;cache->latencyReport=latencyReport;
                cache->appliedBrirTrim=result.appliedBrirTrimSamples;cache->appliedTargetTrim=result.appliedTargetTrimSamples;
                cache->suggestedBrirTrim=result.suggestedBrirTrimSamples;cache->suggestedTargetTrim=result.suggestedTargetTrimSamples;
                result.preparedSource=std::move(cache);
            }
        }
        if(sourceMimo&&effectiveBrirSourceIdentity(request,cancelled)!=effectiveIdentity)
            return fail("Effective source inputs changed during preparation; apply again.");
        if(sourcePreparationOnly){result.report=latencyReport+source.report+truncationReport;return result;}
        // Source-edit ETC is already baked before MIMO. Only reconstruction-
        // specific direct extraction/design ETC is permitted downstream.
        roomSettings.decayEnabled=false;
        auto etc=request.headphoneEtc;
        const bool frequencyDirect=request.field.enabled&&request.field.mode>0&&request.field.directPolicy==1;
        etc.enabled=frequencyDirect||(roomSettings.mode!=0&&roomSettings.designPreparation==2);
        if(etc.enabled)
        {
            juce::String report,error;
            if(!resolveEtcResponseTarget(request.headphoneEtcTargetCsv,etc,report,error,cancelled))return fail(error);
            appendDecayOrderReport(etc,sourceSettings.bassEnabled,report);
            truncationReport+=report;
        }
        auto room=prepareHeadphoneRoom(source.responses,roomSettings,etc,cancelled);
        if(!room)return fail(room.error);
        result.monoProfile=room.monoProfile;
        result.monoParentW4=std::move(room.monoParentW4);
        result.monoReferenceGainLinear=room.monoReferenceGainLinear;
        if(request.field.enabled)
        {
            auto field=preparePerceptualField(room.responses,request.field,cancelled,etc,decoderContext,&source.responses,request.correctionMode==0&&request.headphoneRoom.decayEnabled);
            if(!field)return fail(field.error);
            result.decoderReferenceFingerprint=field.decoderReferenceFingerprint;
            for(int part=0;part<3;++part)for(const auto& h:field.components[(size_t)part])
            {
                const int in=findChannel(virtualLayout,h.direction.id.toStdString());
                if(in>=0)for(int ear=0;ear<2;++ear)result.fieldComponents[(size_t)part].push_back({in,ear,h.ears[(size_t)ear]});
            }
            room.responses=std::move(field.responses);truncationReport+=field.report;
        }
        if(roomSettings.mode==1)
        {
            const int left=findChannel(virtualLayout,"FL"),right=findChannel(virtualLayout,"FR");
            if(left<0||right<0)return fail("Stereo XTC audition requires FL and FR Scene directions.");
            result.binaural={{left,0,{1.0f}},{right,1,{1.0f}}};
        }
        else
        {
            for(const auto& response:room.responses)
            {
                if(request.field.enabled)
                {
                    const int v=findChannel(virtualLayout,response.direction.id.toStdString());
                    if(v>=0)for(int ear=0;ear<2;++ear)add(ears,ear,v,response.ears[(size_t)ear],1.0);
                }
                else
                {
                    const int t=findChannel(listening,response.direction.id.toStdString());
                    if(t<0)continue;
                    for(int v=0;v<virtualCount;++v)for(int ear=0;ear<2;++ear)
                        add(ears,ear,v,response.ears[(size_t)ear],downmix.gain(t,v));
                }
            }
            if(ears.empty())return fail("No selected BRIR direction receives an input.");
            result.binaural=flatten(ears);
        }
        if(request.explicitOutputRouting)
        {
            if(result.physicalOutputs<2)return fail("Renderer requires a stereo-capable output device.");
            // These are internal ear lanes, independent of hardware roles,
            // source selectors and final routing. C/D runs after Stereo XTC.
            result.outputs={{0,0,{1.0f}},{1,1,{1.0f}}};
        }
        else
        {
        std::vector<int> phones;
        for(int o=0;o<(int)routing.outputChannels.size();++o)
            if(routing.outputChannels[(size_t)o].role==OutputRole::headphone
                &&(!request.field.enabled||request.destination==RenderDestination::headphones))phones.push_back(o);
        int left=-1,right=-1;
        if(!phones.empty())
        {
            if(phones.size()!=2)return fail("Assign exactly two Headphone outputs in Mix, with Left and Right sources.");
            for(int o:phones)
            {
                const auto mask=outputSourceInputMask(routing.outputChannels[(size_t)o].source);
                if(mask==1)left=o;else if(mask==2)right=o;
            }
        }
        else for(int o=0;o<(int)routing.outputChannels.size();++o)
        {
            const auto& binding=routing.outputChannels[(size_t)o];
            if(binding.role!=OutputRole::speaker)continue;
            if(binding.speakerPosition=="FL"){if(left>=0)return fail("Duplicate FL output for Renderer.");left=o;}
            if(binding.speakerPosition=="FR"){if(right>=0)return fail("Duplicate FR output for Renderer.");right=o;}
        }
        if(left<0||right<0||left==right)return fail("Select a Left/Right Headphone pair in Mix, or assign FL and FR outputs.");
        result.outputs={{0,left,{1.0f}},{1,right,{1.0f}}};
        }
        if(roomSettings.mode!=0)
        {
            const auto destinations=result.outputs;result.outputs.clear();
            for(const auto& route:destinations)for(const auto& transfer:room.transfer)
                if(transfer.output==route.input)result.outputs.push_back({transfer.input,route.output,transfer.taps});
        }
        result.referenceDelaySamples=room.delaySamples+(roomSettings.mode==1?0:source.delaySamples);
        // The standalone H*C reference already includes the measured plant origin.
        if(roomSettings.mode!=1)result.targetReferenceSamples={source.delaySamples,source.commonLeadSamples};
        result.roomReferenceSamples=room.delaySamples;
        if(result.referenceDelaySamples>130304)return fail("Prepared room reference delay exceeds the graph transport capacity; select a shorter explicit recording prefix.");
        result.report=roomActive?latencyReport+source.report+room.report
            :request.field.enabled?juce::String("Field source: processed effective-original BRIR and ORIR enter Direct/Early/Late preparation. Output correction follows the selected adapter.\n")
            :juce::String("Speaker Virtualization: retained BRIR coefficients and L/R timing are unchanged; selected gain and Headphone EQ follow rendering.\n");
        result.report+="BRIR length limit: "+juce::String(request.brirPlaybackTaps)+" samples ("
            +juce::String(request.brirPlaybackTaps/48.0,1)+" ms at 48 kHz), measured from file start. Longer tails are cut without fading; shorter files are unchanged.\n";
        result.report+=truncationReport;
        if(roomActive)
        {
            size_t targetLength=0,roomLength=0,coefficients=0,partitions=0;
            for(const auto* paths:{&result.binaural,&result.outputs})for(const auto& path:*paths)
            {
                coefficients+=path.taps.size();size_t used=path.taps.size();
                while(used>0&&path.taps[used-1]==0) --used;
                if(used>1)partitions+=(used+MimoConvolver::partitionSize-1)/MimoConvolver::partitionSize;
                if(paths==&result.binaural)targetLength=std::max(targetLength,path.taps.size());
                else roomLength=std::max(roomLength,path.taps.size());
            }
            result.report+="Prepared target length "+juce::String((juce::int64)targetLength)+" samples ("+juce::String(targetLength/48000.0,4)
                +" s); final room transfer "+juce::String((juce::int64)roomLength)+" samples ("+juce::String(roomLength/48000.0,4)
                +" s). Float coefficients "+juce::String(coefficients*4.0/(1024*1024),2)+" MiB; about "
                +juce::String((juce::int64)(partitions*257))+" complex multiply-adds per 256-sample block, excluding FFT/Upmix. "
                 "Prepared memory/compute budgets are checked before installation; this is not a measured CPU percentage.\n";
        }
        result.report+=request.field.enabled
            ?"Scene -> common Direct/Early/Late field -> output adapter. Headphones use Headphone EQ; speakers use the Engine's one physical Stereo XTC. Hardware output correction follows existing routing and remains explicit.\n"
            :"Source-room preparation -> selected linked-ear decay -> selected virtual XTC/room -> Headphone EQ. Source ORIR correction, alignment and low-band replacement run only when selected. Physical speaker XTC measurements are separate.\n";
        if(roomSettings.mode==1)
            result.report+="Stereo L/R -> virtual XTC C -> same processed FL/FR speaker BRIR H -> Headphone EQ. Complete H*C includes all four ear paths; no physical XTC is applied.\n";
        else if(roomSettings.mode==2)
            result.report+="Multichannel BUS1 -> processed BRIR ear target -> XTC -> same processed FL/FR BRIR -> Headphone EQ.\n";
        else if(!request.field.enabled)result.report+="Scene input -> selected BRIR layout -> Headphone EQ.\n";
        if(!request.field.enabled)result.report+=request.projectWorkflow
            ?"Headphones keep physical Speaker XTC inactive. Processed ears -> role connections / Custom Room matrix -> hardware output correction. SUB/TR use their selected original-input feeds.\n"
            :"Legacy downstream routing/XTC settings are separate from this headphone graph.\n";
        if(roomSettings.mode!=1)result.report+="Downmix worst coherent sum before selected gain: "+juce::String(20*std::log10(std::max(1.0,downmix.coherentPeakGain)),1)+" dB.\n";
        result.report+="Virtual LFE is not synthesised into the ear pair. Physical SUB/TR retain their selected original-input feeds and common convolution transport delay; any remaining BRIR reference delay is separate.\n";
        for(const auto& warning:downmix.warnings)result.report+=juce::String(warning)+"\n";
        if(!attachPostEq(result,cancelled))return result;
        const std::array<std::vector<PostEqBiquad>,2> earEq=request.postEq.linked
            ?std::array<std::vector<PostEqBiquad>,2>{result.postEqFilters[0],result.postEqFilters[0]}
            :std::array<std::vector<PostEqBiquad>,2>{result.postEqFilters[1],result.postEqFilters[2]};
        // The Unified Scene caller consumes only conditioned source responses.
        // Its final endpoint calibration is performed by Engine, so avoid the
        // discarded legacy estimate without changing any installed coefficients.
        const auto gain=estimateLegacyGain?estimateSpatialGain(result.upmix,result.binaural,result.matrixInputs,result.virtualChannels,earEq,cancelled,room.transfer,true):SpatialGainEstimate{};
        if(!gain)return fail(gain.error);
        result.hasGainEstimate=estimateLegacyGain;result.recommendedGainDb=gain.gainDb;
        result.estimatedPeakGainDb=juce::Decibels::gainToDecibels(gain.peakLinear,-180.0);
        result.appliedGainDb=request.fixedRmsGain?0.0:(request.spatialAutoGain?gain.gainDb:0.0)+request.spatialGainTrimDb;
        const float scale=juce::Decibels::decibelsToGain((float)result.appliedGainDb);
        for(auto& path:result.outputs)for(auto& tap:path.taps)tap*=scale;
        result.report+=headphoneGainStatus(result);
        if(!request.fixedRmsGain) {
        result.report+="Auto Gain matches K-weighted pink-reference energy of the processed ear pair to Renderer bypass BUS1 FL/FR. ";
        result.report+=request.field.enabled
            ?"Includes Scene input mapping, the common field and effective Headphone EQ; excludes physical XTC and hardware correction. "
            :"Includes Upmix B, BRIR, simulated XTC/room and Headphone EQ. ";
        result.report+="Uses one common L/R gain. It is a fixed listening-level estimate, not peak safety, programme LUFS or AGC. Custom C/D routing, output DSP and programme correlation can change the final comparison. Use Mix final-output peaks and input-volume guidance for clipping.\n";
        if(!gain.hasLoudnessReference)result.report+="No non-silent bypass/processed reference: automatic level matching stays at 0 dB.\n";
        if(gain.limited)result.report+="Automatic gain reached its "
            +juce::String(minimumSpatialAutoGainDb,0)+" to +"+juce::String(maximumSpatialAutoGainDb,0)
            +" dB adjustment limit.\n";
        }
        if(request.fixedRmsGain)result.report+="Fixed RMS v1: engine calibrates the actual selected field/EQ/XTC and Room/output filters together against independent equal-power 20 Hz-20 kHz input channels. One common makeup gain including TR; TR is excluded only from the electrical reference-power estimate. Not an acoustic or programme loudness guarantee.\n";
        if(cancelled&&cancelled())return fail("Spatial design superseded.");
        if(request.explicitOutputRouting)
            result.rawGainTransfer=std::make_shared<const std::vector<MimoConvolver::Path>>(std::move(room.transfer));
        return result;
    }
    if(directSpeakerMode(request))
    {
        auto actual=physicalLayout;actual.channels.clear();std::vector<int> mapped;
        std::set<std::string> occupied;
        for(int o=0;o<(int)routing.outputChannels.size();++o)
        {
            const auto& binding=routing.outputChannels[(size_t)o];
            if(binding.role!=OutputRole::speaker)continue;
            const auto id=binding.speakerPosition.toStdString();const int index=findChannel(physicalLayout,id);
            if(index<0)return fail("A Mix speaker is outside the selected physical layout: "+binding.speakerPosition);
            const auto& point=physicalLayout.channels[(size_t)index];
            if(point.isLfe||std::abs(point.elevationDegrees)>1e-6||!occupied.insert(id).second)
                return fail("Ordinary speaker playback requires unique ground-level Mix speaker positions.");
            actual.channels.push_back(point);mapped.push_back(o);
        }
        if(actual.channels.empty())return fail("Assign at least one speaker in Mix.");
        DownmixOptions directOptions;directOptions.missingLfe=MissingLfePolicy::retainSeparately;
        const auto direct=makeDownmix(virtualLayout,actual,directOptions);
        if(!direct)return fail(juce::String(direct.error));
        result.binaural={{0,0,{1.0f}}}; // Archive placeholder; bypassed at runtime.
        for(int o=0;o<(int)mapped.size();++o)for(int v=0;v<virtualCount;++v)
            if(direct.gain(o,v)!=0)result.outputs.push_back({v,mapped[(size_t)o],{(float)direct.gain(o,v)}});
        result.report="Speaker XTC OFF: ordinary directional downmix to assigned ground speakers. BRIR, system correction and head alignment are inactive.\n";
        result.report+="Downmix worst coherent sum: "+juce::String(20*std::log10(std::max(1.0,direct.coherentPeakGain)),1)+" dB; no automatic volume compensation.\n";
        result.report+="LFE/TR outputs retain their independent Mix sources with common transport delay.\n";
        for(const auto& warning:direct.warnings)result.report+=juce::String(warning)+"\n";
        attachPostEq(result,cancelled);return result;
    }
    DownmixOptions options;options.missingLfe=MissingLfePolicy::retainSeparately;
    const auto downmix=makeDownmix(virtualLayout,listening,options);
    if(!downmix)return fail(juce::String(downmix.error));
    std::vector<StereoBrir> target;
    PreparedSpatialBrir prepared;
    SpatialSharedHrtfSettings sharedSettings;sharedSettings.earSpacingCm=request.earSpacingCm;
    sharedSettings.commonDistanceMetres=request.speakerDistanceMetres;
    std::shared_ptr<const shared_dummy_head::SofaSource> sharedSource;
    if(request.sharedModel)
    {
        auto loaded=shared_dummy_head::loadBuiltInSofaSource();if(!loaded)return fail(loaded.error);sharedSource=loaded.source;
        prepared=buildSpatialSharedHrtfs(sharedSource,listening,sharedSettings,cancelled);
        if(!prepared)return fail(prepared.error);
    }
    else
    {
        for(const auto& channel:listening.channels)
        {
            if(cancelled&&cancelled())return fail("Spatial design superseded.");
            if(channel.isLfe){StereoBrir low;low.direction=direction(channel,1);low.ears={std::vector<float>(64),std::vector<float>(64)};target.push_back(std::move(low));continue;}
            const auto* entry=assignment(request.virtualBrirs,channel.id);
            if(!entry)return fail("Missing virtual BRIR: "+juce::String(channel.id));
            auto raw=loadStereoBrir(direction(channel,entry->distanceMetres),juce::File(entry->stereoFile),formats,entry->leftChannel,entry->rightChannel);
            if(!raw)return fail(raw.error);
            if(policy.systemCorrection&&entry->omniFile.isNotEmpty()&&!loadOmnidirectionalImpulse(raw.response,juce::File(entry->omniFile),formats,validation,entry->omniChannel))return fail(validation);
            target.push_back(std::move(raw.response));
        }
        HeadCentreSettings settings;settings.earSpacingCm=request.earSpacingCm;settings.itdPolicy=request.headphoneItdPolicy;
        if(request.destination==RenderDestination::headphones)
        {
            settings.removePreOnset=policy.removePreOnset;
            settings.attenuateNoiseTail=request.headphoneNoiseTail;
            SpatialOmniCorrectionSettings correction;
            correction.enabled=policy.systemCorrection;
            correction.design.correctionHighHz=request.correctionUpperHz;
            correction.design.stableFdwCycles=request.fdwCycles;
            auto etc=request.headphoneEtc;
            if(etc.enabled)
            {juce::String report,error;if(!resolveEtcResponseTarget(request.headphoneEtcTargetCsv,etc,report,error,cancelled))return fail(error);result.report+=report;}
            prepared=prepareHeadphoneBrirs(target,settings,correction,cancelled,etc);
        }
        else prepared=alignBrirHeadCentres(target,settings,cancelled);
        if(!prepared)return fail(prepared.error);
    }
    if(policy.systemCorrection && !policy.headphones)
    {
        SpatialOmniCorrectionSettings correction;correction.enabled=true;correction.design.correctionHighHz=request.correctionUpperHz;correction.design.stableFdwCycles=request.fdwCycles;
        auto corrected=applyOmniCorrection(prepared,correction,cancelled);if(!corrected)return fail(corrected.error);prepared=std::move(corrected.prepared);
    }
    const bool voicingActive=policy.voicing;
    int bassDelaySamples = 0;
    if(policy.legacyBass)
    {
        BassReplacementSettings bass;bass.cutoffHz=request.bassReplacementHz;bass.timing=(BassReplacementTiming)request.bassReplacementMode;
        bassDelaySamples=(bass.lowPassTaps-1)/2;
        prepared=replaceSpatialBass(prepared,bass,cancelled);if(!prepared)return fail(prepared.error);
    }
    if(voicingActive)
    {
        prepared=voicePreparedHeadphoneBrirs(prepared,request.headphoneVoicing,request.headphoneVoicingDonorFile,cancelled);
        if(!prepared)return fail(prepared.error);
    }
    if(prepared.itdSymmetrised)
    {
        result.report+="ITD policy: "+juce::String(request.headphoneItdPolicy==HeadphoneItdPolicy::modelAssistedMean?"Head-model-assisted L/R mean":"Measured L/R mean")+". Model fallback for unpaired directions is shared by both policies.\n";
        result.report+="Headphone timing v4: effective-original BRIR direct onset + 5 ms maximum (after optional system EQ) -> measured mirror ITD mean -> equivalent-head fallback. No capture timing reference required.\n";
        result.report+="Equivalent head diameter: "+juce::String(prepared.effectiveEarSpacingCm,2)+" cm ("
            +(prepared.headModelFitted?"estimated from measured ITDs":"user spacing; no usable fit")+"); not an anatomical measurement.\n";
        result.report+="Virtual head-centre origin: "+juce::String(prepared.commonHeadCentreSample/48.0,3)
            +" ms in prepared FIR; this includes preserved recording support, not physical distance.\n";
        for(const auto& t:prepared.timing)if(t.valid)
            result.report+=t.directionId+" | BRIR alignment ITD R-L "+juce::String(t.measuredItdSamples/48.0,4)+" -> "
                +juce::String(t.targetItdSamples/48.0,4)+" ms | ear shifts L/R "
                +juce::String(t.appliedEarShiftSamples[0]/48.0,3)+" / "+juce::String(t.appliedEarShiftSamples[1]/48.0,3)
                +" ms | "+t.timingSource
                +" | pair mean "+juce::String(t.pairedMeanItdSamples/48.0,4)+" ms | held-out model "
                +(t.modelSupportPairs>=3?juce::String(t.modelPredictedItdSamples/48.0,4):juce::String("n/a"))
                +" ms | model weight "+juce::String(100*t.modelWeight,1)+"% | support pairs "+juce::String(t.modelSupportPairs)+"\n";
        result.report+="Peak audit (effective-original BRIR, before headphone EQ): L relative to FL-left; R relative to FR-right. File-relative delays are not physical distances.\n";
        const BrirTimingReport* references[2]{};
        for(const auto& t:prepared.timing)if(t.valid){if(t.directionId=="FL")references[0]=&t;if(t.directionId=="FR")references[1]=&t;}
        for(const auto& t:prepared.timing)if(t.valid)
        {
            if(t.directSoundWindow)
                result.report+=t.directionId+" | onset L/R "+juce::String(t.directOnsetSamples[0])+" / "+juce::String(t.directOnsetSamples[1])
                    +" | selected L/R "+juce::String(t.directPeakSamples[0],0)+" / "+juce::String(t.directPeakSamples[1],0)
                    +" | global L/R "+juce::String(t.globalPeakSamples[0])+" / "+juce::String(t.globalPeakSamples[1])+" samples (effective original)\n";
            result.report+=t.directionId+" | raw L/R relative ms ";
            for(int e=0;e<2;++e){if(e)result.report+=" / ";result.report+=references[e]?juce::String((t.directPeakSamples[(size_t)e]-references[e]->directPeakSamples[(size_t)e])/48.0,4):"n/a";}
            result.report+=" | adjusted L/R relative ms ";
            for(int e=0;e<2;++e){if(e)result.report+=" / ";result.report+=references[e]?juce::String((t.directPeakSamples[(size_t)e]+t.appliedEarShiftSamples[(size_t)e]-references[e]->directPeakSamples[(size_t)e]-references[e]->appliedEarShiftSamples[(size_t)e])/48.0,4):"n/a";}
            result.report+=" | ITD R-L "+juce::String(t.measuredItdSamples/48.0,4)+" -> "+juce::String(t.targetItdSamples/48.0,4)+" ms\n";
        }
        result.report+="Per-ear shifts move the complete response, including reflections. Headphone EQ follows this preparation.\n";
    }
    if(request.sharedModel && (request.correctionMode!=0 || request.bassReplacementMode!=0))
        result.report+="Measured-system EQ / bass settings are retained but inactive in Shared mode.\n";
    if(prepared.itdSymmetrised && request.bassReplacementMode!=0 && !voicingActive)
        result.report+="Bass replacement adds "+juce::String(bassDelaySamples/48.0,3)+" ms common FIR delay (included above). Low-band ITD: "
            +juce::String(request.bassReplacementMode==1?"retains aligned ITD":"zero at common head centre")
            +"; the reported alignment ITD describes the retained BRIR above the crossover.\n";
    if(request.destination==RenderDestination::headphones)
    {
        result.report+="BRIR cleanup: recording offset removal "+juce::String((request.headphoneRemovePreOnset||voicingActive)?"ON (validated onset minus 256 samples)":"OFF (original support retained)")
            +"; linked-ear late noise "+juce::String(request.headphoneNoiseTail?"ON":"OFF")+".\n";
        for(size_t i=0;i<prepared.analysis.size();++i)
            result.report+=prepared.responses[i].direction.id+" | removed prefix "+juce::String(prepared.analysis[i].removedPrefixSamples)
                +" samples | removed energy "+juce::String(prepared.analysis[i].removedPrefixEnergyDb,2)+" dB | noise stage energy "
                +juce::String(prepared.analysis[i].noiseEnergyChangeDb,3)+" dB\n";
    }
    result.report+=prepared.etcReport;
    result.report+=prepared.voicingReport;
    for(const auto& q:prepared.voicingQa)result.report+=juce::String(q.report)+"\n";
    if(prepared.bassReplacementLevelDb)result.report+="Common matched bass level: "+juce::String(*prepared.bassReplacementLevelDb,2)+" dB. ITD-only mode uses equal ear amplitudes.\n";
    for(const auto& timing:prepared.timing)if(timing.warning.isNotEmpty())result.report+=timing.directionId+": "+timing.warning+"\n";
    std::map<std::pair<int,int>,std::vector<float>> earMatrix;
    for(int t=0;t<(int)prepared.responses.size();++t)for(int v=0;v<virtualCount;++v)
        if(!prepared.responses[(size_t)t].direction.lowFrequencyEffects)for(int ear=0;ear<2;++ear)add(earMatrix,ear,v,prepared.responses[(size_t)t].ears[(size_t)ear],downmix.gain(t,v));
    const int origin=(int)std::llround(prepared.commonHeadCentreSample);
    // Match this synthetic path to ONE physical level from the rendered target
    // set; a unity delta would swamp quietly recorded BRIRs. Do not normalise
    // any target/physical BRIR. Physical LFE/TR keep their independent Mix feeds.
    if(std::any_of(virtualLayout.channels.begin(),virtualLayout.channels.end(),[](const auto& d){return d.isLfe;}))
    {
        const auto level=estimateSpatialBassReferenceLevel(prepared,100.0,validation,cancelled);
        if(!level)return fail(validation);
        for(int v=0;v<virtualCount;++v)if(virtualLayout.channels[(size_t)v].isLfe)
            for(int ear=0;ear<2;++ear)add(earMatrix,ear,v,delta(origin),std::sqrt(.5)*std::pow(10.0,*level/20.0));
        result.report+="Virtual LFE common reference: "+juce::String(*level,2)+" dB (target-set bass around 100 Hz), then -3 dB per ear; no +10 dB boost.\n";
    }
    result.binaural=flatten(earMatrix);
    std::map<std::pair<int,int>,std::vector<float>> outputs;
    int inverseDelay=0, sharedPhysicalGuard=0;
    if(request.destination==RenderDestination::headphones)
    {
        std::vector<int> phones;for(int o=0;o<(int)routing.outputChannels.size();++o)if(routing.outputChannels[(size_t)o].role==OutputRole::headphone)phones.push_back(o);
        int left=-1,right=-1;
        if(!phones.empty())
        {
            if(phones.size()!=2)return fail("Assign exactly two Headphone outputs in Mix, with Left and Right sources.");
            for(int o:phones){const auto mask=outputSourceInputMask(routing.outputChannels[(size_t)o].source);if(mask==1)left=o;else if(mask==2)right=o;}
        }
        else for(int o=0;o<(int)routing.outputChannels.size();++o){const auto& c=routing.outputChannels[(size_t)o];if(c.role!=OutputRole::speaker)continue;if(c.speakerPosition=="FL"){if(left>=0)return fail("Duplicate FL output for headphone fallback.");left=o;}if(c.speakerPosition=="FR"){if(right>=0)return fail("Duplicate FR output for headphone fallback.");right=o;}}
        if(left<0||right<0||left==right)return fail("Select a Left/Right Headphone pair in Mix, or assign FL and FR outputs.");
        const auto gain=std::pow(10.0,request.headphoneGainDb/20.0);
        add(outputs,left,0,delta(0),gain);add(outputs,right,1,delta(0),gain);
        result.report+="Explicit headphone playback gain: "+juce::String(request.headphoneGainDb,1)+" dB; recorded BRIR scale retained.\n";
    }
    else
    {
        PhysicalSpeakerBrirs plant;std::vector<int> mapped;
        PreparedSpatialBrir sharedPhysical;
        if(request.sharedModel){auto ground=physicalLayout;ground.channels.erase(std::remove_if(ground.channels.begin(),ground.channels.end(),[](const auto& d){return d.isLfe||std::abs(d.elevationDegrees)>1e-6;}),ground.channels.end());sharedPhysical=buildSpatialSharedHrtfs(sharedSource,ground,sharedSettings,cancelled);if(!sharedPhysical)return fail(sharedPhysical.error);sharedPhysicalGuard=(int)std::llround(sharedPhysical.commonHeadCentreSample);}
        for(int o=0;o<(int)routing.outputChannels.size();++o)
        {
            const auto& c=routing.outputChannels[(size_t)o];if(c.role!=OutputRole::speaker)continue;
            const int id=findChannel(physicalLayout,c.speakerPosition.toStdString());if(id<0)continue;
            const auto& point=physicalLayout.channels[(size_t)id];if(point.isLfe||std::abs(point.elevationDegrees)>1e-6)continue;
            if(std::any_of(mapped.begin(),mapped.end(),[&](int old){return routing.outputChannels[(size_t)old].speakerPosition==c.speakerPosition;}))return fail("Duplicate physical speaker position in Mix.");
            StereoBrir raw;
            if(request.sharedModel){for(const auto& model:sharedPhysical.responses)if(model.direction.id==juce::String(point.id))raw=model;}
            else
            {
                const auto* entry=assignment(request.speakerBrirs,point.id);if(!entry)return fail("Missing physical BRIR: "+juce::String(point.id));
                auto loaded=loadStereoBrir(direction(point,entry->distanceMetres),juce::File(entry->stereoFile),formats,entry->leftChannel,entry->rightChannel);
                if(!loaded)return fail(loaded.error);raw=std::move(loaded.response);
            }
            if(raw.ears[0].empty())return fail("Physical speaker model is empty.");
            // Physical plants retain relative acoustic/device delay; only virtual
            // scene BRIRs are re-aligned to the head centre.
            plant.push_back(std::move(raw.ears));mapped.push_back(o);
        }
        if(plant.size()<2)return fail("Assign at least two ground-level speakers in Mix for the selected layout.");
        BandXtcSettings settings;settings.relativeRegularization=request.relativeRegularization;settings.isCancelled=cancelled;
        const auto inverse=designBandDistributedXtc(plant,settings);
        if(!inverse.success())return fail(juce::String(inverse.error));
        inverseDelay=inverse.delaySamples;
        for(const auto& path:inverse.paths)add(outputs,mapped[(size_t)path.output],path.input,path.taps,1);
        result.report+="Band-distributed speaker XTC | nominal mean XTC "+juce::String(inverse.meanXtcDb,1)+" dB | ear error "+juce::String(inverse.relativeEarError,4)+" | peak ear-target inverse gain "+juce::String(inverse.peakFilterGainDb,1)+" dB\n";
        result.report+="Band / final XTC / filter gain / strongest speaker pair (weight)\n";
        for(const auto& band:inverse.bands)
        {
            const auto best=std::max_element(band.pairs.begin(),band.pairs.end(),[](const auto&a,const auto&b){return a.weight<b.weight;});
            result.report+=juce::String(band.frequencyHz,0)+" Hz | "+juce::String(band.achievedXtcDb,1)+" dB | "+juce::String(band.achievedFilterGainDb,1)+" dB";
            if(best!=band.pairs.end())result.report+=" | "+routing.outputChannels[(size_t)mapped[(size_t)best->firstSpeaker]].speakerPosition+" / "+routing.outputChannels[(size_t)mapped[(size_t)best->secondSpeaker]].speakerPosition+" ("+juce::String(best->weight*100,0)+"%)";
            result.report+="\n";
        }
    }
    result.outputs=flatten(outputs);result.referenceDelaySamples=origin+inverseDelay-sharedPhysicalGuard;
    if(result.referenceDelaySamples<0)return fail("The selected common reference delay is non-causal.");
    result.report+=(request.sharedModel?"Shared geometry-linked 5128 HRTF; supported measured elevation rings only.\n":"Measured BRIR rendering copies; original recordings preserved.\n");
    result.report+="Input -> Upmix -> selected virtual layout -> binaural target -> physical outputs.\n";
    result.report+="Downmix worst coherent sum: "+juce::String(20*std::log10(std::max(1.0,downmix.coherentPeakGain)),1)+" dB; no automatic volume compensation.\n";
    for(const auto& w:downmix.warnings)result.report+=juce::String(w)+"\n";
    result.report+="LFE/TR outputs: existing Mix sources, delayed to the common design reference.\n";
    if(cancelled&&cancelled())return fail("Spatial design superseded.");
    if(request.destination==RenderDestination::headphones)
    {
        auto review=std::make_shared<SpatialBrirExportData>();
        review->prepared=std::move(prepared);review->original=std::move(target);
        review->configuration=request;review->report=result.report;
        if(!buildSpatialBrirReview(*review,validation,cancelled))return fail("BRIR QA: "+validation);
        result.brirReview=std::move(review);
    }
    attachPostEq(result,cancelled);return result;
}
bool canReuseSpatialRoom(const SpatialGraphDesign& installed,const SpatialConfiguration& request,const RoutingState& routing)
{
    if(installed.measuredYaw||!request.measuredYawPoses.empty())return false;
    if(installed.decoderReferenceFingerprint!=expectedDecoderReferenceFingerprint(request))return false;
    // New frontal profiles re-enter the trusted, inexpensive dry constructor.
    // No copied room/BRIR is granted a source context by EQ-only reuse.
    if(request.rawHeadphoneEqEnabled&&request.destination==RenderDestination::headphones
        &&request.postEq.headphone.enabled&&request.postEq.headphone.frontalReferenceEnabled)return false;
    if(installed.configuration.spatialBypassed||request.spatialBypassed)return false; // Cheap PCM plan; never load dormant EQ files.
    if(installed.sceneGraph)
    {
        if(!installed||!request.fixedRmsGain||samePostEqSettings(installed.configuration,request)
            ||installed.outputBindings.size()!=routing.outputChannels.size()
            ||!std::equal(installed.outputBindings.begin(),installed.outputBindings.end(),routing.outputChannels.begin(),sameRenderedEndpoint))return false;
        auto previous=installed.configuration,next=request;
        previous.postEq={};next.postEq={};previous.rawHeadphoneEqEnabled=next.rawHeadphoneEqEnabled=false;
        previous.enabled=next.enabled=false;
        // Unified Scene compiles endpoint routing to identity; these derived
        // maps differ from the editable request without changing its field.
        previous.explicitOutputRouting=next.explicitOutputRouting=true;
        previous.roleManagedOutputs=next.roleManagedOutputs=true;
        previous.spatialToVirtual.clear();next.spatialToVirtual.clear();
        previous.virtualToHardware.clear();next.virtualToHardware.clear();
        return juce::JSON::toString(serialise(previous))==juce::JSON::toString(serialise(next));
    }
    const bool raw=installed.configuration.rawBrirPlayback||request.rawBrirPlayback;
    if(raw && (!installed.configuration.rawBrirPlayback || !request.rawBrirPlayback
        || !request.explicitOutputRouting || request.destination!=RenderDestination::headphones
        || !installed.hasGainEstimate || !installed.rawGainTransfer))return false;
    if(!installed||installed.outputBindings.size()!=routing.outputChannels.size())return false;
    // An unchanged Generate still reloads source files. Only final EQ and raw
    // Headphone level controls can reuse a room with canonical unscaled provenance.
    const bool gainChanged=raw && (installed.configuration.spatialAutoGain!=request.spatialAutoGain
        || installed.configuration.spatialGainTrimDb!=request.spatialGainTrimDb);
    if(samePostEqSettings(installed.configuration,request) && !gainChanged)return false;
    for(size_t i=0;i<routing.outputChannels.size();++i){const auto& a=installed.outputBindings[i];const auto& b=routing.outputChannels[i];
        if(a.role!=b.role||a.source!=b.source||a.speakerPosition!=b.speakerPosition)return false;}
    auto old=installed.configuration,next=request;old.postEq={};next.postEq={};old.enabled=next.enabled=false;
    if(raw)
    {
        old.rawHeadphoneEqEnabled=next.rawHeadphoneEqEnabled=false;
        old.spatialAutoGain=next.spatialAutoGain=false;
        old.spatialGainTrimDb=next.spatialGainTrimDb=0;
    }
    old.pluginStateBase64.clear();next.pluginStateBase64.clear();
    return juce::JSON::toString(serialise(old))==juce::JSON::toString(serialise(next));
}
SpatialGraphDesign redesignSpatialPostEq(const SpatialGraphDesign& installed,const SpatialConfiguration& request,
                                         const RoutingState& routing,const std::function<bool()>& cancelled)
{
    if(!canReuseSpatialRoom(installed,request,routing)){SpatialGraphDesign failed;failed.error="Room settings changed; regenerate the complete spatial graph.";return failed;}
    SpatialConfiguration checked;juce::String validation;
    if(!deserialise(serialise(request),checked,validation))
    {SpatialGraphDesign failed;failed.error=validation;return failed;}
    if(cancelled&&cancelled()){SpatialGraphDesign failed;failed.error="Spatial design superseded.";return failed;}
    auto result=installed;result.configuration=request;result.outputBindings=routing.outputChannels;
    const bool eqChanged=!samePostEqSettings(installed.configuration,request);
    if(eqChanged && !attachPostEq(result,cancelled))return result;
    if(installed.sceneGraph)
    {
        result.configuration.explicitOutputRouting=installed.configuration.explicitOutputRouting;
        result.configuration.roleManagedOutputs=installed.configuration.roleManagedOutputs;
        result.configuration.spatialToVirtual=installed.configuration.spatialToVirtual;
        result.configuration.virtualToHardware=installed.configuration.virtualToHardware;
        // Scene endpoint FIRs do not contain the headphone cascades. Reuse
        // conditioned BRIR/field coefficients; the normal install path still
        // prepares the new EQ, crossfade and combined Engine RMS calibration.
        result.report+="\nScene field reused; headphone correction updated without rebuilding source responses.\n";
        return result;
    }
    if(request.rawBrirPlayback)
    {
        // A trim/Auto Gain switch changes neither the unscaled transfer nor its
        // level estimate. Keep the installed EQ too: an inverse may read files.
        if(eqChanged)
        {
            const std::array<std::vector<PostEqBiquad>,2> ears=request.postEq.linked
                ?std::array<std::vector<PostEqBiquad>,2>{result.postEqFilters[0],result.postEqFilters[0]}
                :std::array<std::vector<PostEqBiquad>,2>{result.postEqFilters[1],result.postEqFilters[2]};
            const auto gain=estimateSpatialGain(result.upmix,result.binaural,result.matrixInputs,result.virtualChannels,
                                                ears,cancelled,*result.rawGainTransfer,true);
            if(!gain){result.error=gain.error;return result;}
            result.recommendedGainDb=gain.gainDb;
            result.estimatedPeakGainDb=juce::Decibels::gainToDecibels(gain.peakLinear,-180.0);
        }
        result.appliedGainDb=request.fixedRmsGain?0.0:(request.spatialAutoGain?result.recommendedGainDb:0.0)+request.spatialGainTrimDb;
        // Always scale the canonical transfer, never the already-scaled output.
        result.outputs=*result.rawGainTransfer;
        if(result.outputs.empty())result.outputs={{0,0,{1.0f}},{1,1,{1.0f}}};
        const auto scale=juce::Decibels::decibelsToGain((float)result.appliedGainDb);
        for(auto& path:result.outputs)for(auto& tap:path.taps)tap*=scale;
        const int reusedNote=result.report.indexOf("\nPrepared room matrices reused;");
        if(reusedNote>=0)result.report=result.report.substring(0,reusedNote);
        const int statusStart=result.report.indexOf("\nHeadphone EQ: ");
        if(statusStart>=0)
        {
            const int statusEnd=result.report.indexOf(statusStart,"\nAuto Gain matches ");
            result.report=result.report.substring(0,statusStart)+headphoneGainStatus(result)
                +(statusEnd>=0?result.report.substring(statusEnd):juce::String{});
        }
        else result.report+=headphoneGainStatus(result);
    }
    if(cancelled&&cancelled()){result.error="Spatial design superseded.";result.decoderReferenceFingerprint.clear();return result;}
    result.report+=eqChanged
        ?"\nPrepared room matrices reused; final EQ and its gain estimate updated.\n"
        :"\nPrepared room matrices reused; only output gain changed. EQ and level estimate retained.\n";
    return result;
}
bool validateMonoGraphAdmission(const SpatialGraphDesign& graph,juce::String& error)
{
    error.clear();const auto& c=graph.configuration;const auto& room=c.headphoneRoom;
    const auto fail=[&](const char* why){error=why;return false;};
    if(!c.spatialBypassed&&rendererUsesXtc(c)&&graph.physicalXtc&&graph.physicalXtc->monoProfile)
        return fail("Physical-field XTC mono correction needs an ordered ear-target stage; it cannot be applied before a multichannel field.");
    const bool requested=!c.spatialBypassed&&room.mode!=0&&room.generator.monoCorrection!=generation::MonoCorrectionMode::off;
    const bool parentPresent=std::any_of(graph.monoParentW4.begin(),graph.monoParentW4.end(),[](const auto& p){return !p.empty();});
    if(!requested)
    {
        if(graph.monoProfile||parentPresent||graph.monoReferenceGainLinear!=1.0)
            return fail("Orphan mono correction data is not an Off or bypass plan.");
        return true;
    }
    // The front pair is extracted before Mono/XTC. Authored channel numbers
    // can be sparse and the incoming decoder may supply a named BED instead.
    if(!graph.sceneGraph||!isVirtualStereoXtc(c)||!c.stereoXtc||c.stereoXtcTracking
       ||graph.trackedField||graph.trackedStereo||!c.rawBrirPlayback||c.inputCount<2||graph.matrixInputs<2
       ||graph.sceneSources!=stereoFrontSources(c.scene.sources.empty()?pcmScene(c.inputCount,c.directPcmSideSurround):c.scene.sources))
        return fail("Mono correction is supported only by fixed PCM2 virtual Stereo XTC; tracked, field and legacy plans must retain the previous processor.");
    if(!generation::valid(room.generator)||!graph.monoProfile||!graph.monoProfile->valid())
        return fail("The requested mono correction profile is missing or invalid; regenerate instead of playing linear XTC silently.");
    const auto& profile=*graph.monoProfile;
    if(profile.mode!=room.generator.monoCorrection||profile.quality!=room.generator.monoQuality
       ||profile.budgetMs!=room.generator.monoLatencyBudgetMs||profile.sampleRate!=48000.0)
        return fail("Mono correction mode, quality, exact latency allowance or sample rate does not match its prepared profile.");
    const auto length=graph.monoParentW4[0].size();
    if(length==0||length>32768)return fail("Mono correction requires its bounded original virtual C parent.");
    for(const auto& path:graph.monoParentW4)
    {
        if(path.size()!=length)return fail("Mono parent C paths have inconsistent lengths.");
        for(float sample:path)if(!std::isfinite(sample))return fail("Mono parent C contains a nonfinite coefficient.");
    }
    if(profile.parentFingerprint!=monoCorrectionParentFingerprint(graph.monoParentW4,1.0f,48000.0))
        return fail("Mono correction belongs to a different unscaled virtual C parent.");
    if(!std::isfinite(graph.monoReferenceGainLinear)||graph.monoReferenceGainLinear<=0
       ||(!room.matchReferenceLevel&&graph.monoReferenceGainLinear!=1.0))
        return fail("Mono comparison gain lineage is invalid or active while reference matching is Off.");
    return true;
}
bool SpatialGraph::prepare(SpatialGraphDesign candidate,int block,std::unique_ptr<MimoPluginHost> host,juce::String& error)
{
    if(!validateMonoGraphAdmission(candidate,error))return false;
    if(!validatePreparedDecoderReference(candidate.configuration,candidate.decoderReferenceFingerprint,error))return false;
    if(!admitFrontalPostEq(candidate,error))return false;
    if(!candidate.configuration.spatialBypassed&&candidate.configuration.destination==RenderDestination::headphones
            &&candidate.configuration.headphoneRoom.mode==1&&candidate.configuration.headphoneRoom.generator.centreAmount>0)
    {error="Positive centre treatment remains research-only; previous active filters are retained.";return false;}
    if(!candidate||candidate.outputBindings.size()!=(size_t)candidate.physicalOutputs||block<1||block>8192){error=candidate.error.isNotEmpty()?candidate.error:"Invalid spatial block capacity.";return false;}
    if(candidate.sceneGraph)
    {
        if(!candidate.outputFilters||!sceneEndpointIdentity(candidate.configuration,*candidate.outputFilters,candidate.physicalOutputs))
        {error="A Scene plan must own its complete endpoint transfer. Regenerate nonidentity output routing.";return false;}
        if(host){error="Native Scene renderer does not accept a legacy input plugin.";return false;}
        auto runtime=std::make_unique<SceneRuntime>();
        const auto& config=candidate.configuration;
        const auto metadataTarget=!config.stereoListening
            &&(config.destination==RenderDestination::headphones||rendererUsesXtc(config))
            ?avr::DolbyRenderTarget::directBinaural:avr::DolbyRenderTarget::speakers;
        if(usesModelledBrir(candidate.configuration)&&!candidate.trackedField)
        {error="Tracked BRIR coefficients are missing. Regenerate this renderer before playback.";return false;}
        if(!config.spatialBypassed&&config.stereoXtcTracking&&!candidate.trackedStereo)
        {error="Missing pose-adaptive Stereo XTC model; prepare this Renderer again.";return false;}
        if(!measuredYawMatches(candidate)){error="Missing or inconsistent measured yaw plan.";return false;}
        HeadTurnBank turns;
        if(candidate.measuredYaw)
        {
            turns=headTurnBank(candidate.measuredYaw->bank);
            if(!headTurnFits(turns,block))
            {error=HeadTurnLength{std::max(1,turns.ports-1),turns.poses,turns.longest}.text();return false;}
        }
        const bool physicalLayout=!config.spatialBypassed&&!config.stereoListening&&config.destination==RenderDestination::speakers&&!rendererUsesXtc(config);
        if(!runtime->prepare(candidate.sceneSources,candidate.sceneBasis,candidate.matrixInputs,candidate.physicalOutputs,block,candidate.outputs,error,metadataTarget,candidate.trackedField,candidate.trackedEars,config.spatialBypassed,config.stereoListening&&!config.spatialBypassed,candidate.trackedStereo,candidate.monoProfile,candidate.measuredYaw,
            physicalLayout?std::span<const OutputChannelConfig>(candidate.outputBindings):std::span<const OutputChannelConfig>{}))return false;
        constexpr size_t memoryLimit=sceneMemoryLimit;size_t parentBytes=turns.samples*sizeof(float);
        for(const auto& path:candidate.monoParentW4)
        {if(path.capacity()>(memoryLimit-parentBytes)/sizeof(float)){error="Retained mono parent storage exceeds 192 MiB.";return false;}parentBytes+=path.capacity()*sizeof(float);}
        // SceneRuntime already counts profile/delta and its processing storage.
        const auto rendererBytes=runtime->memoryBytes();
        if(rendererBytes>memoryLimit-parentBytes)
        {
            error=juce::String::fromUTF8("필터를 적용할 메모리가 부족합니다. 공간 렌더러 ")
                +juce::String((double)rendererBytes/(1024*1024),1)+juce::String::fromUTF8(candidate.measuredYaw?" MiB, 각도별 응답 ":" MiB, 보관한 모노 필터 ")
                +juce::String((double)parentBytes/(1024*1024),1)+juce::String::fromUTF8(" MiB (합계 한도 192 MiB).");
            return false;
        }
        auto prepared=std::make_shared<PreparedOutputMatrices>();
        if(!prepared->prepare(candidate.configuration,candidate.physicalOutputs,block,error,{},candidate.outputFilters))return false;
        outputMatrices=std::move(prepared);candidate.outputFilters=outputMatrices->filters();
        physical.setSize(candidate.physicalOutputs,block);physical.clear();
        virtualBus.setSize(candidate.virtualChannels,block);virtualBus.clear();
        earOutputs=config.destination==RenderDestination::headphones?sceneEarOutputs(config,candidate.outputBindings):std::array<int,2>{-1,-1};
        for(int o=0;o<candidate.physicalOutputs;++o)
        {
            const int ear=o==earOutputs[0]?0:o==earOutputs[1]?1:-1;
            const int bank=candidate.configuration.postEq.linked?0:ear+1;
            if(ear>=0){if(!postEq[(size_t)o].prepare(candidate.postEqFilters[(size_t)bank],error))return false;}
            else if(!postEq[(size_t)o].prepare({},error))return false;
        }
        description=std::move(candidate);blockCapacity=block;sceneRuntime=std::move(runtime);
        latency=sceneRuntime->latencySamples()+description.referenceDelaySamples;warmup=sceneRuntime->warmupSamples();
        stages={};stages[0].state=stages[2].state=4; // Included in the compiled Scene; not independently timed.
        stages[3].state=description.configuration.rawHeadphoneEqEnabled
            &&description.configuration.postEq.enabled&&description.configuration.destination==RenderDestination::headphones?4:0;
        stages[1].latencySamples=displayedLatencySamples();peakMonitor.requestReset();fault=false;error.clear();return true;
    }
    sceneRuntime.reset();
    if(candidate.configuration.explicitOutputRouting)
    {
        SpatialConfiguration checked;
        if(!deserialise(serialise(candidate.configuration),checked,error))return false;
        auto prepared = std::make_shared<PreparedOutputMatrices>();
        if(!prepared->prepare(checked,candidate.physicalOutputs,block,error,{},candidate.outputFilters))return false;
        candidate.outputFilters=prepared->filters();
        outputMatrices=std::move(prepared);
    }
    else outputMatrices.reset();
    if(usesUpmixPlugin(candidate.configuration)!=bool(host)){error="Plugin preparation does not match this graph.";return false;}
    if(candidate.configuration.rendererMode!=RendererMode::legacy)
        for(const auto& route:candidate.upmix)
            if(route.input<0||route.input>=candidate.configuration.inputCount||route.output<0
                ||route.output>=candidate.virtualChannels||route.taps.size()!=1||!std::isfinite(route.taps[0]))
            {error="Renderer Scene mapping must contain finite direct source routes.";return false;}
    if(host&&host->outputCount()!=candidate.matrixInputs){error="Plugin output count differs from the matrix.";return false;}
    if(host && host->inputCount()!=candidate.configuration.pluginInputChannels){error="Plugin input count differs from the input router.";return false;}
    pluginInputRoutes.clear();
    if(host)
    {
        const auto& c=candidate.configuration;
        if(c.pluginInputRoutingExplicit)
        {
            for(const auto& r:c.pluginInputRoutes)
            {
                if(r.input<0||r.input>=16||r.output<0||r.output>=32||!std::isfinite(r.gain)||std::abs(r.gain)>4){error="Invalid plugin input route.";return false;}
                if(r.input<c.inputCount&&r.output<host->inputCount())pluginInputRoutes.push_back(r);
            }
        }
        else for(int i=0;i<std::min(c.inputCount,host->inputCount());++i)pluginInputRoutes.push_back({i,i,1.0f});
        pluginInput.setSize(host->inputCount(),block);pluginInput.clear();
    }
    directSpeakers=directSpeakerMode(candidate.configuration);
    // Raw archives may retain dormant EQ; only the explicit raw gate activates it.
    if(candidate.configuration.rawBrirPlayback&&!effectiveHeadphoneEq(candidate.configuration))candidate.postEqFilters={};
    if(!validatePostEqFilters(candidate.postEqFilters,error))return false;
    std::string e;
    if(candidate.configuration.rawBrirPlayback && candidate.configuration.rendererMode==RendererMode::legacy)
    {
        PreparedBusStage::Design bus;
        bus.inputChannels=maximumProcessorInputChannels;
        bus.outputChannels=candidate.virtualChannels;
        if(host)
        {
            bus.mode=PreparedBusStage::Mode::plugin;
            bus.pluginInputChannels=host->inputCount();
            bus.pluginOutputChannels=host->outputCount();
            for(const auto& route:pluginInputRoutes)
                bus.beforePlugin.push_back({route.input,route.output,{route.gain}});
            bus.afterPlugin=candidate.upmix;
        }
        else
        {
            bus.mode=PreparedBusStage::Mode::routingOnly;
            bus.routes=candidate.upmix;
        }
        if(!inputBus.prepare(std::move(bus),block,std::move(host),e))
        {error=juce::String::fromUTF8("BUS1 입력\n")+matrixFirStageError(e);return false;}
    }
    if((!candidate.configuration.rawBrirPlayback
            &&!upmix.prepare(candidate.matrixInputs,candidate.virtualChannels,block,candidate.upmix,e))
        ||!binaural.prepare(candidate.virtualChannels,4,block,candidate.binaural,e)
        ||!outputMatrix.prepare(directSpeakers?candidate.virtualChannels:4,candidate.physicalOutputs,block,candidate.outputs,e)){error=juce::String(e);return false;}
    for(int o=0;o<candidate.physicalOutputs;++o)
    {
        const auto& binding=candidate.outputBindings[(size_t)o];int bank=0;
        const bool explicitRouting=candidate.configuration.rawBrirPlayback&&candidate.configuration.explicitOutputRouting;
        if(!candidate.configuration.postEq.linked)
        {
            if(explicitRouting)bank=o<2?o+1:0;
            else if(candidate.configuration.rawBrirPlayback
                &&candidate.configuration.destination==RenderDestination::headphones
                &&candidate.configuration.headphoneRoom.mode!=0)
            {
                // H*C mixes both input ears into each final ear. Its input index
                // cannot select headphone compensation; use the output binding.
                if(binding.role==OutputRole::headphone)
                {const auto mask=outputSourceInputMask(binding.source);bank=mask==1?1:mask==2?2:0;}
                else if(binding.role==OutputRole::speaker)
                    bank=binding.speakerPosition=="FL"?1:binding.speakerPosition=="FR"?2:0;
            }
            else if(candidate.configuration.rawBrirPlayback||candidate.configuration.destination==RenderDestination::headphones)
            {for(const auto& path:candidate.outputs)if(path.output==o&&(path.input==0||path.input==1)){bank=path.input+1;break;}}
            else if(binding.speakerPosition.endsWith("L"))bank=1;
            else if(binding.speakerPosition.endsWith("R"))bank=2;
        }
        const std::vector<PostEqBiquad> empty;
        const bool skip=explicitRouting?o>=2:(binding.role==OutputRole::lfe||binding.role==OutputRole::tr);
        if(!postEq[(size_t)o].prepare(skip?empty:candidate.postEqFilters[(size_t)bank],error))return false;
    }
    // Output ear identity belongs to the destination binding. An H*C matrix has
    // both input ears in EVERY output row, so path.input is not an ear selector.
    earOutputs={{-1,-1}};
    if(candidate.configuration.rawBrirPlayback)
    {
        if(candidate.configuration.explicitOutputRouting)earOutputs={{0,1}};
        else
        {
            const bool phones=std::any_of(candidate.outputBindings.begin(),candidate.outputBindings.end(),
                [](const auto& b){return b.role==OutputRole::headphone;});
            for(int o=0;o<candidate.physicalOutputs;++o)
            {
                const auto& b=candidate.outputBindings[(size_t)o];
                if(phones&&b.role==OutputRole::headphone)
                {const auto mask=outputSourceInputMask(b.source);if(mask==1)earOutputs[0]=o;else if(mask==2)earOutputs[1]=o;}
                else if(!phones&&b.role==OutputRole::speaker)
                {if(b.speakerPosition=="FL")earOutputs[0]=o;else if(b.speakerPosition=="FR")earOutputs[1]=o;}
            }
        }
    }
    monitoredOutputs.fill(false);
    if(candidate.configuration.rawBrirPlayback)
        for(const auto& path:candidate.outputs)
            if(path.input>=0&&path.input<2&&path.output>=0&&path.output<candidate.physicalOutputs
                &&(candidate.configuration.explicitOutputRouting
                   ||(candidate.outputBindings[(size_t)path.output].role!=OutputRole::lfe
                      &&candidate.outputBindings[(size_t)path.output].role!=OutputRole::tr)))
                monitoredOutputs[(size_t)path.output]=true;
    peakMonitor.requestReset();
    plugin=std::move(host);description=std::move(candidate);blockCapacity=block;
    pluginOutput.setSize(description.matrixInputs,block);virtualBus.setSize(description.virtualChannels,block);earBus.setSize(4,block);physical.setSize(description.physicalOutputs,block);
    // A matrix containing only direct (one-tap) routes has no partition delay.
    // Derive graph timing from the prepared stages instead of charging 256
    // samples for every matrix, including empty routing stages.
    const int inputLatency=description.configuration.rawBrirPlayback?inputBus.latencySamples():upmix.latencySamples();
    const int matrixLatency=inputLatency
        +(directSpeakers?0:binaural.latencySamples())+outputMatrix.latencySamples();
    latency=matrixLatency+description.referenceDelaySamples+(plugin?plugin->latencySamples():0);
    stages={};
    stages[0].latencySamples=inputLatency+(plugin?plugin->latencySamples():0);
    stages[1].latencySamples=(directSpeakers?0:binaural.latencySamples())+description.targetReferenceSamples.processing
        +description.targetReferenceSamples.brirLead;
    stages[2].latencySamples=outputMatrix.latencySamples()+description.roomReferenceSamples;
    // Exact older archives predate the stage split; preserve their total.
    stages[2].latencySamples+=description.referenceDelaySamples-description.targetReferenceSamples.processing-description.roomReferenceSamples;
    if(latency<0||latency>131072){error="Spatial reference latency exceeds 131072 samples.";return false;}
    upmixDryDelay.setSize(maximumProcessorInputChannels,inputLatency+1);upmixDryDelay.clear();
    upmixDryPosition=0;upmixBypassRequested.store(description.configuration.upmixBypassed);
    upmixDryMix=description.configuration.upmixBypassed?1.0f:0.0f;
    size_t gainCacheBytes=0;
    if(description.rawGainTransfer)for(const auto& path:*description.rawGainTransfer)
        gainCacheBytes+=path.taps.size()*sizeof(float);
    const auto memory=[&]{const auto r=inputBus.diagnostics();return upmix.resources().allocatedBytes
        +r.firstMatrix.allocatedBytes+r.secondMatrix.allocatedBytes+binaural.resources().allocatedBytes+outputMatrix.resources().allocatedBytes
        +(size_t)upmixDryDelay.getNumChannels()*upmixDryDelay.getNumSamples()*sizeof(float)+gainCacheBytes;};
    if(memory()>192u*1024u*1024u && description.rawGainTransfer)
    {
        description.rawGainTransfer.reset();gainCacheBytes=0;
        description.report+="\nEQ-only cache omitted to retain the existing convolution memory budget.\n";
    }
    if(memory()>192u*1024u*1024u)
    {
        upmix.disableMulticore();inputBus.disableMulticore();binaural.disableMulticore();outputMatrix.disableMulticore();
    }
    if(memory()>192u*1024u*1024u){error="Combined spatial convolution storage exceeds 192 MiB.";return false;}
    const auto inputResources=inputBus.diagnostics();
    auxiliaryDelay.setSize(maximumProcessorInputChannels,latency+1);auxiliaryDelay.clear();auxiliaryPosition=0;
    delayedInputs.setSize(maximumProcessorInputChannels,block);delayedInputs.clear();
    warmup=matrixLatency+upmix.resources().longestImpulse
        +inputResources.firstMatrix.longestImpulse+inputResources.secondMatrix.longestImpulse
        +(directSpeakers?0:binaural.resources().longestImpulse)
        +outputMatrix.resources().longestImpulse+(plugin?plugin->latencySamples():0);
    fault=false;error.clear();return true;
}
bool SpatialGraph::process(const juce::AudioBuffer<float>& source,int samples,const avr::Frame* external) noexcept
{
    if(samples<0||samples>blockCapacity||source.getNumSamples()<samples)return false;
    for(int o=0;o<physical.getNumChannels();++o)physical.clear(o,0,samples);
    if(fault)return false;
    if(sceneRuntime)
    {
        const auto start=juce::Time::getMillisecondCounterHiRes();
        const auto epoch=sceneRuntime->inputEpochRevision();
        bool ok=sceneRuntime->process(source,physical,samples,external);
        if(epoch!=sceneRuntime->inputEpochRevision())for(auto& eq:postEq)eq.reset();
        if(ok)for(int o=0;o<physical.getNumChannels();++o)if(!postEq[(size_t)o].process(physical.getWritePointer(o),samples)){ok=false;break;}
        RuntimePeakBlock peak;for(int o=0;o<physical.getNumChannels();++o)for(int n=0;n<samples;++n)peak.observe(physical.getSample(o,n));
        peakMonitor.publish(peak,samples/48000.0,juce::Time::getMillisecondCounter());
        stages[1].state=ok?1:3;stages[1].processMs=juce::Time::getMillisecondCounterHiRes()-start;stages[1].peakDb=juce::Decibels::gainToDecibels(peak.peak,-160.f);
        if(!ok){physical.clear();fault=true;}return ok;
    }
    if(external)return false; // Encoded-object input requires the prepared Work B Scene.
    const juce::AudioBuffer<float>* input=&source;
    bool ok=true;
    auto stageStart=juce::Time::getMillisecondCounterHiRes();
    auto recordStage=[&](int index,const juce::AudioBuffer<float>& buffer,bool active)
    {
        const auto now=juce::Time::getMillisecondCounterHiRes();
        auto& stage=stages[(size_t)index];stage.processMs=now-stageStart;
        stage.state=!ok?3:active?1:0;
        float peak=0;for(int c=0;c<buffer.getNumChannels();++c)peak=std::max(peak,buffer.getMagnitude(c,0,samples));
        stage.peakDb=juce::Decibels::gainToDecibels(peak,-160.0f);stageStart=juce::Time::getMillisecondCounterHiRes();
    };
    if(description.configuration.rendererMode!=RendererMode::legacy)
    {
        // BED/object ingress: decode upstream, then map immutable source routes
        // into the Scene. This is a bounded gain map, not a separate Upmix DSP.
        for(int c=0;c<virtualBus.getNumChannels();++c)virtualBus.clear(c,0,samples);
        for(const auto& route:description.upmix)
            if(route.input<source.getNumChannels())
                virtualBus.addFrom(route.output,0,source,route.input,0,samples,route.taps[0]);
    }
    else if(description.configuration.rawBrirPlayback)
    {
        for(int i=0;i<maximumProcessorInputChannels;++i)
            inputPointers[(size_t)i]=i<source.getNumChannels()?source.getReadPointer(i):nullptr;
        ok=inputBus.process(inputPointers.data(),maximumProcessorInputChannels,
                            virtualBus.getArrayOfWritePointers(),description.virtualChannels,samples);
    }
    else if(plugin)
    {
        for(int c=0;c<pluginInput.getNumChannels();++c)pluginInput.clear(c,0,samples);
        for(const auto& route:pluginInputRoutes)
            if(route.input<source.getNumChannels())pluginInput.addFrom(route.output,0,source,route.input,0,samples,route.gain);
        if(!plugin->process(pluginInput,pluginOutput,samples)){fault=true;return false;}
        input=&pluginOutput;
    }
    if(ok&&!description.configuration.rawBrirPlayback)
    {
        for(int i=0;i<description.matrixInputs;++i)inputPointers[(size_t)i]=i<input->getNumChannels()?input->getReadPointer(i):nullptr;
        ok=upmix.process(inputPointers.data(),description.matrixInputs,
                         virtualBus.getArrayOfWritePointers(),description.virtualChannels,samples);
    }
    if(ok && description.configuration.rawBrirPlayback && description.configuration.rendererMode==RendererMode::legacy)
    {
        const float target=upmixBypassRequested.load()?1.0f:0.0f;
        const int ring=upmixDryDelay.getNumSamples();
        // Keep the wet input stage running so its FIR/VST history is never lost.
        // Dry input retains that stage's latency; no transport read-head jump.
        for(int n=0;n<samples;++n)
        {
            for(int c=0;c<maximumProcessorInputChannels;++c)
                upmixDryDelay.setSample(c,upmixDryPosition,c<source.getNumChannels()&&c<description.configuration.inputCount?source.getSample(c,n):0.0f);
            const int read=(upmixDryPosition+1)%ring;
            upmixDryMix+=juce::jlimit(-1.0f/2400,1.0f/2400,target-upmixDryMix);
            for(int c=0;c<virtualBus.getNumChannels();++c)
            {
                const auto dry=c<maximumProcessorInputChannels?upmixDryDelay.getSample(c,read):0.0f;
                virtualBus.setSample(c,n,virtualBus.getSample(c,n)*(1-upmixDryMix)+dry*upmixDryMix);
            }
            upmixDryPosition=read;
        }
    }
    recordStage(0,virtualBus,true);
    if(ok&&!directSpeakers)ok=binaural.process(virtualBus.getArrayOfReadPointers(),description.virtualChannels,earBus.getArrayOfWritePointers(),4,samples);
    recordStage(1,directSpeakers?virtualBus:earBus,!directSpeakers&&!description.binaural.empty());
    if(ok)ok=outputMatrix.process(directSpeakers?virtualBus.getArrayOfReadPointers():earBus.getArrayOfReadPointers(),directSpeakers?description.virtualChannels:4,physical.getArrayOfWritePointers(),description.physicalOutputs,samples);
    recordStage(2,physical,!description.outputs.empty());
    bool invalidEq=false;
    if(ok)for(int o=0;o<description.physicalOutputs;++o)
        if(!postEq[(size_t)o].process(physical.getWritePointer(o),samples)){ok=false;invalidEq=true;break;}
    recordStage(3,physical,description.configuration.postEq.enabled&&(!description.configuration.rawBrirPlayback||effectiveHeadphoneEq(description.configuration)));
    if(description.configuration.rawBrirPlayback&&samples>0)
    {
        RuntimePeakBlock peak;
        for(int o=0;o<description.physicalOutputs;++o)if(monitoredOutputs[(size_t)o])
            for(int n=0;n<samples;++n)peak.observe(physical.getSample(o,n));
        if(invalidEq)++peak.nonFiniteSamples;
        peakMonitor.publish(peak,samples/48000.0,juce::Time::getMillisecondCounter());
    }
    if(ok)
    {
        const int ring=auxiliaryDelay.getNumSamples();
        for(int n=0;n<samples;++n)
        {
            for(int c=0;c<maximumProcessorInputChannels;++c)auxiliaryDelay.setSample(c,auxiliaryPosition,c<source.getNumChannels()?source.getSample(c,n):0.0f);
            const int read=(auxiliaryPosition+1)%ring;
            for(int c=0;c<maximumProcessorInputChannels;++c)
                delayedInputs.setSample(c,n,auxiliaryDelay.getSample(c,read));
            for(int o=0;o<description.physicalOutputs;++o)
            {
                if(description.configuration.rawBrirPlayback&&description.configuration.explicitOutputRouting)break;
                const auto& binding=description.outputBindings[(size_t)o];
                if(binding.role!=OutputRole::lfe&&binding.role!=OutputRole::tr)continue;
                float sum=0;for(int c=0;c<maximumProcessorInputChannels;++c)if(outputSourceIncludesProgramBus(binding.source,c))sum+=auxiliaryDelay.getSample(c,read);
                physical.setSample(o,n,sum);
            }
            auxiliaryPosition=read;
        }
    }
    if(!ok){fault=true;for(int o=0;o<physical.getNumChannels();++o)physical.clear(o,0,samples);}return ok;
}
bool SpatialGraph::matchesOutputs(const std::vector<OutputChannelConfig>& outputs) const noexcept
{
    if(outputs.size()!=description.outputBindings.size())return false;
    if(description.sceneGraph)return std::equal(outputs.begin(),outputs.end(),description.outputBindings.begin(),sameRenderedEndpoint);
    if(description.configuration.rawBrirPlayback&&description.configuration.explicitOutputRouting)return true;
    for(size_t i=0;i<outputs.size();++i){const auto&a=outputs[i];const auto&b=description.outputBindings[i];
        if(a.role!=b.role||a.speakerPosition!=b.speakerPosition||a.source!=b.source)return false;}
    return true;
}
void SpatialGraph::reset(){if(sceneRuntime)sceneRuntime->reset();upmixDryDelay.clear();upmixDryPosition=0;upmixDryMix=upmixBypassRequested.load()?1.0f:0.0f;for(auto& eq:postEq)eq.reset();upmix.reset();inputBus.reset();binaural.reset();outputMatrix.reset();if(plugin)plugin->reset();if(outputMatrices)outputMatrices->reset();pluginInput.clear();virtualBus.clear();earBus.clear();physical.clear();auxiliaryDelay.clear();delayedInputs.clear();auxiliaryPosition=0;fault=false;}
}
