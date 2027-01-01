#include "SceneRuntime.h"
#include "../VirtualAvr/RoomCoordinates.h"
#include "../VirtualAvr/ObjectScene.h"

namespace xtc::spatial
{
ScenePanner::Gains SceneRuntime::gainsFor(const SceneSource& source) const noexcept
{
    ScenePanner::Gains result{};
    if(source.kind==SceneSourceKind::lfe){if(lfe>=0)result[(size_t)lfe]=source.gain;return result;}
    if(source.kind==SceneSourceKind::bed&&source.directPort>=0&&source.directPort<basisCount){result[(size_t)source.directPort]=source.gain;return result;}
    ScenePanner::Gains directional;panner.weights(source.pose,source.spread,directional);
    double sum=0;for(float value:directional)sum+=value;
    for(int i=0;i<panner.size();++i)result[(size_t)directionalIndices[(size_t)i]]=(float)(directional[(size_t)i]*source.gain/sum);
    return result;
}
bool SceneRuntime::prepare(const std::vector<SceneSource>& sources,const SpatialLayout& basis,int inputs,int outputs,int block,
    const std::vector<MimoConvolver::Path>& paths,juce::String& error,avr::DolbyRenderTarget target,
    std::shared_ptr<const TrackedBrirFieldDesign> field,std::array<int,2> ears,bool onlyPcm,bool onlyStereo,
    std::shared_ptr<const TrackedStereoXtcDesign> stereo,std::shared_ptr<const xtc::MonoCorrectionProfile> monoProfile,
    std::shared_ptr<const MeasuredYawDesign> measured)
{
    SceneSettings settings;settings.sources=sources;
    if(!validateScene(settings,inputs,error)||(!onlyStereo&&sources.empty())||block<1||block>8192||outputs<1||outputs>32)return false;
    if(const auto why=validateLayout(basis);!why.empty()){error=why;return false;}
    if(measured&&(field||stereo||monoProfile||onlyPcm||ears[0]<0||ears[1]<0||ears[0]==ears[1]||ears[0]>=outputs||ears[1]>=outputs))
    {error="Measured yaw requires a single linear renderer and two distinct outputs.";return false;}
    if(onlyStereo&&(basis.channels.size()!=3||basis.channels[0].id!="FL"||basis.channels[1].id!="FR"
        ||basis.channels[0].isLfe||basis.channels[1].isLfe||!basis.channels[2].isLfe))
    {error="FL/FR extraction requires the fixed stereo target basis.";return false;}
    xtc::MonoCorrection nextMono;
    if(monoProfile)
    {
        // The builder must associate this immutable profile with its exact C.
        // Only the fixed stereo ear-target route has the correct pre-H*C order.
        if(!onlyStereo||onlyPcm||field||stereo||stereoFrontSources(sources).size()!=sources.size()
           ||basis.channels.size()!=3||basis.channels[0].id!="FL"||basis.channels[1].id!="FR"
           ||!basis.channels[2].isLfe)
        {error="Mono correction requires a fixed FL/FR Stereo target; tracked and multichannel fields need a separate ordered stage.";return false;}
        const auto standard=makeLayout(LayoutKind::stereo);
        for(size_t c=0;c<2;++c)
            if(basis.channels[c].isLfe||basis.channels[c].azimuthDegrees!=standard.channels[c].azimuthDegrees
               ||basis.channels[c].elevationDegrees!=standard.channels[c].elevationDegrees
               ||basis.channels[c].distanceMetres!=standard.channels[c].distanceMetres)
            {error="Mono correction requires the unmodified stereo target basis.";return false;}
        if(!nextMono.prepare(monoProfile,block,error))return false;
    }
    SpatialLayout directional=basis;directional.channels.clear();lfe=-1;
    for(int i=0;i<(int)basis.channels.size();++i)
        if(basis.channels[(size_t)i].isLfe){if(lfe>=0){error="Scene basis contains duplicate LFE ports.";return false;}lfe=i;}
        else {directionalIndices[directional.channels.size()]=i;directional.channels.push_back(basis.channels[(size_t)i]);}
    for(const auto& source:sources)if(source.directPort>=(int)basis.channels.size()){error="Direct BED port exceeds prepared geometry.";return false;}
    if(!panner.prepare(directional,error))return false;
    std::unique_ptr<MeasuredYawRenderer> nextMeasured;
    if(measured)
    {
        nextMeasured=std::make_unique<MeasuredYawRenderer>();
        std::string why;
        if(!nextMeasured->prepare(*measured,(int)basis.channels.size(),block,why)){error=why;return false;}
        trackedOutputs=ears;trackedEars.setSize(2,block);
        tracked.reset();trackedStereo.reset();convolver=MimoConvolver{};
    }
    else if(stereo)
    {
        if(field||!onlyStereo||basis.channels.size()!=3||ears[0]<0||ears[1]<0||ears[0]==ears[1]||ears[0]>=outputs||ears[1]>=outputs)
        {error="Invalid tracked Stereo XTC endpoint/source geometry.";return false;}
        auto next=std::make_unique<TrackedStereoXtc>();if(!next->prepare(std::move(stereo),block,error))return false;
        trackedStereo=std::move(next);trackedOutputs=ears;trackedEars.setSize(2,block);tracked.reset();
    }
    else if(field)
    {
        if(ears[0]<0||ears[1]<0||ears[0]==ears[1]||ears[0]>=outputs||ears[1]>=outputs||basis.channels.size()!=field->sources.channels.size())
        {error="Invalid tracked field endpoint/source geometry.";return false;}
        auto next=std::make_unique<TrackedBrirField>();if(!next->prepare(std::move(field),block,error))return false;
        tracked=std::move(next);trackedOutputs=ears;trackedEars.setSize(2,block);trackedStereo.reset();
    }
    else {std::string why;if(!convolver.prepare((int)basis.channels.size(),outputs,block,paths,why)){error=why;return false;}tracked.reset();trackedStereo.reset();}
    measuredYaw=std::move(nextMeasured);
    mono=std::move(nextMono);monoEnabled=bool(monoProfile);
    monoSharedBytes=monoProfile?sizeof(xtc::MonoCorrectionProfile)+monoProfile->delta.capacity()*sizeof(float):0;
    monoSource.setSize(monoEnabled?2:0,monoEnabled?block:0);monoSource.clear();
    stereoSource.setSize(onlyStereo?2:0,onlyStereo?block:0);stereoSource.clear();
    stereoInputs={-1,-1};stereoPorts={findChannel(basis,"FL"),findChannel(basis,"FR")};stereoInputGains={1,1};
    if(onlyStereo)for(const auto& source:stereoFrontSources(sources))
    {const size_t ear=source.id=="FL"?0:1;stereoInputs[ear]=source.input;stereoInputGains[ear]=source.gain;}
    voiceCount=(int)sources.size();inputCount=inputs;outputCount=outputs;basisCount=(int)basis.channels.size();capacity=block;
    for(int i=0;i<voiceCount;++i){auto& v=voices[(size_t)i];v.input=sources[(size_t)i].input;v.kind=sources[(size_t)i].kind;v.maximumGain=sources[(size_t)i].gain;v.initialPose=sources[(size_t)i].pose;v.initial=gainsFor(sources[(size_t)i]);}
    auto canonical=pcmScene(8,false);
    canonical.push_back({"BC",8,SceneSourceKind::bed,{180,0,1},1,0});
    directBedMask=0;
    for(size_t i=0;i<canonical.size();++i){auto source=canonical[i];pcmPose[i]=source.pose;
        if(source.kind==SceneSourceKind::lfe){if(lfe>=0)directBedMask|=avr::bedSpeakerBits[i];}
        if(source.kind==SceneSourceKind::bed){const int port=findChannel(basis,source.id.toStdString());if(port>=0){source.directPort=port;directBedMask|=avr::bedSpeakerBits[i];}
            else if(onlyPcm||onlyStereo){pcmGains[i]={};continue;}}
        pcmGains[i]=gainsFor(source);}
    // Select by channel inventory, never the label or output buffer count.
    // Only the standard 2.0/5.x/7.x families with 0/2/4 overheads are admitted.
    avr::SpeakerTrimLayout trimLayout;
    for(const auto kind:{LayoutKind::stereo,LayoutKind::surround51,LayoutKind::surround71,
                        LayoutKind::atmos512,LayoutKind::atmos712,LayoutKind::atmos514,LayoutKind::atmos714}){
        const auto trimBasis=makeLayout(kind);bool same=true;unsigned directions=0;
        for(const auto& channel:basis.channels)if(!channel.isLfe){++directions;
            const auto found=std::find_if(trimBasis.channels.begin(),trimBasis.channels.end(),[&](const auto& wanted){return !wanted.isLfe&&wanted.id==channel.id;});
            if(found==trimBasis.channels.end())same=false;
        }
        const auto expected=unsigned(std::count_if(trimBasis.channels.begin(),trimBasis.channels.end(),[](const auto& channel){return !channel.isLfe;}));
        if(!same||directions!=expected)continue;
        const bool five=kind==LayoutKind::surround51||kind==LayoutKind::atmos512||kind==LayoutKind::atmos514;
        const bool isStereo=kind==LayoutKind::stereo;
        const int top=kind==LayoutKind::atmos512||kind==LayoutKind::atmos712?2:kind==LayoutKind::atmos514||kind==LayoutKind::atmos714?4:0;
        trimLayout={isStereo?0:five?2:4,top,isStereo};break;
    }
    speakerTrim.prepare(trimLayout);
    const auto catalogue=channelCatalogue();
    for(unsigned c=0;c<avr::matStaticChannels;++c){
        const auto id=avr::matStaticIds[c];const auto& direction=catalogue.channels[(size_t)findChannel(catalogue,id)];
        SceneSource source;source.kind=c==0?SceneSourceKind::lfe:SceneSourceKind::bed;
        source.pose={direction.azimuthDegrees,direction.elevationDegrees,1};
        if(c)source.directPort=findChannel(basis,id);
        matPose[c]=source.pose;matStaticGains[c]=gainsFor(source);
    }
    metadataTarget=target;pcmOnly=onlyPcm;stereoOnly=onlyStereo;basisBuffer.setSize(basisCount,block);reset();error.clear();return true;
}
bool SceneRuntime::enqueue(const ScenePoseEvent& event) noexcept
{
    if(stereoOnly||event.source<0||event.source>=voiceCount||voices[(size_t)event.source].kind!=SceneSourceKind::object
        ||!validScenePose(event.pose)||!std::isfinite(event.gain)||event.gain<0||event.gain>voices[(size_t)event.source].maximumGain
        ||!std::isfinite(event.spread)||event.spread<0||event.spread>1)return false;
    const auto timestamp=event.sample<0?publishedSample.load(std::memory_order_acquire):event.sample;
    if(timestamp<lastQueued)return false;
    const unsigned w=write.load(std::memory_order_relaxed),next=(w+1)%queue.size();
    if(next==read.load(std::memory_order_acquire))return false;
    SceneSource source;source.kind=SceneSourceKind::object;source.pose=event.pose;source.gain=event.gain;source.spread=event.spread;
    queue[w]={event.source,timestamp,gainsFor(source),event.pose,event.gain};lastQueued=timestamp;write.store(next,std::memory_order_release);return true;
}
bool SceneRuntime::process(const juce::AudioBuffer<float>& input,juce::AudioBuffer<float>& output,int samples,const avr::Frame* external) noexcept
{
    liveSources={};
    if(samples<0||samples>capacity||input.getNumSamples()<samples||output.getNumChannels()<outputCount||output.getNumSamples()<samples)return false;
    if(samples==0)return true;
    if(external)for(int n=1;n<samples;++n)if(external[n].epoch!=external[0].epoch||external[n].mat.version!=external[0].mat.version)return false;
    if(externalStream&&external&&external[0].epoch==externalEpoch
        &&bool(external[0].mat.version)!=externalMat)return false;
    if(stereoOnly&&external)for(int n=0;n<samples;++n)
    {
        const auto& frame=external[n];
        // Check the entire block before advancing nonlinear/FIR history. An
        // unsupported but well-formed object scene is silence, corrupt metadata
        // remains a fault and must not partially advance the accepted processor.
        if(!avr::validMatFrame(frame)||(frame.trueHd.version&&(!frame.objects||!avr::validTrueHdMetadata(frame.trueHd)))
           ||(frame.bedMask&~avr::supportedBedMask)||(frame.objects&&frame.bedMask)
           ||(frame.bed.codec&&(frame.objects||!frame.bedMask||!avr::validBedMetadata(frame.bed))))return false;
    }
    if(bool(external)!=externalStream || (external&&external[0].epoch!=externalEpoch))
    {
        // A new input clock cannot inherit old-object FIR state. Retain only
        // the last output value for a bounded 128-sample transition, not the FIR.
        if(nextGen)nextGen->reset();
        transitionStart=lastOutput;inputTransition=128;convolver.reset();mono.reset();if(tracked)tracked->reset();if(trackedStereo)trackedStereo->reset();externalKnown=false;
        if(measuredYaw)measuredYaw->reset();
        externalStream=external!=nullptr;externalEpoch=external?external[0].epoch:0;++epochRevision;
        externalMat=external&&external[0].mat.version!=0;
    }
    if(stereoOnly)
    {
        // Extract before Mono/XTC. A decoder's static BED inventory takes
        // precedence over the authored PCM map; no object can impersonate it.
        for(int n=0;n<samples;++n)
        {
            const auto lanes=external?avr::stereoFrontLanes(external[n]):stereoInputs;
            for(size_t ear=0;ear<2;++ear)
            {
                const int lane=lanes[ear];
                const float value=lane>=0&&lane<input.getNumChannels()?input.getSample(lane,n)*(external?1.f:stereoInputGains[ear]):0.f;
                stereoSource.setSample((int)ear,n,value);
            }
        }
    }
    const auto& selectedInput=stereoOnly?stereoSource:input;
    if(monoEnabled&&!mono.process(selectedInput.getReadPointer(0),selectedInput.getReadPointer(1),
                                  monoSource.getWritePointer(0),monoSource.getWritePointer(1),samples))
    {for(int c=0;c<outputCount;++c)output.clear(c,0,samples);return false;}
    liveSources.epoch=epochRevision;
    std::array<double,32> power{};
    const auto& sourceInput=monoEnabled?monoSource:selectedInput;
    for(int c=0;c<basisCount;++c)basisBuffer.clear(c,0,samples);
    if(stereoOnly)
    {
        for(int ear=0;ear<2;++ear)for(int n=0;n<samples;++n)
        {
            const float value=sourceInput.getSample(ear,n);if(!std::isfinite(value))return false;
            power[(size_t)ear]+=double(value)*value;
            if(stereoPorts[(size_t)ear]>=0)basisBuffer.setSample(stereoPorts[(size_t)ear],n,value);
        }

        for(unsigned i=0;i<2;++i)
            liveSources.set(i,pcmPose[i].azimuth,0,1,power[i],samples);
        if(nextGen&&!external)nextGen->upmix(sourceInput,basisBuffer,samples);
        position+=samples;publishedSample.store(position,std::memory_order_release);
        return render(output,samples);
    }
    if(external)
    {
        std::array<avr::Frame const*,32> last{};
        if(sourceInput.getNumChannels()<16)return false;
        for(int n=0;n<samples;++n)
        {
            const auto& frame=external[n];
            if(!avr::validMatFrame(frame))return false;
            const bool mat=frame.mat.version!=0;
            if(mat&&frame.mat.dynamicMask&&sourceInput.getNumChannels()<int(avr::sceneChannels))return false;
            if(frame.trueHd.version&&(!frame.objects||!avr::validTrueHdMetadata(frame.trueHd)))return false;
            if(frame.bedMask&~avr::supportedBedMask)return false;
            if(frame.objects&&frame.bedMask)return false;
            if(frame.bed.codec){
                if(frame.objects||!frame.bedMask||!avr::validBedMetadata(frame.bed))return false;
                // Direct binaural renders the complete channel scene, without a speaker downmix.
                // A speaker reduction with signalled Dolby downmix controls needs its own algorithm.
                if(metadataTarget==avr::DolbyRenderTarget::speakers&&frame.bed.hasDownmix()
                   &&(frame.bedMask&~directBedMask))return false;
            }
            if(pcmOnly&&frame.objects)
            {externalKnown=false;continue;}
            if(frame.objects&&!mat)
            {
                if(!speakerTrim.supports(frame.trim,metadataTarget))return false;
                const bool trimChanged=!externalKnown||frame.trim!=externalTrim;
                // Metadata is already sample-aligned and ramped by the decoder.
                // Cache static geometry, but preserve every event and gain sample.
                // Decoder ramps must not be quantized again on a 32-sample grid.
                for(unsigned c=0;c<16;++c)
                {
                    const auto& point=frame.points[c];
                    if(!std::isfinite(point.gain)||point.gain<0||!std::isfinite(point.x)||!std::isfinite(point.y)||!std::isfinite(point.z)
                        ||point.x<0||point.x>1||point.y<0||point.y>1||point.z< -1||point.z>1)return false;
                    const auto& old=externalPoints[c];
                    if(trimChanged||point.x!=old.x||point.y!=old.y||point.z!=old.z)
                        if(!speakerTrim.gain(frame.trim,metadataTarget,point,c,externalTrimGains[c]))return false;
                    if(externalKnown&&point.x==old.x&&point.y==old.y&&point.z==old.z)continue;
                    SceneSource source;source.kind=c==0?SceneSourceKind::lfe:SceneSourceKind::object;
                    const auto polar=avr::roomPolar(point);source.pose={polar[0],polar[1],polar[2]};source.gain=1;
                    if(!validScenePose(source.pose))return false;
                    externalGains[c]=gainsFor(source);externalPoints[c]=point;
                }
                externalTrim=frame.trim;externalKnown=true;
            }
            else if(mat){
                if(!externalKnown)externalMatKnown=0;
                for(unsigned c=avr::matStaticChannels;c<avr::sceneChannels;++c){
                    if(!avr::activeMatSource(frame.mat,c))continue;
                    const auto& point=frame.points[c];
                    if(!std::isfinite(point.gain)||point.gain<0||!std::isfinite(point.x)||!std::isfinite(point.y)||!std::isfinite(point.z)
                        ||point.x<0||point.x>1||point.y<0||point.y>1||point.z< -1||point.z>1)return false;
                    const auto bit=1u<<(c-avr::matStaticChannels);
                    const auto& old=externalPoints[c];
                    if((externalMatKnown&bit)&&point.x==old.x&&point.y==old.y&&point.z==old.z)continue;
                    SceneSource source;source.kind=SceneSourceKind::object;
                    const auto polar=avr::roomPolar(point);source.pose={polar[0],polar[1],polar[2]};source.gain=1;
                    if(!validScenePose(source.pose))return false;
                    auto weights=gainsFor(source);
                    const float directional=sparc::objects::directionalWeight({point.x,point.y,point.z});
                    // Scene uses amplitude-normalized gains. The fixed FC port
                    // already follows this layout (including a phantom centre).
                    if(directional<1.f)
                        for(int port=0;port<basisCount;++port)
                            weights[(size_t)port]=std::lerp(matStaticGains[3][(size_t)port],weights[(size_t)port],directional);
                    externalGains[c]=weights;externalPoints[c]=point;
                    externalMatKnown|=bit;
                }
                externalKnown=true;
            }
            else externalKnown=false;
            const int count=mat?int(frame.mat.dynamicMask?avr::sceneChannels:avr::matStaticChannels):frame.objects?16:frame.bedMask?9:8;
            for(int c=0;c<count;++c)
            {
                if(mat&&!avr::activeMatSource(frame.mat,unsigned(c)))continue;
                if(!frame.objects&&frame.bedMask&&!(frame.bedMask&avr::bedSpeakerBits[(size_t)c]))continue;
                const float gain=mat?(c<int(avr::matStaticChannels)?1.f:frame.points[(size_t)c].gain):
                    frame.objects?frame.points[(size_t)c].gain*externalTrimGains[(size_t)c]:1.f;
                const float value=sourceInput.getSample(c,n)*gain;if(!std::isfinite(value))return false;
                power[(size_t)c]+=double(value)*value;
                // JOC and TrueHD share LFE + 15 object lanes. LFE has no
                // position (in particular it is not PCM lane 0 / front left).
                // Keep the last audible pose if metadata moves after mute.
                if(mat || !frame.objects || (c>0 && value!=0.f))
                    last[(size_t)c]=&frame;
                const auto& gains=mat&&c<int(avr::matStaticChannels)?matStaticGains[(size_t)c]:
                    frame.objects?externalGains[(size_t)c]:pcmGains[(size_t)c];
                for(int out=0;out<basisCount;++out)if(gains[(size_t)out]!=0)basisBuffer.addSample(out,n,value*gains[(size_t)out]);
            }
        }

        for(unsigned c=0;c<last.size();++c)
        {
            if(!last[c])continue;
            const auto& frame=*last[c];
            const bool mat=frame.mat.version!=0;
            const bool object=mat?c>=avr::matStaticChannels:frame.objects&&c!=0;
            auto pose=mat?matPose[c]:pcmPose[c];
            if(object)
            {
                const auto polar=avr::roomPolar(frame.points[c]);
                pose={polar[0],polar[1],polar[2]};
            }
            liveSources.set(c,pose.azimuth,pose.elevation,pose.distance,power[c],samples,object);
        }
        if(nextGen&&nextGen->expandsBed())nextGen->upmix(sourceInput,basisBuffer,samples);
        position+=samples;publishedSample.store(position,std::memory_order_release);
        return render(output,samples);
    }
    const auto boundary=write.load(std::memory_order_acquire);
    for(int n=0;n<samples;++n)
    {
        unsigned r=read.load(std::memory_order_relaxed);
        while(r!=boundary&&queue[r].sample<=position+n)
        {
            const auto& event=queue[r];auto& v=voices[(size_t)event.voice];v.pose=event.pose;v.displayGain=event.gain;v.target=event.gains;v.remaining=720;
            for(int c=0;c<basisCount;++c)v.step[(size_t)c]=(v.target[(size_t)c]-v.current[(size_t)c])/720.f;
            r=(r+1)%queue.size();read.store(r,std::memory_order_release);
        }
        for(int i=0;i<voiceCount;++i)
        {
            auto& v=voices[(size_t)i];
            if(v.remaining>0){for(int c=0;c<basisCount;++c)v.current[(size_t)c]+=v.step[(size_t)c];if(--v.remaining==0)v.current=v.target;}
            const float sample=v.input<sourceInput.getNumChannels()?sourceInput.getSample(v.input,n):0;
            if(!std::isfinite(sample))return false;
            const double value=double(sample)*v.displayGain;
            power[(size_t)i]+=value*value;
            for(int c=0;c<basisCount;++c)if(v.current[(size_t)c]!=0)basisBuffer.addSample(c,n,sample*v.current[(size_t)c]);
        }
    }
    for(int i=0;i<voiceCount;++i)
    {
        const auto& v=voices[(size_t)i];
        liveSources.set(unsigned(i),v.pose.azimuth,v.pose.elevation,v.pose.distance,
                        power[(size_t)i],samples,v.kind==SceneSourceKind::object);
    }
    if(nextGen&&(inputCount==2||nextGen->expandsBed()))nextGen->upmix(sourceInput,basisBuffer,samples);
    position+=samples;publishedSample.store(position,std::memory_order_release);
    return render(output,samples);
}
bool SceneRuntime::render(juce::AudioBuffer<float>& output,int samples)noexcept
{
    if(!measuredYaw&&!tracked&&!trackedStereo)return finishOutput(convolver.process(basisBuffer.getArrayOfReadPointers(),basisCount,output.getArrayOfWritePointers(),outputCount,samples),output,samples);
    const bool ok=measuredYaw?measuredYaw->process(basisBuffer.getArrayOfReadPointers(),basisCount,trackedEars.getArrayOfWritePointers(),samples)
        :trackedStereo?trackedStereo->process(basisBuffer.getArrayOfReadPointers(),trackedEars.getArrayOfWritePointers(),samples)
        :tracked->process(basisBuffer.getArrayOfReadPointers(),trackedEars.getArrayOfWritePointers(),samples);
    if(ok&&tracked&&nextGen)nextGen->binaural(basisBuffer,trackedEars,samples);
    for(int c=0;c<outputCount;++c)output.clear(c,0,samples);
    for(int ear=0;ear<2;++ear)output.copyFrom(trackedOutputs[(size_t)ear],0,trackedEars,ear,0,samples);
    return finishOutput(ok,output,samples);
}
bool SceneRuntime::finishOutput(bool ok,juce::AudioBuffer<float>& output,int samples) noexcept
{
    if(!ok)return false;
    for(int n=0;n<samples;++n)
    {
        const float mix=inputTransition?float(128-inputTransition--)/128.f:1.f;
        for(int c=0;c<outputCount;++c)
        {
            const auto value=output.getSample(c,n)*mix+transitionStart[(size_t)c]*(1-mix);
            output.setSample(c,n,value);lastOutput[(size_t)c]=value;
        }
    }
    return true;
}
void SceneRuntime::reset() noexcept
{
    externalStream=false;externalEpoch=0;++epochRevision;inputTransition=0;lastOutput.fill(0);transitionStart.fill(0);mono.reset();monoSource.clear();stereoSource.clear();
    externalKnown=false;externalMat=false;externalMatKnown=0;convolver.reset();if(tracked)tracked->reset();if(trackedStereo)trackedStereo->reset();basisBuffer.clear();write.store(0);read.store(0);position=0;lastQueued=-1;publishedSample.store(0);
    if(measuredYaw)measuredYaw->reset();
    for(int i=0;i<voiceCount;++i){auto& v=voices[(size_t)i];v.pose=v.initialPose;v.displayGain=v.maximumGain;v.current=v.target=v.initial;v.step.fill(0);v.remaining=0;}
}
}
