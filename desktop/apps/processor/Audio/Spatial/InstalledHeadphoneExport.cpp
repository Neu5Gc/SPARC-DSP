#include "InstalledHeadphoneExport.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <stdexcept>

namespace xtc::spatial
{
namespace
{
void require(bool ok, const char* text) { if(!ok) throw std::runtime_error(text); }
void requireLinearMonoStage(const SpatialGraphDesign& design)
{
    const auto& c=design.configuration;
    const bool requested=!c.spatialBypassed&&c.headphoneRoom.mode!=0
        &&c.headphoneRoom.generator.monoCorrection!=generation::MonoCorrectionMode::off;
    require(!design.monoProfile&&!requested,
        "Mono correction is programme-dependent and cannot be represented by one installed impulse response. Turn Mono correction Off and apply the Renderer before exporting.");
}
void cancelled(const std::function<bool()>& test)
{ if(test && test()) throw std::runtime_error("Installed headphone export cancelled."); }
bool writeStereo(const juce::File& file, const InstalledHeadphoneImpulse& impulse,
                 const std::function<bool()>& cancel)
{
    const auto frames=impulse.ears[0].size();const auto bytes=frames*8;
    auto stream=file.createOutputStream();
    if(!stream || !stream->openedOk() || bytes>0xffffffffu-48u)return false;
    bool ok=stream->write("RIFF",4)&&stream->writeInt((int)(bytes+48))&&stream->write("WAVEfmt ",8)
        &&stream->writeInt(16)&&stream->writeShort(3)&&stream->writeShort(2)
        &&stream->writeInt(48000)&&stream->writeInt(48000*8)&&stream->writeShort(8)&&stream->writeShort(32)
        &&stream->write("fact",4)&&stream->writeInt(4)&&stream->writeInt((int)frames)
        &&stream->write("data",4)&&stream->writeInt((int)bytes);
    std::array<unsigned char,8192> data{};
    for(size_t start=0;ok&&start<frames;start+=1024)
    {
        cancelled(cancel);const auto count=std::min<size_t>(1024,frames-start);
        for(size_t n=0;n<count;++n)for(size_t ear=0;ear<2;++ear)
        {
            std::uint32_t bits=0;const float v=impulse.ears[ear][start+n];std::memcpy(&bits,&v,4);
            for(size_t k=0;k<4;++k)data[n*8+ear*4+k]=(unsigned char)(bits>>(k*8));
        }
        ok=stream->write(data.data(),count*8);
    }
    stream->flush();return ok&&stream->getStatus().wasOk();
}
}

InstalledHeadphoneImpulse renderInstalledHeadphoneImpulse(const SpatialGraphDesign& design,
    std::array<int,2> outputEars,int input,const std::function<bool()>& cancel,
    bool neutralPose,bool includeHeadphoneEq)
{
    InstalledHeadphoneImpulse result;
    try
    {
        requireLinearMonoStage(design);
        const auto& c=design.configuration;
        require(c.rawBrirPlayback&&c.destination==RenderDestination::headphones,
                "Export requires an installed Headphone BRIR graph.");
        require(input>=0&&input<design.virtualChannels&&outputEars[0]>=0&&outputEars[1]>=0
            &&outputEars[0]!=outputEars[1]&&outputEars[0]<design.physicalOutputs&&outputEars[1]<design.physicalOutputs,
            "Invalid installed headphone input/output mapping.");
        require((!design.trackedField&&!design.trackedStereo&&!design.measuredYaw)||(neutralPose&&design.sceneGraph),
                "Tracked filters change with listener pose. Disable tracking and apply a static Renderer before exporting.");
        cancelled(cancel);
        std::vector<MimoConvolver::Path> first,second;
        if(design.sceneGraph)
        {
            require(input<(int)design.sceneBasis.channels.size(),"Invalid installed Scene basis index.");
            // Scene outputs already compose MIMO, field, endpoint and virtual XTC.
            for(const auto& p:design.outputs)for(int ear=0;ear<2;++ear)
                if(p.input==input&&p.output==outputEars[(size_t)ear])first.push_back({0,ear,p.taps});
            second={{0,0,{1}},{1,1,{1}}};
        }
        else
        {
            for(const auto& p:design.binaural)if(p.input==input)first.push_back({0,p.output,p.taps});
            for(const auto& p:design.outputs)for(int ear=0;ear<2;++ear)
                if(p.output==outputEars[(size_t)ear])second.push_back({p.input,ear,p.taps});
        }
        require(!first.empty(),"No installed transfer for this direction.");
        size_t support=1;
        for(const auto& a:first)for(const auto& b:second)
            if(a.output==b.input&&!a.taps.empty()&&!b.taps.empty())support=std::max(support,a.taps.size()+b.taps.size()-1);
        require(support<=2u*MimoConvolver::maxTapsPerPath,"Installed FIR support exceeds export capacity.");
        constexpr int block=256,tailLimit=480000,tailWindow=8192;
        MimoConvolver brir,room;std::string error;
        if(!brir.prepare(1,4,block,first,error,false))throw std::runtime_error(error);
        if(!design.sceneGraph&&!room.prepare(4,2,block,second,error,false))throw std::runtime_error(error);
        const int latency=brir.latencySamples()+(design.sceneGraph?0:room.latencySamples());
        result.removedTransportSamples=latency;result.finiteSupportSamples=(int)support;
        std::array<SpatialEqCascade,2> eq;
        bool hasEq=false;
        for(size_t ear=0;ear<2;++ear)
        {
            const std::vector<PostEqBiquad> none;
            const auto& filters=includeHeadphoneEq?design.postEqFilters[c.postEq.linked?0:ear+1]:none;
            hasEq=hasEq||!filters.empty();juce::String eqError;
            if(!eq[ear].prepare(filters,eqError))throw std::runtime_error(eqError.toStdString());
            result.ears[ear].reserve(support+(hasEq?24000:0));
        }
        juce::AudioBuffer<float> in(1,block),mid(4,block),out(2,block);
        std::array<double,2> energy{},peak{},recentEnergy{},recentPeak{};
        int recentCount=0;bool settled=!hasEq;
        const int limit=(int)support+latency+(hasEq?tailLimit:0);
        for(int offset=0;offset<limit;)
        {
            cancelled(cancel);const int count=std::min(block,limit-offset);in.clear();
            if(offset==0)in.setSample(0,0,1);
            require(brir.process(in.getArrayOfReadPointers(),1,mid.getArrayOfWritePointers(),4,count)
                &&(design.sceneGraph||room.process(mid.getArrayOfReadPointers(),4,out.getArrayOfWritePointers(),2,count)),
                "Installed FIR render failed.");
            if(design.sceneGraph)for(int ear=0;ear<2;++ear)out.copyFrom(ear,0,mid,ear,0,count);
            for(size_t ear=0;ear<2;++ear)
            {
                require(eq[ear].process(out.getWritePointer((int)ear),count),"Headphone EQ render became nonfinite.");
                for(int n=0;n<count;++n)if(offset+n>=latency)
                {
                    const double v=out.getSample((int)ear,n);result.ears[ear].push_back((float)v);
                    energy[ear]+=v*v;peak[ear]=std::max(peak[ear],std::abs(v));
                    if(offset+n>=latency+(int)support){recentEnergy[ear]+=v*v;recentPeak[ear]=std::max(recentPeak[ear],std::abs(v));}
                }
            }
            const int tailStart=std::max(offset,latency+(int)support);
            recentCount+=std::max(0,offset+count-tailStart);offset+=count;
            if(hasEq&&recentCount>=tailWindow)
            {
                settled=true;
                for(size_t ear=0;ear<2;++ear)settled=settled
                    &&recentEnergy[ear]<=std::max(1e-30,energy[ear]*1e-12)
                    &&recentPeak[ear]<=std::max(1e-30,peak[ear]*1e-7);
                if(settled)break;
                recentEnergy={};recentPeak={};recentCount=0;
            }
        }
        require(settled,"Headphone IIR tail did not settle within 10 seconds; export rejected instead of silently truncating.");
        result.renderedEqTailSamples=(int)result.ears[0].size()-(int)support;
    }
    catch(const std::exception& e){result.ears={};result.error=juce::String::fromUTF8(e.what());}
    return result;
}

bool exportInstalledHeadphoneFilters(const SpatialGraphDesign& design,std::array<int,2> outputs,
    bool bypassed,const juce::File& directory,juce::String& error,const std::function<bool()>& cancel,
    bool neutralPose,bool includeHeadphoneEq)
{
    try
    {
        requireLinearMonoStage(design);
        require(design.configuration.rawBrirPlayback&&design.configuration.destination==RenderDestination::headphones
            &&!(design.sceneGraph?design.outputs:design.binaural).empty(),"No installed Headphone BRIR filters to export.");
        require((!design.trackedField&&!design.trackedStereo&&!design.measuredYaw)||(neutralPose&&design.sceneGraph),
            "Disable tracking and apply a static Renderer before export. Neutral filters are never substituted for the live pose.");
        require(directory!=juce::File()&&!directory.exists(),"Choose a new export folder; existing files are never overwritten.");
        cancelled(cancel);require(directory.createDirectory().wasOk(),"Cannot create export folder.");
        const auto marker=directory.getChildFile("INCOMPLETE.txt");
        require(marker.replaceWithText("Export is incomplete. Do not use these filters."),"Cannot create export marker.");
        auto root=std::make_unique<juce::DynamicObject>();juce::Array<juce::var> entries;
        const auto layout=design.sceneGraph?design.sceneBasis:makeLayout(design.configuration.virtualLayout);
        root->setProperty("formatVersion",3);
        root->setProperty("sceneGraph",design.sceneGraph);
        root->setProperty("sourceMimoSha256",design.configuration.sourceMimoSha256);
        root->setProperty("sourceMimoIncluded",design.configuration.correctionMode==3||design.configuration.correctionMode==4);
        root->setProperty("listenerPose",neutralPose?"neutral reference: rotation 0,0,0 degrees; translation 0,0,0 metres; live pose excluded":"static installed generation; dynamic tracked export rejected");root->setProperty("sampleRate",48000);
        root->setProperty("rotationDegrees",juce::Array<juce::var>{0,0,0});
        root->setProperty("translationMetres",juce::Array<juce::var>{0,0,0});
        root->setProperty("trackedGraphAtCapture",design.trackedField!=nullptr||design.trackedStereo!=nullptr||design.measuredYaw!=nullptr);
        root->setProperty("bypassedAtCapture",bypassed);root->setProperty("appliedGainDb",design.appliedGainDb);
        root->setProperty("headphoneEqIncluded",includeHeadphoneEq&&design.configuration.rawHeadphoneEqEnabled);
        root->setProperty("headphoneEqExportRequested",includeHeadphoneEq);
        root->setProperty("scope",design.sceneGraph?"Installed Scene direction basis -> composed source MIMO / BRIR field including early and late reflections / endpoint transfer -> Headphone EQ. Excludes source panning, source/Atmos gain, common engine makeup, downstream hardware EQ/RC/TR, protection and device buffers. Basis count is independent of live PCM input count. Stored filters exported even if bypassed.":"Installed BUS1 direction -> BRIR/downmix -> optional simulated XTC/room -> installed gain -> Headphone EQ. Excludes Upmix/VST3, C/D routing, hardware EQ/RC/TR, output protection and device buffers. Stored filters are exported even if bypassed; bypass state is recorded separately.");
        root->setProperty("timing","WAV origin preserves FIR recording/model delays; implementation convolution block delay is removed, never direct-peak trimmed or normalized. Each file: channel 1 left ear, channel 2 right ear.");
        if(!includeHeadphoneEq)root->setProperty("scope",root->getProperty("scope").toString().replace(" -> Headphone EQ"," -> before headphone EQ").replace(" -> installed gain -> Headphone EQ"," -> installed gain, before headphone EQ")+" Headphone EQ deliberately excluded in this stage.");
        root->setProperty("eqTailPolicy","Finite rendering of installed IIR: last 8192-sample tail block energy <= -120 dB total and peak <= -140 dB peak. Reject after 10 seconds; residual infinite tail is not mathematically zero.");
        root->setProperty("installedReport",design.report);
        juce::String csv="basis_input_1based,direction,file,left_channel,right_channel\n";
        for(int input=0;input<design.virtualChannels;++input)
        {
            const auto& paths=design.sceneGraph?design.outputs:design.binaural;
            if(std::none_of(paths.begin(),paths.end(),[&](const auto& p){return p.input==input&&!p.taps.empty()&&(!design.sceneGraph||p.output==outputs[0]||p.output==outputs[1]);}))continue;
            cancelled(cancel);const auto result=renderInstalledHeadphoneImpulse(design,outputs,input,cancel,neutralPose,includeHeadphoneEq);
            require((bool)result,result.error.toRawUTF8());
            const juce::String id=input<(int)layout.channels.size()?juce::String(layout.channels[(size_t)input].id):"BUS1_"+juce::String(input+1);
            const auto name=juce::File::createLegalFileName(juce::String(input+1).paddedLeft('0',2)+"_"+id+"_installed.wav");
            require(writeStereo(directory.getChildFile(name),result,cancel),"Could not write installed stereo WAV.");
            auto entry=std::make_unique<juce::DynamicObject>();entry->setProperty("input1Based",input+1);entry->setProperty("direction",id);
            entry->setProperty("file",name);entry->setProperty("samples",(int)result.ears[0].size());
            entry->setProperty("finiteSupportSamples",result.finiteSupportSamples);entry->setProperty("eqTailSamples",result.renderedEqTailSamples);
            entry->setProperty("removedRenderTransportSamples",result.removedTransportSamples);
            entries.add(juce::var(entry.release()));csv+=juce::String(input+1)+","+id+","+name+",1,2\n";
        }
        require(!entries.isEmpty(),"No installed direction filters found.");root->setProperty("directions",entries);
        require(directory.getChildFile("channels.csv").replaceWithText(csv),"Could not write channel map.");
        require(directory.getChildFile("installed.json").replaceWithText(juce::JSON::toString(juce::var(root.release()))),"Could not write export manifest.");
        cancelled(cancel);require(marker.deleteFile(),"Could not complete export marker.");error.clear();return true;
    }
    catch(const std::exception& e){error=juce::String::fromUTF8(e.what());return false;}
}
}
