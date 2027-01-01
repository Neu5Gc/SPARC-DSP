#include "SpatialGraph.h"
#include "Spatialization/OmniRoom.h"
#include "RendererOutputComposition.h"
#include "PreparedBrirSourceCache.h"
#include "Spatialization/ResponseDefaults.h"
#include "Spatialization/DirectionalField.h"
#include "Spatialization/SpatialSharedHrtf.h"
#include "Spatialization/SpatialOutputRouting.h"
#include "Spatialization/SpatialPreparationAnalysis.h"
#include "Xtc/SharedDummyHead/SharedDummyHeadSofaSource.h"
#include "Xtc/Design/FilterDesignTypes.h"
#include <juce_cryptography/juce_cryptography.h>
#include <map>

namespace xtc::spatial
{
namespace
{
using Paths=std::vector<MimoConvolver::Path>;
using Matrix=std::map<std::pair<int,int>,std::vector<float>>;
std::shared_ptr<const LearnedHrtfModel> selectedHrtfModel(const SpatialConfiguration& c)
{
    if(!c.learnedHrtfEnabled)return {};
    const auto loaded=LearnedHrtfModel::load(c.learnedHrtfFile.toStdString());
    if(!loaded)throw std::runtime_error(loaded.error);
    const auto& bytes=loaded.model->encodedBytes();
    if(juce::SHA256(bytes.data(),bytes.size()).toHexString()!=c.learnedHrtfSha256)
        throw std::runtime_error("The selected learned HRTF model changed; import it again before preparing filters.");
    return loaded.model;
}
void add(Matrix& matrix,int in,int out,const std::vector<float>& taps,double gain)
{
    if(gain==0||taps.empty())return;auto& h=matrix[{out,in}];h.resize(std::max(h.size(),taps.size()),0);
    for(size_t n=0;n<taps.size();++n)h[n]+=(float)(taps[n]*gain);
}
Paths flatten(Matrix matrix)
{
    Paths result;for(auto& [key,h]:matrix)
    {
        while(h.size()>1&&h.back()==0)h.pop_back();
        if(std::any_of(h.begin(),h.end(),[](float x){return x!=0;}))result.push_back({key.second,key.first,std::move(h)});
    }
    return result;
}
Paths compose(const Paths& first,const Paths& second,const std::function<bool()>& cancel)
{
    Paths result;juce::String error;OutputMatrixFilters filters{first,second};
    if(!composeRendererOutputs(filters,result,error,cancel))throw std::runtime_error(error.toStdString());return result;
}
std::vector<float> cascadeImpulse(double frequency,bool highpass)
{
    // Causal fourth-order Linkwitz-Riley. Both branches use the same pole pair;
    // LP+HP is unity magnitude with an all-pass phase, not a delayed raw bypass.
    const auto q=highpass?juce::dsp::IIR::Coefficients<double>::makeHighPass(48000,frequency,1/std::sqrt(2.))
                         :juce::dsp::IIR::Coefficients<double>::makeLowPass(48000,frequency,1/std::sqrt(2.));
    const auto* a=q->getRawCoefficients();std::array<std::array<double,2>,2> state{};
    std::vector<float> result((size_t)std::clamp((int)std::ceil(240000/frequency),64,48000));
    for(size_t n=0;n<result.size();++n)
    {
        double x=n==0?1:0;
        for(auto& z:state){const double y=a[0]*x+z[0];z[0]=a[1]*x-a[3]*y+z[1];z[1]=a[2]*x-a[4]*y;x=y;}
        result[n]=(float)x;
    }
    return result;
}
SpeakerDirection outputDirection(const OutputChannelConfig& o,int index)
{
    const auto catalogue=channelCatalogue();const int named=findChannel(catalogue,o.speakerPosition.toStdString());
    SpeakerDirection d{(o.endpoint.id.isEmpty()?"output-"+juce::String(index+1):o.endpoint.id).toStdString(),o.speakerPosition.toStdString()};
    if(o.endpoint.positioned){d.azimuthDegrees=o.endpoint.azimuth;d.elevationDegrees=o.endpoint.elevation;d.distanceMetres=o.endpoint.distance;}
    else if(named>=0){const auto id=d.id;d=catalogue.channels[(size_t)named];d.id=id;d.isLfe=false;}
    else throw std::runtime_error("A speaker needs an explicit position or a known position preset.");
    return d;
}
// Fit off-ring directions only from supported SOFA anchors. Never label a
// 45-degree or overhead estimate as a measured response.
Paths listeningDecoder(const SpatialLayout& layout,double spacing,juce::String& report,
                       const std::function<bool()>& cancel)
{
    SpatialSharedHrtfSettings settings;
    settings.earSpacingCm=spacing;
    settings.commonDistanceMetres=1;
    auto anchors=layout;
    std::erase_if(anchors.channels,[](const auto& ch){
        const auto e=ch.elevationDegrees;
        return ch.isLfe||(e!=-30&&e!=0&&e!=30);
    });
    const bool interpolate=std::any_of(layout.channels.begin(),layout.channels.end(),[](const auto& ch){
        const auto e=ch.elevationDegrees;
        return !ch.isLfe&&e!=-30&&e!=0&&e!=30;
    });
    if(interpolate)
    {
        anchors=makeLayout(LayoutKind::combined);
        std::erase_if(anchors.channels,[](const auto& ch){return ch.isLfe||ch.elevationDegrees>30;});
    }
    auto bank=buildSpatialSharedHrtfs(anchors,settings,cancel);
    if(!bank)throw std::runtime_error(bank.error.toStdString());
    ContinuousHrtfField::Build model;
    if(interpolate)
    {
        ContinuousHrtfField::Settings params;
        params.earSpacingCm=spacing;
        model=ContinuousHrtfField::create(bank.responses,params,cancel);
        if(!model)throw std::runtime_error(model.error.toStdString());
        report+=model.field->summary();
    }
    Paths decode;
    for(int i=0;i<int(layout.channels.size());++i)
    {
        const auto& ch=layout.channels[i];
        if(ch.isLfe)continue;
        if(interpolate)
        {
            auto h=model.field->query(ch.azimuthDegrees,ch.elevationDegrees);
            if(!h)throw std::runtime_error(h.error.toStdString());
            for(int ear=0;ear<2;++ear)decode.push_back({i,ear,std::move(h.response.ears[ear])});
        }
        else
        {
            const auto index=findChannel(anchors,ch.id);
            for(int ear=0;ear<2;++ear)decode.push_back({i,ear,bank.responses.at(index).ears[ear]});
        }
    }
    return decode;
}
Paths stereoIdentity(){return {{0,0,{1}},{1,1,{1}}};}
}
SpatialGraphDesign designUnifiedSceneGraph(const SpatialConfiguration& request,const RoutingState& routing,
    const std::function<bool()>& cancel,std::shared_ptr<const RmsFirBank> physicalXtc,std::shared_ptr<const PreparedBrirSourceCache> sourceCache)
{
    SpatialGraphDesign result;result.configuration=request;result.outputBindings=routing.outputChannels;result.sceneGraph=true;
    const auto decoderPolicy=perceptualFieldPreparationPolicy(request);
    auto& c=result.configuration;
    try
    {
        auto check=[&]{if(cancel&&cancel())throw std::runtime_error("Scene generation superseded.");};check();
        SpatialConfiguration validated;juce::String error;
        if(!deserialise(serialise(request),validated,error))throw std::runtime_error(error.toStdString());
        const bool monoRequested=!c.spatialBypassed&&c.headphoneRoom.mode!=0
            &&c.headphoneRoom.generator.monoCorrection!=generation::MonoCorrectionMode::off;
        if(monoRequested&&(!isVirtualStereoXtc(c)||!c.stereoXtc||c.stereoXtcTracking))
            throw std::runtime_error("Mono correction requires fixed virtual Stereo XTC. Tracking and multichannel fields cannot silently omit or reorder this stage.");
        if(!c.spatialBypassed&&rendererUsesXtc(c)&&physicalXtc&&physicalXtc->monoProfile)
            throw std::runtime_error("Physical-field mono correction needs a separate ear-target boundary; this renderer cannot replace it with input processing.");
        if(routing.outputChannels.empty()||routing.outputChannels.size()>32)throw std::runtime_error("Scene rendering requires 1..32 output endpoints.");
        for(const auto& o:routing.outputChannels)if(!validSceneEndpoint(o.endpoint))throw std::runtime_error("Invalid output geometry or Scene allocation.");
        result.matrixInputs=c.inputCount;result.physicalOutputs=(int)routing.outputChannels.size();
        if(c.spatialBypassed)
        {
            // No BRIR/source-file access, panning, bass redistribution or spatial
            // makeup. Headphone compensation and downstream output RC are independent.
            result.sceneSources=spatialBypassSources(c);
            result.sceneBasis={"pcm-bypass","PCM channel identities",{}};
            for(size_t i=0;i<result.sceneSources.size();++i)
            {
                result.sceneBasis.channels.push_back(sceneDirection(result.sceneSources[i]));
                result.upmix.push_back({(int)i,(int)i,{1}});
            }
            result.virtualChannels=(int)result.sceneBasis.channels.size();
            auto identity=std::make_shared<OutputMatrixFilters>();
            c.explicitOutputRouting=true;c.roleManagedOutputs=true;c.spatialToVirtual.clear();c.virtualToHardware.clear();
            for(int out=0;out<result.physicalOutputs;++out)
            {
                const auto id=spatialBypassOutputIdentity(routing.outputChannels[(size_t)out]);
                const int in=id.isEmpty()?-1:findChannel(result.sceneBasis,id.toStdString());
                if(in>=0)result.outputs.push_back({in,out,{1}});
                c.spatialToVirtual.push_back({out,out,1});c.virtualToHardware.push_back({out,out,1});
                identity->c.push_back({out,out,{1}});identity->d.push_back({out,out,{1}});
            }
            if(result.outputs.empty())throw std::runtime_error("Spatial bypass: assign matching PCM speaker identities or HPL/HPR headphone outputs.");
            result.outputFilters=identity;
            auto eq=c.postEq;
            eq.enabled=c.rawHeadphoneEqEnabled&&c.destination==RenderDestination::headphones
                &&std::any_of(routing.outputChannels.begin(),routing.outputChannels.end(),[](const auto& o){return o.role==OutputRole::headphone;});
            auto preparedEq=designSpatialPostEq(eq,true,cancel,c.inputCount==2?PostEqSourceContext::dryStereoHeadphones:PostEqSourceContext::unknown);
            if(!preparedEq)throw std::runtime_error(preparedEq.error.toStdString());
            result.postEqFilters=std::move(preparedEq.filters);
            result.report="Spatial BYPASS: named PCM channels -> matching speaker outputs; headphones receive FL/FR only, with independently enabled Headphone EQ. Unmatched channels are silent, never downmixed. LFE -> SUB only; TR/Custom are inactive. Input volume/mute and output RC/protection remain active. BRIR, HRTF, tracking, XTC, bass redistribution and spatial makeup are bypassed. Object input is muted; select PCM in Windows or another PCM source. Stored Spatial settings are retained.\n";
            result.report+="\nPost EQ:\n"+preparedEq.report;
            result.report+=decoderPolicy.inactiveReason;check();return result;
        }
        auto sourceEq=c.postEq;sourceEq.enabled=c.rawHeadphoneEqEnabled&&c.destination==RenderDestination::headphones;
        if(!validatePostEqSourceContext(sourceEq,PostEqSourceContext::unknown,error))throw std::runtime_error(error.toStdString());
        result.sceneSources=c.scene.sources.empty()?pcmScene(c.inputCount,c.directPcmSideSurround):c.scene.sources;
        if(c.rendererMode==RendererMode::direct&&!c.stereoListening){c.destination=RenderDestination::speakers;c.speakerXtcEnabled=false;c.field.enabled=false;c.headphoneRoom.mode=0;}
        const bool ears=c.destination==RenderDestination::headphones||rendererUsesXtc(c)||c.stereoListening;
        const bool plainStereo=c.stereoListening;
        const bool virtualXtc=isVirtualXtc(c);
        std::vector<int> speakers,subs,tr,phoneLeft,phoneRight;
        for(int i=0;i<result.physicalOutputs;++i)
        {
            const auto& o=routing.outputChannels[(size_t)i];
            if(o.role==OutputRole::speaker&&(o.endpoint.positioned||o.speakerPosition.isNotEmpty()))speakers.push_back(i);
            if(o.role==OutputRole::lfe)subs.push_back(i);
            if(o.role==OutputRole::tr)tr.push_back(i);
            if(o.role==OutputRole::headphone){if(o.speakerPosition=="HPL")phoneLeft.push_back(i);if(o.speakerPosition=="HPR")phoneRight.push_back(i);}
        }
        const bool phones=c.destination==RenderDestination::headphones;
        const auto targetMode=ears&&!plainStereo?c.listening.target(phones):ListeningPlan::keep;
        const bool clean=!phones&&targetMode==ListeningPlan::replaceBass&&c.listening.cleanBass;
        std::vector<float> modelPressure;
        auto collectPressure=[&](const auto& field)
        {
            // Unity omnidirectional decoder, before HRTF, room EQ or measured tail.
            const int fl=findChannel(result.sceneBasis,"FL");
            modelPressure.clear();
            for(const auto& part:field.components)for(const auto& path:part)if(path.input==fl)
            {
                modelPressure.resize(std::max(modelPressure.size(),path.taps.size()));
                for(size_t i=0;i<path.taps.size();++i)modelPressure[i]+=path.taps[i];
            }
        };
        std::array<Paths,3> parts;
        if(!ears)
        {
            result.sceneBasis={"physical-directions","Physical speaker geometry",{}};
            for(int out:speakers)result.sceneBasis.channels.push_back(outputDirection(routing.outputChannels[(size_t)out],out));
            if(result.sceneBasis.channels.empty())result.sceneBasis=makeLayout(LayoutKind::stereo);
            if(result.sceneBasis.channels.size()>=32)throw std::runtime_error("This renderer supports up to 31 directional ports plus LFE; reduce the directional layout.");
            result.sceneBasis.channels.push_back({"LFE","LFE content",0,0,1,true});
            auto field=prepareDirectionalField(result.sceneBasis,c.field,cancel);if(!field)throw std::runtime_error(field.error.toStdString());
            parts=std::move(field.components);result.report=field.report;
        }
        else if(plainStereo)
        {
            result.sceneBasis=makeLayout(LayoutKind::stereo);result.sceneBasis.channels.push_back({"LFE","LFE content",0,0,1,true});
            parts[0]=stereoIdentity();result.report="Stereo target: no added spatial field.\n";
        }
        else if(usesModelledBrir(c))
        {
            const auto sourceStart=juce::Time::getMillisecondCounterHiRes();
            const bool physical=rendererUsesXtc(c);
            if(virtualXtc||(!physical&&c.headphoneRoom.mode!=0)||!subs.empty()||!tr.empty()
                ||!c.customOutputRoutes.empty()||!c.field.enabled||c.field.mode==0)
                throw std::runtime_error("Tracked BRIR requires a modelled field and a headphone or physical XTC pair. SUB, TR and custom routes require the fixed renderer.");
            for(const auto& endpoint:routing.outputChannels)if(endpoint.role!=OutputRole::none)
            {
                const auto& e=endpoint.endpoint;
                const bool target=physical?(endpoint.role==OutputRole::speaker&&(endpoint.speakerPosition=="FL"||endpoint.speakerPosition=="FR")&&!e.bassSupport):endpoint.role==OutputRole::headphone;
                if(!target||e.direct!=1||e.early!=1||e.late!=1||e.lfe!=1||e.lowHz!=20||e.highHz!=20000)
                    throw std::runtime_error("Tracked BRIR requires a full-range HPL/HPR or FL/FR pair with unity component gains.");
            }
            auto source=c;source.continuousBrir=false;source.destination=RenderDestination::headphones;source.speakerXtcEnabled=false;source.rendererMode=RendererMode::legacy;source.rawBrirPlayback=source.enabled=source.fixedRmsGain=true;
            source.field.enabled=true;source.field.mode=1;source.headphoneRoom.mode=0;
            source.spatialAutoGain=source.rawHeadphoneEqEnabled=false;source.postEq.enabled=false;source.upmixMode=UpmixMode::routingOnly;
            source.explicitOutputRouting=true;source.virtualToHardware={{0,0,1},{1,1,1}};source.spatialToVirtual={{0,0,1},{1,1,1}};
            source.matrix.clear();const auto layout=makeLayout(source.virtualLayout);
            for(const auto& direction:layout.channels)if(!direction.isLfe&&std::any_of(source.virtualBrirs.begin(),source.virtualBrirs.end(),[&](const auto& b){return b.channelId==direction.id;}))source.matrix.push_back({0,direction.id,1});
            auto basis=designSpatialBasis(source,routing,cancel,false,false,std::move(sourceCache),true);if(!basis)throw std::runtime_error(basis.error.toStdString());
            if(!basis.preparedSource)throw std::runtime_error("Prepared measurement source exceeds the model cache capacity.");
            const auto modelStart=juce::Time::getMillisecondCounterHiRes();
            ContinuousHrtfField::Settings hrtf;hrtf.earSpacingCm=c.earSpacingCm;hrtf.directWindowMs=c.field.directWindowMs;
            std::vector<StereoBrir> retainedDirect;
            if(!physical&&!c.learnedHrtfEnabled)
            {
                auto directRecipe=c.field;directRecipe.mode=1;directRecipe.directDb=0;
                auto decay=c.headphoneEtc;
                if(c.field.directPolicy==1)
                {juce::String report;if(!resolveEtcResponseTarget(c.headphoneEtcTargetCsv,decay,report,error,cancel))throw std::runtime_error(error.toStdString());}
                const auto direct=preparePerceptualField(basis.preparedSource->source.responses,directRecipe,cancel,decay,
                    DecoderReferenceContext::inactive,nullptr,c.correctionMode==0&&c.headphoneRoom.decayEnabled);
                if(!direct)throw std::runtime_error(direct.error.toStdString());
                for(const auto& response:direct.components[0])if(!response.direction.lowFrequencyEffects)retainedDirect.push_back(response);
            }
            const auto& measured=basis.preparedSource->source.responses;
            const bool physicalStereoAnchors=physical&&measured.size()==2
                &&((measured[0].direction.id=="FL"&&measured[1].direction.id=="FR")
                    ||(measured[0].direction.id=="FR"&&measured[1].direction.id=="FL"));
            auto field=TrackedBrirFieldDesign::create(measured,hrtf,c.field,error,cancel,selectedHrtfModel(c),retainedDirect.empty()?nullptr:&retainedDirect,physicalStereoAnchors);if(!field)throw std::runtime_error(error.toStdString());
            auto filtered=std::make_shared<TrackedBrirFieldDesign>(*field);
            if(physical){if(!physicalXtc)throw std::runtime_error("Physical speaker XTC filter missing.");filtered->physicalXtc=physicalXtc;}
            filtered->lfeFilter=cascadeImpulse(c.scene.lfeLowpassHz,false);filtered->support+=(int)filtered->lfeFilter.size()-1;
            result.trackedField=filtered;result.sceneBasis=field->sources;result.preparedSource=basis.preparedSource;
            result.appliedBrirTrimSamples=basis.appliedBrirTrimSamples;result.appliedTargetTrimSamples=basis.appliedTargetTrimSamples;
            result.suggestedBrirTrimSamples=basis.suggestedBrirTrimSamples;result.suggestedTargetTrimSamples=basis.suggestedTargetTrimSamples;
            const auto composeStart=juce::Time::getMillisecondCounterHiRes();
            if(!composeTrackedBrirOutputs(*filtered,{},parts[0],error,cancel))throw std::runtime_error(error.toStdString());result.referenceDelaySamples=filtered->referenceSample();
            result.report=basis.report+field->report+"Head rotation retargets all retained world-arrival history; translation is not modelled. Sample-aligned OAMD emission stays on the existing Scene ingress.\n";
            if(c.correctionMode==3||c.correctionMode==4)result.report+="Source MIMO was baked before field fitting. The fitted field uses its own common HRIR reference; the baked source-design reference is not inserted again. Field reconstruction is a new model, not exact frozen B*G playback.\n";
            result.report+="Preparation ms: source "+juce::String(modelStart-sourceStart,1)+"; model/banks "+juce::String(composeStart-modelStart,1)+"; static ear/RMS composition "+juce::String(juce::Time::getMillisecondCounterHiRes()-composeStart,1)+".\n";
        }
        else if(c.virtualBrirs.empty()&&c.headphoneRoom.mode!=1)
        {
            result.sceneBasis=makeLayout(c.virtualLayout);
            if(findChannel(result.sceneBasis,"LFE")<0)result.sceneBasis.channels.push_back({"LFE","LFE content",0,0,1,true});
            Paths decode;
            if(c.listening.output!=ListeningPlan::inherited)
            {
                if(c.listening.room!=ListeningPlan::redesign)
                    decode=listeningDecoder(result.sceneBasis,c.earSpacingCm,result.report,cancel);
            }
            else
            {
                auto sofa=shared_dummy_head::loadBuiltInSofaSource();if(!sofa)throw std::runtime_error(sofa.error.toStdString());
                SpatialSharedHrtfSettings settings;settings.earSpacingCm=c.earSpacingCm;settings.commonDistanceMetres=1;
                auto hrtfs=buildSpatialSharedHrtfs(sofa.source,result.sceneBasis,settings,cancel);if(!hrtfs)throw std::runtime_error(hrtfs.error.toStdString());
                for(const auto& h:hrtfs.responses)
                {const int in=findChannel(result.sceneBasis,h.direction.id.toStdString());if(in>=0&&!result.sceneBasis.channels[(size_t)in].isLfe)for(int ear=0;ear<2;++ear)decode.push_back({in,ear,h.ears[(size_t)ear]});}
            }
            auto field=prepareDirectionalField(result.sceneBasis,c.field,cancel);if(!field)throw std::runtime_error(field.error.toStdString());
            collectPressure(field);
            if(!decode.empty())
                for(int part=0;part<3;++part)parts[(size_t)part]=compose(field.components[(size_t)part],decode,cancel);
            result.report+="Built-in SOFA HRTF; fully parametric directional field.\n"+field.report;
        }
        else
        {
            auto source=c;source.rendererMode=RendererMode::legacy;source.destination=RenderDestination::headphones;
            if(virtualXtc)source.headphoneRoom.mode=0; // Apply H*C once after the common field target.
            source.rawBrirPlayback=true;source.enabled=true;source.fixedRmsGain=true;source.spatialAutoGain=false;
            source.rawHeadphoneEqEnabled=false;source.postEq.enabled=false;source.upmixMode=UpmixMode::routingOnly;
            source.explicitOutputRouting=true;source.virtualToHardware={{0,0,1},{1,1,1}};source.spatialToVirtual={{0,0,1},{1,1,1}};
            source.matrix.clear();const auto layout=measuredResponseLayout(makeLayout(c.virtualLayout),c.virtualBrirs);
            // Preparation adapter needs a non-silent route, but playback uses the
            // new Scene mapping and complete endpoint transfer exclusively.
            for(const auto& direction:layout.channels)if(!direction.isLfe)
            {
                if(c.field.enabled&&std::none_of(c.virtualBrirs.begin(),c.virtualBrirs.end(),[&](const auto& entry){return entry.channelId==direction.id;}))continue;
                source.matrix.push_back({0,direction.id,1});
            }
            auto basis=designSpatialBasis(source,routing,cancel,false,false,std::move(sourceCache),false,decoderPolicy.decoderContext);if(!basis)throw std::runtime_error(basis.error.toStdString());
            result.decoderReferenceFingerprint=basis.decoderReferenceFingerprint;
            result.preparedSource=basis.preparedSource;
            result.sceneBasis=layout;
            if(findChannel(result.sceneBasis,"LFE")<0)result.sceneBasis.channels.push_back({"LFE","LFE content",0,0,1,true});
            if(!basis.fieldComponents[0].empty())parts=std::move(basis.fieldComponents);
            else parts[0]=basis.binaural;
            if(!basis.outputs.empty())for(auto& part:parts)part=compose(part,basis.outputs,cancel);
            // Interpolate only supported source directions. A sparse BRIR set
            // must not route moving objects into silent, unmeasured basis ports.
            std::array<int,32> remap;remap.fill(-1);SpatialLayout supported=result.sceneBasis;supported.channels.clear();
            for(int old=0;old<(int)result.sceneBasis.channels.size();++old)
            {
                const bool present=result.sceneBasis.channels[(size_t)old].isLfe||std::any_of(parts.begin(),parts.end(),[&](const auto& paths){return std::any_of(paths.begin(),paths.end(),[&](const auto& p){return p.input==old;});});
                if(present){remap[(size_t)old]=(int)supported.channels.size();supported.channels.push_back(result.sceneBasis.channels[(size_t)old]);}
            }
            for(auto& part:parts)for(auto& path:part)path.input=remap[(size_t)path.input];
            result.sceneBasis=std::move(supported);
            result.referenceDelaySamples=basis.referenceDelaySamples;result.targetReferenceSamples=basis.targetReferenceSamples;result.roomReferenceSamples=basis.roomReferenceSamples;
            result.appliedBrirTrimSamples=basis.appliedBrirTrimSamples;result.appliedTargetTrimSamples=basis.appliedTargetTrimSamples;
            result.suggestedBrirTrimSamples=basis.suggestedBrirTrimSamples;result.suggestedTargetTrimSamples=basis.suggestedTargetTrimSamples;
            result.report="Conditioned BRIR source / retained virtual XTC preparation, compiled into the Scene endpoint plan.\n";
            // Keep useful preparation evidence, without the retired runtime-flow prose.
            const auto end=basis.report.indexOf("Scene -> common");result.report+=end>=0?basis.report.substring(0,end):basis.report.upToFirstOccurrenceOf("Source-room preparation ->",false,false);
        }
        if(c.listening.output!=ListeningPlan::inherited && ears && !plainStereo && c.listening.room)
        {
            const auto& plan=c.listening;
            if(!plan.calibrated||!plan.valid())throw std::runtime_error("Load a gated one-point Omni response first.");
            if(result.trackedField)throw std::runtime_error("Omni room preparation requires a fixed BRIR bank.");
            const bool design=plan.room==ListeningPlan::redesign;
            const bool measured=!c.virtualBrirs.empty();
            if(!measured&&(!design||plan.measuredTail))throw std::runtime_error("Select a measured BRIR bank for this room.");
            Matrix original;
            for(auto& part:parts)for(auto& path:part)add(original,path.input,path.output,path.taps,1);
            // Sum only to locate a shared binaural peak. Keep authored paths
            // separate even when early and late responses overlap in time.
            std::array<Matrix,3> components;
            Matrix target;
            if(design)
            {
                auto decode=listeningDecoder(result.sceneBasis,c.earSpacingCm,result.report,cancel);
                result.referenceDelaySamples=ContinuousHrtfField::centreSample;
                PerceptualFieldSettings recipe;
                recipe.enabled=true;
                recipe.mode=plan.measuredTail?2:3;
                recipe.earlyDb=-10+2*plan.preset;
                recipe.lateDb=-14+3*plan.preset;
                auto field=prepareDirectionalField(result.sceneBasis,recipe,cancel);
                if(!field)throw std::runtime_error(field.error.toStdString());
                collectPressure(field);
                for(size_t i=0;i<components.size();++i)
                    for(auto& path:compose(field.components[i],decode,cancel))
                    {
                        // LFE is derived once below from the finished ear transfers.
                        if(result.sceneBasis.channels.at(path.input).isLfe)continue;
                        add(components[i],path.input,path.output,path.taps,1);
                        add(target,path.input,path.output,path.taps,1);
                    }
            }
            else
            {
                target=std::move(original);
                if(c.field.enabled&&c.field.mode!=0)
                    for(size_t i=0;i<parts.size();++i)
                        for(const auto& path:parts[i])add(components[i],path.input,path.output,path.taps,1);
            }
            // One timing reference and level per source, shared by both ears.
            // A new HRTF has a 512-sample guard, unlike many measured IRs.
            auto arrival=[](const Matrix& bank,int input)
            {
                int peak=0;
                float maximum=0;
                for(int ear=0;ear<2;++ear)
                {
                    const auto path=bank.find({ear,input});
                    if(path==bank.end())continue;
                    const auto& taps=path->second;
                    for(int n=0;n<int(taps.size());++n)
                        if(std::abs(taps[n])>maximum){maximum=std::abs(taps[n]);peak=n;}
                }
                return std::pair{peak,maximum};
            };
            std::map<int,std::pair<int,float>> starts;
            for(const auto& [key,ir]:target)
                if(!starts.count(key.second))starts.emplace(key.second,arrival(target,key.second));
            for(auto& [key,ir]:target)
            {
                check();
                if(ir.empty())continue;
                const auto [onset,level]=starts.at(key.second);
                if(!design&&(!c.field.enabled||c.field.mode==0))
                {
                    std::array<std::vector<float>,3> split;
                    OmniRoom::shape(ir,plan,onset,&split);
                    for(size_t i=0;i<split.size();++i)components[i][key]=std::move(split[i]);
                    continue;
                }
                std::vector<float> aligned;
                if(design&&plan.measuredTail)
                {
                    auto it=original.find(key);
                    const auto [sourceStart,sourceLevel]=arrival(original,key.second);
                    if(it==original.end()||int(it->second.size())<=sourceStart+2400||sourceLevel<1e-8f)
                        throw std::runtime_error("Missing measured BRIR tail for "+result.sceneBasis.channels.at(key.second).id);
                    const auto& source=it->second;
                    aligned.resize(source.size()-sourceStart+onset);
                    const float ratio=std::clamp(level/sourceLevel,.125f,8.f);
                    for(size_t n=sourceStart;n<source.size();++n)aligned[n-sourceStart+onset]=source[n]*ratio;
                }
                // Extend every active component to the common filter support
                // before EQ. Crossfade the measured tail into Late only once.
                for(size_t i=0;i<components.size();++i)
                {
                    auto& taps=components[i][key];
                    if(taps.empty()&&(i!=2||aligned.empty()))continue;
                    taps.resize(std::max(ir.size(),aligned.size()));
                    if(!aligned.empty())
                    {
                        if(i==2)OmniRoom::join(taps,aligned,onset);
                        else OmniRoom::join(taps,{},onset);
                    }
                    OmniRoom::shape(taps,plan,onset);
                }
            }
            for(size_t i=0;i<parts.size();++i)parts[i]=flatten(std::move(components[i]));
            result.report+="One-point Omni EQ / room preset "+juce::String(plan.preset+1)+"\n";
        }
        if(targetMode!=ListeningPlan::keep&&result.trackedField)
            throw std::runtime_error("Target BRIR correction requires a fixed field. Disable tracking first.");
        if(targetMode==ListeningPlan::correctRoom)
        {
            if(!c.listening.calibrated||!c.listening.valid())
                throw std::runtime_error("Target room correction requires a gated Omni measurement.");
            if(c.listening.room!=ListeningPlan::original)
                throw std::runtime_error("Choose Original space before correcting the original target room.");
            for(auto& bank:parts)for(auto& path:bank)OmniRoom::equalise(path.taps,c.listening,0);
            result.report+="Target BRIR B: common gated Omni EQ, original room.\n";
        }
        Paths dryBass;
        if(targetMode==ListeningPlan::replaceBass)
        {
            // Matched LR4 split. Estimate one shared level from the first
            // direct-sound neighbourhood, preserving each ear's arrival.
            const double hz=clean?c.scene.crossoverHz:100.;
            const auto hp=cascadeImpulse(hz,true),lp=cascadeImpulse(hz,false);
            Matrix full;
            for(const auto& bank:parts)for(const auto& p:bank)add(full,p.input,p.output,p.taps,1);
            for(auto& bank:parts)
            {
                check();
                bank=compose(bank,{{0,0,hp},{1,1,hp}},cancel);
            }
            for(int in=0;in<int(result.sceneBasis.channels.size());++in)
            {
                if(result.sceneBasis.channels[in].isLfe)continue;
                std::array<size_t,2> arrival{};
                double level=0;
                for(int ear=0;ear<2;++ear)
                {
                    const auto& h=full[{ear,in}];
                    if(h.empty())continue;
                    auto peak=std::max_element(h.begin(),h.end(),[](float a,float b){return std::abs(a)<std::abs(b);});
                    auto start=std::find_if(h.begin(),h.end(),[&](float a){return std::abs(a)>=.2*std::abs(*peak);});
                    if(start==h.end())continue;
                    const auto end=start+std::min<std::ptrdiff_t>(240,h.end()-start);
                    auto direct=std::max_element(start,end,[](float a,float b){return std::abs(a)<std::abs(b);});
                    arrival[ear]=size_t(direct-h.begin());
                    level+=.5*std::abs(*direct);
                }
                if(level==0)continue;
                for(int ear=0;ear<(clean?1:2);++ear)
                {
                    const size_t delay=clean?(arrival[0]+arrival[1])/2:arrival[ear];
                    std::vector<float> taps(delay+lp.size());
                    for(size_t n=0;n<lp.size();++n)taps[delay+n]=float(level*lp[n]);
                    if(clean)dryBass.push_back({in,0,std::move(taps)});
                    else parts[0].push_back({in,ear,std::move(taps)});
                }
            }
            result.report+=clean?"Clean bass: dry scene LF bypasses target and XTC, routed to weighted bass outputs before configured room processing. Bass Control / ART require active output filters.\n"
                                :"Target BRIR: 100 Hz LR4 replacement, common peak level and per-ear timing.\n";
        }
        // Preserve the actual authored ear field here, before either XTC path
        // and before endpoint component/band gains, headphone EQ or makeup.
        {
            auto preview=std::make_shared<SpatialImpulsePreview>();
            const int fl=findChannel(result.sceneBasis,"FL");
            if(plainStereo)preview->error=c.stereoXtcTracking
                ?juce::String::fromUTF8("추적 FL/FR XTC는 별도 자세 모델을 사용하며 이 준비 지점에 분리된 방 응답이 없습니다. 헤드폰 출력 예측에서 정면 기준을 확인하세요.")
                :juce::String::fromUTF8("고정 FL/FR 청취는 추가 가상 공간을 만들지 않습니다. XTC 입력 목표를 방의 음향 응답으로 표시하지 않습니다.");
            else if(!ears)preview->error=juce::String::fromUTF8("이 실제 스피커 렌더는 방향별 출력입니다. 두 귀 음향 응답은 추정하지 않습니다.");
            else if(fl<0)preview->error=juce::String::fromUTF8("준비된 가상 공간에 FL 방향이 없습니다.");
            else
            {
                std::array<std::vector<float>,2> response;size_t support=0;
                for(const auto& bank:parts)for(const auto& path:bank)
                    if(path.input==fl&&path.output>=0&&path.output<2)support=std::max(support,path.taps.size());
                if(support==0)preview->error=juce::String::fromUTF8("준비된 공간에 FL → 양 귀 경로가 없습니다.");
                else
                {
                    for(auto& ear:response)ear.assign(support,0);
                    for(const auto& bank:parts)for(const auto& path:bank)if(path.input==fl&&path.output>=0&&path.output<2)
                    {check();for(size_t n=0;n<path.taps.size();++n)response[(size_t)path.output][n]+=path.taps[n];}
                    const auto scope=(result.trackedField?juce::String::fromUTF8("추적 공간의 정면 기준 · 회전 0° / 이동 0 m, 현재 자세 제외. ")
                        :juce::String::fromUTF8("준비된 정적 공간. "))
                        +juce::String::fromUTF8("FL → 현재 공간의 직접음·초기 반사·후기 잔향 선택 → 양 귀. BRIR 소스 전처리 포함. XTC·출력 EQ/DSP·공통 게인·장치 제외. 준비 응답의 시간 원점 유지.");
                    *preview=makeSpatialImpulsePreview(response,scope,cancel);
                    if(!modelPressure.empty())preview->model=analyseImpulse(modelPressure,nullptr,cancel);
                    for(const auto& entry:c.virtualBrirs)if(entry.channelId=="FL"&&entry.omniFile.isNotEmpty())
                    {
                        juce::AudioFormatManager formats;formats.registerBasicFormats();
                        StereoBrir measured;measured.sampleRate=48000;
                        juce::String reason;
                        if(loadOmnidirectionalImpulse(measured,juce::File(entry.omniFile),formats,reason,entry.omniChannel))
                            preview->orir=analyseImpulse(measured.omnidirectionalImpulse,nullptr,cancel);
                        else result.report+="FL ORIR preview: "+reason+"\n";
                        break;
                    }
                }
            }
            result.roomImpulsePreview=std::move(preview);
        }
        if(virtualXtc)
        {
            if(c.stereoXtcTracking)
            {
                if(!c.customOutputRoutes.empty())throw std::runtime_error("Tracked Stereo XTC does not accept custom endpoint routes; keep a normal HPL/HPR pair.");
                if(phoneLeft.size()!=1||phoneRight.size()!=1)throw std::runtime_error("Tracked Stereo XTC needs exactly one HPL/HPR pair.");
                for(const auto& out:routing.outputChannels)if(out.role!=OutputRole::none
                    &&(out.role!=OutputRole::headphone||out.endpoint.direct!=1||out.endpoint.early!=1||out.endpoint.late!=1||out.endpoint.lfe!=1||out.endpoint.lowHz!=20||out.endpoint.highHz!=20000))
                    throw std::runtime_error("Tracked Stereo XTC requires a normal HPL/HPR pair, without SUB/TR/custom or per-component output allocation.");
                auto source=c;source.rendererMode=RendererMode::legacy;source.stereoXtc=source.stereoXtcTracking=source.stereoListening=false;
                source.headphoneRoom.mode=0;source.rawHeadphoneEqEnabled=false;source.postEq.enabled=false;
                source.field.enabled=true;source.matrix.clear();
                for(const auto& d:makeLayout(source.virtualLayout).channels)if(!d.isLfe&&std::any_of(source.virtualBrirs.begin(),source.virtualBrirs.end(),[&](const auto& b){return b.channelId==d.id;}))source.matrix.push_back({0,d.id,1});
                auto basis=designSpatialBasis(source,routing,cancel,false,false,std::move(sourceCache),true);
                if(!basis||!basis.preparedSource)throw std::runtime_error(basis.error.isNotEmpty()?basis.error.toStdString():"Prepared Stereo XTC source cache is unavailable.");
                auto etc=c.headphoneEtc;juce::String decayReport;
                if(!resolveEtcResponseTarget(c.headphoneEtcTargetCsv,etc,decayReport,error,cancel))throw std::runtime_error(error.toStdString());
                // Source ETC and MIMO were applied once before HRIR fitting.
                const auto& prepared=basis.preparedSource->source;
                auto settings=c.headphoneRoom;settings.decayEnabled=false;settings.matchReferenceLevel=false;
                auto recipe=c.field;recipe.enabled=true;if(recipe.mode==0)recipe.mode=1;
                ContinuousHrtfField::Settings hrtf;hrtf.earSpacingCm=c.earSpacingCm;hrtf.directWindowMs=recipe.directWindowMs;
                result.trackedStereo=TrackedStereoXtcDesign::create(prepared.responses,hrtf,recipe,settings,etc,c.trackingDistanceMetres,error,cancel,selectedHrtfModel(c));
                if(!result.trackedStereo)throw std::runtime_error(error.toStdString());
                parts={};for(int in=0;in<2;++in)for(int ear=0;ear<2;++ear)parts[0].push_back({in,ear,result.trackedStereo->neutralTransfer[(size_t)in].ears[(size_t)ear]});
                result.referenceDelaySamples=TrackedStereoXtcDesign::commonDelay;result.preparedSource=basis.preparedSource;
                result.appliedBrirTrimSamples=basis.appliedBrirTrimSamples;result.appliedTargetTrimSamples=basis.appliedTargetTrimSamples;
                result.suggestedBrirTrimSamples=basis.suggestedBrirTrimSamples;result.suggestedTargetTrimSamples=basis.suggestedTargetTrimSamples;
                result.report=result.trackedStereo->report+decayReport;
            }
            else
            {
            // The same post-target H*C supports native Scene and stereo. This
            // is headphone audition of the measured FL/FR pair, not a second
            // physical XTC stage or a second spatial placement of the sources.
            auto audition=c;audition.rendererMode=RendererMode::legacy;audition.stereoXtc=false;audition.field.enabled=false;
            audition.inputCount=2;audition.scene.sources=pcmScene(2,false);audition.upmixMode=UpmixMode::routingOnly;
            audition.rawBrirPlayback=audition.enabled=audition.fixedRmsGain=audition.explicitOutputRouting=true;
            audition.rawHeadphoneEqEnabled=false;audition.postEq.enabled=false;
            audition.virtualLayout=audition.listeningLayout=LayoutKind::stereo;audition.secondaryListeningLayout.reset();
            audition.matrix={{0,"FL",1},{1,"FR",1}};audition.spatialToVirtual={{0,0,1},{1,1,1}};
            audition.virtualToHardware={{0,0,1},{1,1,1}};
            auto bank=designSpatialBasis(audition,routing,cancel,false,false,std::move(sourceCache));
            if(!bank)throw std::runtime_error(bank.error.toStdString());
            result.virtualXtcTrim={bank.appliedBrirTrimSamples,bank.appliedTargetTrimSamples};
            if(!result.preparedSource)result.preparedSource=bank.preparedSource;
            result.monoProfile=bank.monoProfile;
            result.monoParentW4=std::move(bank.monoParentW4);
            result.monoReferenceGainLinear=bank.monoReferenceGainLinear;
            for(auto& part:parts)part=compose(part,bank.outputs,cancel);
            result.referenceDelaySamples+=bank.referenceDelaySamples;
            result.roomReferenceSamples+=bank.roomReferenceSamples;
            result.report+="\nCommon target -> virtual XTC C -> measured FL/FR BRIR H -> headphone correction. H*C is compiled once; physical XTC is inactive.\n"+bank.report;
            }
        }
        const bool avr=c.rendererMode==RendererMode::direct&&!c.stereoListening;
        if(!bindDirectBedPorts(result.sceneSources,routing.outputChannels,avr,error))throw std::runtime_error(error.toStdString());
        if(plainStereo)result.sceneSources=stereoFrontSources(result.sceneSources);
        if(ears&&!plainStereo&&!avr)bindMeasuredBedPorts(result.sceneSources,result.sceneBasis,c.virtualBrirs);
        if(avr)
        {
            for(const auto& source:result.sceneSources)if(source.kind==SceneSourceKind::bed&&source.directPort<0)
                result.report+="BED "+source.id+": no matching physical channel; layout downmix is used.\n";
            result.report+="BED direct / AVR: named BED channels map to physical speaker identities; objects render to the layout. No XTC or added field. Output bass allocation and RC remain active.\n";
        }
        result.virtualChannels=(int)result.sceneBasis.channels.size();
        if(result.virtualChannels>32)throw std::runtime_error("Scene basis exceeds 32 ports.");
        const int lfe=findChannel(result.sceneBasis,"LFE");
        // LFE remains a source semantic and participates in the same component
        // design. Direct binaural LFE is a centred low-band contribution.
        if(ears&&lfe>=0&&!result.trackedStereo)
        {
            const int left=findChannel(result.sceneBasis,"FL"),right=findChannel(result.sceneBasis,"FR");
            const bool stereo=left>=0&&right>=0;
            for(auto& part:parts)
            {
                if(std::any_of(part.begin(),part.end(),[&](const auto& p){return p.input==lfe;}))continue;
                Paths centre;
                for(const auto& p:part)if(stereo?(p.input==left||p.input==right):p.input!=lfe)
                {auto h=p.taps;for(float& v:h)v*=stereo?.5f:1.f/(result.virtualChannels-1);centre.push_back({lfe,p.output,std::move(h)});}
                Matrix sum;for(const auto& p:centre)add(sum,p.input,p.output,p.taps,1);
                centre=flatten(std::move(sum));
                part.insert(part.end(),std::make_move_iterator(centre.begin()),std::make_move_iterator(centre.end()));
            }
        }
        if(clean&&lfe>=0)
        {
            // Route discrete LFE once, without the target HP or a second crossover.
            for(auto& part:parts)std::erase_if(part,[&](const auto& p){return p.input==lfe;});
            dryBass.push_back({lfe,0,cascadeImpulse(c.scene.lfeLowpassHz,false)});
        }
        // Filter every transfer from the original LFE identity once, including
        // reflections/reverb that have already moved to directional ports.
        if(lfe>=0&&!result.trackedField)for(auto& part:parts)
        {
            Paths ingress;
            for(int input=0;input<result.virtualChannels;++input)
                ingress.push_back({input,input,input==lfe?cascadeImpulse(c.scene.lfeLowpassHz,false):std::vector<float>{1}});
            part=compose(ingress,part,cancel);
        }
        SpatialLayout directional=result.sceneBasis;directional.channels.clear();std::vector<int> indices;
        for(int i=0;i<result.virtualChannels;++i)if(!result.sceneBasis.channels[(size_t)i].isLfe){indices.push_back(i);directional.channels.push_back(result.sceneBasis.channels[(size_t)i]);}
        ScenePanner panner;if(!panner.prepare(directional,error))throw std::runtime_error(error.toStdString());
        for(const auto& source:result.sceneSources)
        {
            if(source.kind==SceneSourceKind::lfe){if(lfe>=0)result.upmix.push_back({source.input,lfe,{source.gain}});continue;}
            if(source.directPort>=0){result.upmix.push_back({source.input,source.directPort,{source.gain}});continue;}
            ScenePanner::Gains weights;const bool covered=panner.weights(source.pose,source.spread,weights);
            double sum=0;for(float x:weights)sum+=x;
            for(size_t i=0;i<indices.size();++i)if(weights[i]!=0)result.upmix.push_back({source.input,indices[i],{(float)(source.gain*weights[i]/sum)}});
            if(!covered)result.report+="Source "+source.id+": outside exact layout coverage; continuous angular fallback.\n";
        }
        // Duplicate PCM-to-basis routes are combined before exact archive validation.
        Matrix ingress;for(const auto& p:result.upmix)add(ingress,p.input,p.output,p.taps,1);result.upmix=flatten(std::move(ingress));
        std::array<int,2> pair{-1,-1};
        if(ears)
        {
            if(c.destination==RenderDestination::headphones&&!phoneLeft.empty()&&!phoneRight.empty()){pair={phoneLeft[0],phoneRight[0]};}
            else for(int out:speakers){const auto& id=routing.outputChannels[(size_t)out].speakerPosition;if(id=="FL")pair[0]=out;if(id=="FR")pair[1]=out;}
            if(pair[0]<0||pair[1]<0)throw std::runtime_error("Assign HPL/HPR for headphones or an FL/FR pair for a stereo speaker target.");
        }
        if(result.trackedField||result.trackedStereo)result.trackedEars=pair;
        std::vector<int> bass=subs;
        for(int out:speakers)if(routing.outputChannels[(size_t)out].endpoint.bassSupport)bass.push_back(out);
        if(clean)
        {
            // Exclude silent or out-of-band endpoints before normalising.
            // Otherwise the target HP could remove bass without a valid sink.
            std::erase_if(bass,[&](int out)
            {
                const auto& e=routing.outputChannels[size_t(out)].endpoint;
                return e.direct<=0||e.bassWeight<=0||e.lowHz>=c.scene.crossoverHz;
            });
            if(lfe>=0&&std::none_of(bass.begin(),bass.end(),[&](int out)
                {return routing.outputChannels[size_t(out)].endpoint.lfe>0;}))
                throw std::runtime_error("Assign a weighted SUB or bass-support output with direct and LFE gain.");
        }
        const bool hasBassTargets=!bass.empty();
        if(bass.empty()&&subs.empty())bass=speakers; // LFE can use capable main speakers when no SUB exists.
        double bassNorm=0;for(int out:bass){const auto w=routing.outputChannels[(size_t)out].endpoint.bassWeight;bassNorm+=w*w;}bassNorm=std::sqrt(bassNorm);
        const auto low=cascadeImpulse(c.scene.crossoverHz,false),high=cascadeImpulse(c.scene.crossoverHz,true);
        if(clean&&(!hasBassTargets||bassNorm<=0||dryBass.empty()))
            throw std::runtime_error("Assign a weighted SUB or bass-support output before enabling clean bass.");
        Matrix endpoints;
        Paths xtc=stereoIdentity();
        if(rendererUsesXtc(c))
        {
            if(!physicalXtc)throw std::runtime_error("Prepare a physical Stereo XTC filter before applying this renderer option.");
            xtc.clear();
            const std::array<FilterPath,4> order{FilterPath::speakerLeftFromLeft,FilterPath::speakerLeftFromRight,FilterPath::speakerRightFromLeft,FilterPath::speakerRightFromRight};
            juce::MemoryOutputStream hash;
            for(int path=0;path<4;++path){auto taps=physicalXtc->taps[(size_t)order[(size_t)path]];if(taps.empty())throw std::runtime_error("Incomplete physical XTC bank.");for(float& v:taps){v*=physicalXtc->trim;hash.writeFloat(v);}xtc.push_back({path%2,path/2,std::move(taps)});}
            result.physicalXtc=physicalXtc;result.physicalXtcHash=juce::SHA256(hash.getData(),hash.getDataSize()).toHexString();
            result.report+="Virtual-field XTC: "+juce::String(result.virtualChannels-1)+" virtual directions -> two target ears -> measured FL/FR actuator pair. Additional physical speakers are not jointly driven by this stereo bank. Physical XTC is compiled once.\n";
        }
        if(clean)
        {
            // Dry LF bypasses the physical matrix, but must retain its bulk
            // delay. Use the strongest joint impulse energy across all paths.
            // This estimates transport delay, not room or actuator phase.
            std::vector<double> envelope;
            for(const auto& path:xtc)
            {
                envelope.resize(std::max(envelope.size(),path.taps.size()));
                for(size_t i=0;i<path.taps.size();++i)envelope[i]+=double(path.taps[i])*path.taps[i];
            }
            const auto peak=std::max_element(envelope.begin(),envelope.end());
            if(peak==envelope.end()||!(*peak>0))throw std::runtime_error("Missing physical XTC timing reference.");
            const size_t lag=size_t(peak-envelope.begin());
            for(auto& path:dryBass)path.taps.insert(path.taps.begin(),lag,0.f);
            result.report+="Clean LF common XTC peak delay estimate: "+juce::String(int(lag))+" samples.\n";
        }
        for(int part=0;part<3;++part)
        {
            check();if(parts[(size_t)part].empty())continue;
            for(int out=0;out<result.physicalOutputs;++out)
            {
                const auto& endpoint=routing.outputChannels[(size_t)out];const auto& e=endpoint.endpoint;
                if(endpoint.role==OutputRole::none||endpoint.role==OutputRole::custom)continue;
                const double component=part==0?e.direct:part==1?e.early:e.late;if(component==0)continue;
                Paths projection;
                const bool sub=endpoint.role==OutputRole::lfe,tactile=endpoint.role==OutputRole::tr;
                const auto it=std::find(bass.begin(),bass.end(),out);const bool bassTarget=it!=bass.end()&&bassNorm>0;
                const double bassGain=bassTarget?e.bassWeight/bassNorm:0;
                const bool redistribute=c.scene.redirectBass&&hasBassTargets&&bassNorm>0;
                const bool redirect=redistribute&&(e.redirectBass||e.bassSupport)&&!tactile&&endpoint.role!=OutputRole::headphone;
                if(ears)
                {
                    const int ear=out==pair[0]?0:out==pair[1]?1:-1;
                    if(ear>=0)for(const auto& x:xtc)if(x.output==ear)projection.push_back({x.input,out,x.taps});
                    if(ear>=0&&redirect&&!clean)projection=compose(projection,{{out,out,high}},cancel);
                    if(tactile||(!clean&&(sub||(redistribute&&e.bassSupport))))
                    {
                        const double level=tactile?.5:.5*bassGain*(c.destination==RenderDestination::headphones?c.scene.headphoneBassMix:1);
                        for(int input=0;input<2;++input)
                        {
                            const auto& from=routing.outputChannels[(size_t)pair[(size_t)input]];
                            if(!tactile&&c.destination!=RenderDestination::headphones&&!from.endpoint.redirectBass&&!from.endpoint.bassSupport)continue;
                            auto h=tactile?std::vector<float>{1}:low;for(float& v:h)v*=(float)level;projection.push_back({input,out,std::move(h)});}
                    }
                }
                else
                {
                    const auto speaker=std::find(speakers.begin(),speakers.end(),out);
                    const int direction=speaker==speakers.end()?-1:(int)std::distance(speakers.begin(),speaker);
                    if(direction>=0)projection.push_back({direction,out,redirect?high:std::vector<float>{1}});
                    for(int port=0;port<result.virtualChannels;++port)
                    {
                        if(port==lfe){if(bassTarget)projection.push_back({port,out,{(float)bassGain}});else if(tactile)projection.push_back({port,out,{1}});}
                        else if(tactile||((sub||e.bassSupport)&&redistribute&&port<(int)speakers.size()
                            &&(routing.outputChannels[(size_t)speakers[(size_t)port]].endpoint.redirectBass
                                ||routing.outputChannels[(size_t)speakers[(size_t)port]].endpoint.bassSupport)))
                        {auto h=tactile?std::vector<float>{1}:low;for(float& v:h)v*= (float)(tactile?1:bassGain);projection.push_back({port,out,std::move(h)});}
                    }
                }
                Matrix projectionSum;for(const auto& p:projection)add(projectionSum,p.input,p.output,p.taps,1);
                auto rendered=compose(parts[(size_t)part],flatten(std::move(projectionSum)),cancel);
                if(sub)
                {
                    // LFE was already low-passed at Scene ingress. Recompose its
                    // column without the speaker-bass crossover; it is still the
                    // same rendered Direct/Early/Late field, never a raw input feed.
                    std::erase_if(rendered,[&](const auto& p){return p.input==lfe;});
                    Paths lfeField;for(const auto& p:parts[(size_t)part])if(p.input==lfe)lfeField.push_back(p);
                    const float level=(float)(bassGain*(ears?.5:1)*(c.destination==RenderDestination::headphones?c.scene.headphoneBassMix:1));
                    Paths lfeProjection;for(int port=0;port<(ears?2:result.virtualChannels);++port)lfeProjection.push_back({port,out,{level}});
                    auto lfeRendered=compose(lfeField,lfeProjection,cancel);
                    rendered.insert(rendered.end(),std::make_move_iterator(lfeRendered.begin()),std::make_move_iterator(lfeRendered.end()));
                }
                if(clean&&part==0&&bassTarget)
                    for(const auto& source:dryBass)
                    {
                        auto taps=source.taps;
                        for(float& v:taps)v*=float(bassGain);
                        rendered.push_back({source.input,out,std::move(taps)});
                    }
                if(e.lowHz!=20||e.highHz!=20000)
                {
                    Paths band{{out,out,{1}}};
                    if(e.lowHz!=20)band=compose(band,{{out,out,cascadeImpulse(e.lowHz,true)}},cancel);
                    if(e.highHz!=20000)band=compose(band,{{out,out,cascadeImpulse(e.highHz,false)}},cancel);
                    rendered=compose(rendered,band,cancel);
                }
                for(const auto& p:rendered)
                    if(!(ears&&sub&&!redistribute&&!clean&&p.input!=lfe))
                        add(endpoints,p.input,out,p.taps,component*(p.input==lfe?e.lfe:1));
            }
        }
        result.outputs=flatten(std::move(endpoints));
        if(result.trackedStereo)
        {
            result.outputs.clear();
            for(int input=0;input<2;++input)for(int ear=0;ear<2;++ear)
                result.outputs.push_back({input,pair[(size_t)ear],result.trackedStereo->neutralTransfer[(size_t)input].ears[(size_t)ear]});
        }
        // Custom endpoints may consume prepared renderer endpoints only. Their
        // FIR is composed here, within this same immutable renderer generation.
        if(!c.customOutputRoutes.empty())
        {
            const auto active=activeRendererOutputLanes(c,&routing);
            auto mapping=c;mapping.spatialToVirtual.clear();mapping.virtualToHardware.clear();mapping.explicitOutputRouting=true;
            for(int out=0;out<result.physicalOutputs;++out){mapping.spatialToVirtual.push_back({out,out,1});if(routing.outputChannels[(size_t)out].role!=OutputRole::none&&routing.outputChannels[(size_t)out].role!=OutputRole::custom)mapping.virtualToHardware.push_back({out,out,1});}
            for(const auto& route:c.customOutputRoutes)
            {
                if(route.input<0||route.input>=result.physicalOutputs||route.output<0||route.output>=result.physicalOutputs
                    ||routing.outputChannels[(size_t)route.output].role!=OutputRole::custom||std::find(active.begin(),active.end(),route.input)==active.end())
                    throw std::runtime_error("Custom FIR routes require an active renderer endpoint and a Custom destination.");
                mapping.virtualToHardware.push_back(route);
            }
            PreparedOutputMatrices custom;if(!custom.prepare(mapping,result.physicalOutputs,64,error,cancel))throw std::runtime_error(error.toStdString());
            result.outputs=compose(result.outputs,custom.filters()->d,cancel);
        }
        if(result.outputs.empty())throw std::runtime_error("No Scene contribution reaches an assigned output endpoint.");
        c.explicitOutputRouting=true;c.roleManagedOutputs=true;c.spatialToVirtual.clear();c.virtualToHardware.clear();
        auto identity=std::make_shared<OutputMatrixFilters>();
        for(int out=0;out<result.physicalOutputs;++out){c.spatialToVirtual.push_back({out,out,1});c.virtualToHardware.push_back({out,out,1});identity->c.push_back({out,out,{1}});identity->d.push_back({out,out,{1}});}
        result.outputFilters=identity;
        auto eq=c.postEq;eq.enabled=c.rawHeadphoneEqEnabled&&c.destination==RenderDestination::headphones;
        auto preparedEq=designSpatialPostEq(eq,c.destination==RenderDestination::headphones,cancel);if(!preparedEq)throw std::runtime_error(preparedEq.error.toStdString());
        result.postEqFilters=std::move(preparedEq.filters);
        result.report+="Scene accepts decoded PCM with BED, object and LFE identities. Virtual AVR input reports its actual transport and decoder support separately.\n";
        result.report+="Scene -> complete float-PCM endpoints -> output calibration/protection -> device PCM. No original-input auxiliary feeds.\n";
        result.report+="Directional interpolation uses non-negative unit-sum weights; movement ramps for 15 ms. Bass LR4 crossover "+juce::String(c.scene.crossoverHz,1)+" Hz; LFE low-pass "+juce::String(c.scene.lfeLowpassHz,1)+" Hz. SUB shares use equal electrical energy; acoustic multi-sub optimization remains a calibration responsibility.\n";
        result.report+="Speaker geometry changes require a new plan. Room/output correction and physical XTC must describe the same effective plant; joint optimization is not inferred from electrical routing.\n";
        result.report+=decoderPolicy.inactiveReason;
        if(!validatePreparedDecoderReference(c,result.decoderReferenceFingerprint,error))throw std::runtime_error(error.toStdString());
        if(!validateMonoGraphAdmission(result,error))throw std::runtime_error(error.toStdString());
        check();return result;
    }
    catch(const std::exception& e){result.error=e.what();result.decoderReferenceFingerprint.clear();return result;}
}
}
