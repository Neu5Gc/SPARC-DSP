// SPDX-License-Identifier: AGPL-3.0-only
#include "AppTest.h"
#include "Audio/Spatial/IrExport.h"
#include "Audio/Spatial/PreparedBrirSourceCache.h"
#include "Audio/Spatial/RendererPreset.h"
#include "Audio/Spatial/SpatialGraphArchive.h"
#include "Math/PreparedFftButterflies.h"
#include "Spatialization/HeadTurnPlayback.h"
#include "Spatialization/RetargetableBrirLongTail.h"
#include "Spatialization/RetargetableBrirSimd.h"
#include "Spatialization/SpatialSharedHrtf.h"
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <complex>
#include <cstdint>
#include <initializer_list>
#include <limits>
#include <memory>
#include <optional>
#include <random>
#include <utility>
#include <vector>

using namespace sparc::test;

namespace
{
using namespace xtc;
using namespace xtc::spatial;

SpatialGraphDesign roundTrip(const SpatialGraphDesign&);

RoutingState outputs(std::initializer_list<const char*> roles={"HPL","HPR"})
{
    RoutingState r;
    for(auto id:roles)
    {
        OutputChannelConfig o;o.speakerPosition=id;
        o.role=o.speakerPosition.startsWith("HP")?OutputRole::headphone:
               o.speakerPosition=="SUB1"?OutputRole::lfe:OutputRole::speaker;
        if(o.role==OutputRole::headphone)o.source=o.speakerPosition=="HPL"?OutputSourceSelect::programBusLeft:OutputSourceSelect::programBusRight;
        r.outputChannels.push_back(o);
    }
    return r;
}

SpatialConfiguration scene()
{
    SpatialConfiguration c;
    c.enabled=c.projectWorkflow=c.rawBrirPlayback=c.roleManagedOutputs=c.fixedRmsGain=true;
    c.sharedModel=c.speakerXtcEnabled=false;c.inputCount=2;c.upmixMode=UpmixMode::routingOnly;
    c.rendererMode=RendererMode::spatial;c.destination=RenderDestination::headphones;
    c.virtualLayout=c.listeningLayout=LayoutKind::stereo;
    c.brirPreparation.alignDirectSound=c.brirPreparation.bassEnabled=false;
    c.filterLatency.mode=0;c.field.enabled=true;c.field.mode=0;c.brirPlaybackTaps=8192;
    c.matrix={{0,"FL",1},{1,"FR",1}};
    return c;
}

void writeWav(const juce::File& file,int rate,int length,int side,int onset=400)
{
    juce::AudioBuffer<float> x(2,length);x.clear();
    x.setSample(side,onset,.75f);x.setSample(1-side,onset+9,.24f);x.setSample(side,743,.08f);
    x.setSample(1-side,1100,-.04f);x.setSample(side,length-1,.015f);
    std::unique_ptr<juce::OutputStream> stream=file.createOutputStream();
    juce::WavAudioFormat wav;
    auto writer=wav.createWriterFor(stream,juce::AudioFormatWriterOptions{}.withSampleRate(rate).withNumChannels(2).withBitsPerSample(32));
    check(writer&&writer->writeFromAudioSampleBuffer(x,0,length),"Write WAV");
}

SpatialConfiguration measured(const juce::File& folder)
{
    auto c=scene();
    for(int i=0;i<2;i++)
    {
        BrirAssignment a;a.channelId=i?"FR":"FL";
        auto file=folder.getChildFile(a.channelId+".wav");writeWav(file,48000,8192,i);
        a.stereoFile=file.getFullPathName();a.hasMeasuredDirection=true;
        a.azimuthDegrees=i?-43:42;a.elevationDegrees=i?14:12;a.distanceMetres=i?1.6:1.8;
        c.virtualBrirs.push_back(a);
    }
    return c;
}

std::shared_ptr<SpatialGraph> prepare(SpatialGraphDesign d)
{
    check(bool(d),d.error.toStdString());
    auto g=std::make_shared<SpatialGraph>();juce::String error;
    if(!g->prepare(std::move(d),1024,nullptr,error))throw Failure(error.toStdString());
    return g;
}

void exportStage(const std::shared_ptr<const SpatialGraph>& g,IrExportStage stage,const juce::File& folder)
{
    IrExportSnapshot snapshot;snapshot.graph=g;snapshot.spatialEnabled=true;
    juce::String error;
    if(!exportIrSnapshot(snapshot,stage,folder,error))throw Failure(error.toStdString());
    check(folder.getChildFile("COMPLETE.txt").existsAsFile(),"Completed export");
}

juce::AudioBuffer<float> readWav(const juce::File& file)
{
    juce::AudioFormatManager formats;formats.registerBasicFormats();
    std::unique_ptr<juce::AudioFormatReader> reader(formats.createReaderFor(file));
    check(reader&&reader->numChannels==2&&reader->sampleRate==48000,"Stereo export");
    juce::AudioBuffer<float> b(2,(int)reader->lengthInSamples);
    check(reader->read(&b,0,b.getNumSamples(),0,true,true),"Read WAV");return b;
}

SpatialGraphDesign physical()
{
    auto c=scene();c.inputCount=12;c.directPcmSideSurround=true;c.rendererMode=RendererMode::direct;
    c.field.enabled=false;c.scene.redirectBass=false;c.destination=RenderDestination::speakers;
    auto r=outputs({"FL","FR","FC","SUB1","SL","SR","BL","BR","TFL","TFR","TBL","TBR"});
    auto& e=r.outputChannels[0].endpoint;e.positioned=true;e.azimuth=10;e.id="left-monitor";
    return designSpatialGraph(c,r);
}

void receiver(bool mat)
{
    auto g=prepare(physical());
    check(g->design().sceneBasis.channels[0].id=="left-monitor","Physical identity retained");
    juce::AudioBuffer<float> x(32,1024);x.clear();x.setSample(0,193,1);
    check(g->process(x,1024),"Authored BED");
    const int at=193+g->latencySamples();
    checkNear(g->output().getSample(0,at),1,1e-5,"Authored FL");
    std::vector<avr::Frame> frames(1024);
    for(auto& f:frames)
    {
        f.epoch=1;
        if(mat){f.objects=true;f.mat.version=1;f.mat.staticMask=4095;}
        else f.pcmChannels=2;
    }
    x.clear();x.setSample(mat?1:0,193,1);
    check(g->process(x,1024,frames.data()),"Decoded BED");
    for(int i=0;i<12;i++)checkNear(g->output().getSample(i,at),i==0?1:0,1e-5,"Receiver port "+std::to_string(i));
}

void speakerTrim()
{
    auto g=prepare(physical());
    std::vector<avr::Frame> frames(1024);
    for(auto& f:frames)
    {
        f.objects=true;f.trim.wire=2;f.trim.global=2;
        auto& trim=f.trim.configs[8];trim.mode=2;trim.presence=4;trim.codes[2]=8;
        f.points[1]={.5f,.5f,1,1};
    }
    juce::AudioBuffer<float> x(32,1024);x.clear();x.setSample(1,193,1);
    check(g->process(x,1024,frames.data()),"Recognise physical 7.1.4 trim");
    double sum=0;for(int i=0;i<12;++i)sum+=g->output().getSample(i,193+g->latencySamples());
    checkNear(sum,std::pow(10.,-6./20),1e-5,"7.1.4 object height trim");
}

void stereoPrefix()
{
    ScopedFolder dir;auto c=measured(dir.path);
    c.field.enabled=false;c.stereoListening=c.stereoXtc=c.headphoneRoom.useSpeakerGenerator=true;
    c.headphoneRoom.mode=1;c.headphoneRoom.physicalReferencePlayback=true;
    c.filterLatency.mode=3;c.filterLatency.manualBrirTrimMs=2;
    auto d=designSpatialGraph(c,outputs());
    check(d&&d.virtualXtcTrim[0]==96,"Fixed XTC bank trim "+d.error.toStdString());
    auto g=prepare(std::move(d));auto dest=dir.path.getChildFile("trim");
    exportStage(g,IrExportStage::timePrepared,dest);
    auto wave=readWav(dest.getChildFile("01_FL_BRIR.wav"));
    checkNear(wave.getNumSamples(),8096,0,"Trimmed WAV frames");
    checkNear(wave.getSample(0,304),.75,1e-6,"Trimmed FL onset");
    checkNear(g->design().appliedBrirTrimSamples,96,0,"Applied prefix");
    checkNear(g->design().suggestedBrirTrimSamples,160,0,"Suggested prefix");
    checkNear(g->latencySamples(),256+g->design().referenceDelaySamples,0,"H*C already includes its plant origin");
    auto archived=roundTrip(g->design());
    check(!archived.preparedSource&&archived.appliedBrirTrimSamples==96&&archived.suggestedBrirTrimSamples==160,
          "Prefix metadata survives without the optional cache");

    // The earlier centre affects Scene timing but never the FL/FR audition bank.
    c.field.enabled=true;c.stereoListening=c.stereoXtc=false;c.filterLatency.mode=2;c.filterLatency.manualBrirTrimMs=0;
    c.virtualLayout=c.listeningLayout=LayoutKind::lrc;
    const auto centre=dir.path.getChildFile("FC.wav");writeWav(centre,48000,8192,0,304);
    c.virtualBrirs.push_back({"FC",centre.getFullPathName()});
    const auto multi=designSpatialGraph(c,outputs());
    check(bool(multi),multi.error.toStdString());
    checkNear(multi.appliedBrirTrimSamples,64,0,"Scene prefix from FC");
    checkNear(multi.virtualXtcTrim[0],160,0,"Separate FL/FR prefix");
    checkNear(multi.targetReferenceSamples.brirLead,240,0,"Only the Scene target adds its own lead");
}

void earPair()
{
    ScopedFolder dir;auto c=measured(dir.path);
    c.rawHeadphoneEqEnabled=c.postEq.enabled=true;c.postEq.linked=false;c.postEq.manual[1].gainDb=-6;
    auto g=prepare(designSpatialGraph(c,outputs({"HPL","HPR","FL","FR"})));
    auto dest=dir.path.getChildFile("installed");exportStage(g,IrExportStage::installedHeadphone,dest);
    auto wave=readWav(dest.getChildFile("01_FL_installed.wav"));
    juce::AudioBuffer<float> x(2,1024);x.clear();x.setSample(0,0,1);check(g->process(x,1024),"Render FL");
    checkNear(wave.getSample(0,400),.75*std::pow(10.,-.3),1e-5,"Left EQ");
    for(int ear=0;ear<2;ear++)for(int n=0;n<512;n++)
        checkNear(wave.getSample(ear,n),g->output().getSample(ear,MimoConvolver::partitionSize+n),1e-5,"WAV vs rendered");
}

void geometry()
{
    ScopedFolder dir;auto g=prepare(designSpatialGraph(measured(dir.path),outputs()));
    for(auto stage:{IrExportStage::rawAttachments,IrExportStage::timePrepared})
    {
        auto dest=dir.path.getChildFile(juce::String((int)stage));exportStage(g,stage,dest);
        auto files=juce::JSON::parse(dest.getChildFile("manifest.json"))["files"];
        check(files.size()==2,"Two measured directions");
        for(int i=0;i<2;i++)
        {
            const auto& a=g->design().configuration.virtualBrirs[(size_t)i];
            checkNear((double)files[i]["azimuthDegrees"],a.azimuthDegrees,1e-6,"Export azimuth");
            checkNear((double)files[i]["elevationDegrees"],a.elevationDegrees,1e-6,"Export elevation");
            checkNear((double)files[i]["distanceMetres"],a.distanceMetres,1e-6,"Export distance");
        }
    }
    auto legacy=g->design().configuration;
    for(auto& a:legacy.virtualBrirs)a.hasMeasuredDirection=false;
    const auto dest=dir.path.getChildFile("nominal");
    exportStage(prepare(designSpatialGraph(legacy,outputs())),IrExportStage::rawAttachments,dest);
    auto files=juce::JSON::parse(dest.getChildFile("manifest.json"))["files"];
    checkNear((double)files[0]["azimuthDegrees"],30,1e-6,"Unmeasured FL keeps nominal direction");
    checkNear((double)files[0]["distanceMetres"],1,1e-6,"Unmeasured FL keeps nominal range");
}

void completePreset()
{
    ScopedFolder dir;auto c=measured(dir.path);c.continuousBrir=true;c.field.mode=1;
    RendererPreset preset;preset.responses=c.virtualBrirs;preset.taps=8192;
    SpatialConfiguration next;juce::String error;
    if(!configureRendererPreset(c,preset,RendererInput::existing,"",false,next,error))throw Failure(error.toStdString());
    auto g=prepare(designSpatialGraph(next,outputs()));
    check(!g->design().trackedField&&c.continuousBrir,"Package must use supplied field without changing original");
    const auto saved=juce::JSON::toString(serialise(next));
    preset.responses.pop_back();
    check(!configureRendererPreset(c,preset,RendererInput::existing,"",false,next,error),"Incomplete preset rejected");
    checkText(juce::JSON::toString(serialise(next)),saved,"Rejected package preserved draft");
    check(g->design().configuration.virtualBrirs.size()==2&&c.continuousBrir,"Prior graph and preference preserved");
}

void firMessages()
{
    ScopedFolder dir;
    SpatialConfiguration c;c.rendererMode=RendererMode::direct;c.enabled=c.explicitOutputRouting=true;
    c.spatialToVirtual={{0,0,1}};
    PreparedOutputMatrices m;juce::String error;
    const auto tryFile=[&](int rate,int length,int channel)
    {
        const auto file=dir.path.getChildFile(juce::String(rate)+"-"+juce::String(length)+".wav");
        if(!file.existsAsFile())writeWav(file,rate,length,0);
        c.virtualToHardware={{0,1,1,file.getFullPathName(),channel}};
        return m.prepare(c,2,256,error);
    };
    check(tryFile(48000,131073,0),"Valid long FIR");
    const auto rateOk=tryFile(44100,131073,0);
    check(!rateOk&&error.contains("48 kHz")&&!error.contains("131072")&&error.contains(juce::String::fromUTF8("선택")),"Rate guidance: "+error.toStdString());
    check(!tryFile(48000,131073,2)&&error.contains(juce::String::fromUTF8("채널")),"Absent file channel");
    check(!tryFile(48000,MimoConvolver::maxTapsPerPath+1,0)&&error.contains(juce::String(MimoConvolver::maxTapsPerPath)),"Current length limit");
    check(!tryFile(48000,MimoConvolver::maxTapsPerPath,0)&&error.contains(juce::String::fromUTF8("메모리")),"Separate memory limit");
    check(m.filters()->d[0].taps.size()==131073,"Rejection retained old FIR");
}

void builtinLatency()
{
    auto c=scene();auto d=designSpatialGraph(c,outputs());
    check(bool(d),d.error.toStdString());
    auto reference=buildSpatialSharedHrtfs(d.sceneBasis);
    check(bool(reference),reference.error.toStdString());
    auto g=prepare(std::move(d));
    const int guard=(int)std::lround(reference.commonHeadCentreSample);
    checkNear(guard,512,0,"Shared model guard");
    checkNear(g->latencySamples(),MimoConvolver::partitionSize+guard,0,"Built-in total latency");
    checkNear(g->stageDiagnostics()[1].latencySamples,g->latencySamples(),0,"Stage timing");
    auto replay=prepare(roundTrip(g->design()));
    check(replay->latencySamples()==g->latencySamples(),"Archived guard");
    juce::AudioBuffer<float> x(2,1024);x.clear();x.setSample(0,0,1);
    check(g->process(x,1024)&&replay->process(x,1024),"Render built-in HRTF");
    for(int n=0;n<768;++n)
    {
        const auto sample=g->output().getSample(0,n+256);
        checkNear(sample,reference.responses.front().ears[0][(size_t)n],2e-5,"Guard must not delay the samples twice");
        checkNear(replay->output().getSample(0,n+256),sample,1e-6,"Archive output");
    }
    c.stereoListening=true;c.field.enabled=false;
    check(prepare(designSpatialGraph(c,outputs()))->design().referenceDelaySamples==0,"No HRTF guard on dry stereo");
}

SpatialGraphDesign roundTrip(const SpatialGraphDesign& d)
{
    ScopedFolder dir;const auto path=dir.path.getChildFile("scene.bin");
    SpatialGraphDesign restored;juce::String error;
    if(!saveSpatialGraph(path,d,error)||!loadSpatialGraph(path,restored,error))throw Failure(error.toStdString());
    return restored;
}

void receiverControls()
{
    auto restored=prepare(roundTrip(physical()));
    check(restored->design().sceneBasis.channels.front().id=="left-monitor","Archive preserves endpoint ID");
    juce::AudioBuffer<float> x(32,1024);x.clear();x.setSample(0,200,1);
    std::vector<avr::Frame> frames(1024);
    for(auto& f:frames)f.pcmChannels=2;
    check(restored->process(x,1024,frames.data()),"Restored receiver");
    checkNear(restored->output().getSample(0,200+restored->latencySamples()),1,1e-5,"Restored BED FL");

    auto c=scene();c.rendererMode=RendererMode::direct;c.destination=RenderDestination::speakers;
    c.field.enabled=false;c.scene.redirectBass=false;
    c.scene.sources={{"voice",0,SceneSourceKind::object,{30,0,1},1,0}};
    auto r=outputs({"FR","FC",""});
    auto& free=r.outputChannels[2].endpoint;free.positioned=true;free.azimuth=95;free.id="FL";
    auto g=prepare(designSpatialGraph(c,r));
    check(g->process(x,1024,frames.data()),"Missing FL fallback");
    const int at=200+g->latencySamples();
    check(g->output().getSample(1,at)>.5f&&g->output().getSample(2,at)>0,"Pan over FC and free speaker, ignore ID");
    r.outputChannels[2].speakerPosition="FC";
    auto duplicate=designSpatialGraph(c,r);
    SpatialGraph rejected;juce::String error;
    check(!duplicate||(!rejected.prepare(std::move(duplicate),1024,nullptr,error)&&error.isNotEmpty()),"Reject duplicate receiver role");

    for(auto& f:frames)
    {
        f={};f.objects=true;f.mat.version=1;f.mat.staticMask=1u<<8;f.mat.dynamicMask=1;
        f.points[12]={0,0,0,1};
    }
    x.clear();x.setSample(8,200,1);x.setSample(12,300,1);
    restored->reset();check(restored->process(x,1024,frames.data()),"MAT height and object");
    checkNear(restored->output().getSample(8,200+restored->latencySamples()),1,1e-5,"Static top front");
    const float centre=restored->output().getSample(2,300+restored->latencySamples());
    check(centre>.1f&&centre<.3f,"Dynamic object still interpolates over displaced FL and FC");
}

void earControls()
{
    ScopedFolder dir;auto c=measured(dir.path);
    for(const auto& r:{outputs({"HPL","HPR","HPL","HPR"}),outputs({"FL","FR","HPL","HPR"}),outputs({"FR","FL"})})
    {
        auto g=prepare(designSpatialGraph(c,r));
        const auto first=r.outputChannels.front().speakerPosition;
        const int left=first=="HPL"?0:first=="FL"?2:1;
        check(g->earOutputIndices()==std::array<int,2>{left,left==1?0:left+1},"Ear priority and speaker fallback");
    }
    auto r=outputs({"HPL","HPR","FL","FR"});
    r.outputChannels[2].endpoint.bassSupport=true;
    auto dry=prepare(designSpatialGraph(c,r));
    c.rawHeadphoneEqEnabled=c.postEq.enabled=true;c.postEq.manual[0].gainDb=-6;
    auto eq=prepare(designSpatialGraph(c,r));
    juce::AudioBuffer<float> x(2,1024);x.clear();x.setSample(0,0,1);
    check(dry->process(x,1024)&&eq->process(x,1024),"Separate bass output");
    const float peak=dry->output().getMagnitude(2,0,1024);
    check(peak>1.e-5f,"Excited bass output");
    checkNear(eq->output().getMagnitude(2,0,1024),peak,1e-6,"Headphone EQ must leave the FL bass send unchanged");
}

void convolution()
{
    using M=MimoConvolver;
    using R=RetargetableBrirConvolver;
    const std::array<int,5> blocks{1,63,129,257,509};
    for(int length:{1,257,131073})
    {
        std::vector<float> h((size_t)length);
        for(int i=0;i<length;i++)h[(size_t)i]=(float)(i%17-8)*.001f;
        h.front()=.5f;h.back()=.25f;
        const int lag=length==1?0:256,n=length+lag+530;
        std::vector<float> x(n),y(n);std::vector<double> direct(n);
        for(int start:{0,127,255,513})
        {
            x[start]=(start==0?1.f:-.3f);
            for(int k=0;k<length;k++)direct[start+lag+k]+=double(x[start])*h[k];
        }
        M m;std::string error;
        if(!m.prepare(1,1,509,{{0,0,h}},error))throw Failure(error);
        checkNear(m.latencySamples(),lag,0,"Declared MIMO latency");
        if(length>131072)check(m.executionStats().longTailPartitionSize==4096,"Exercise long tail");
        for(int i=0,j=0;i<n;++j)
        {
            auto count=std::min(n-i,blocks[j%blocks.size()]);const auto* in=x.data()+i;auto* out=y.data()+i;
            check(m.process(&in,1,&out,1,count),"Variable MIMO block");i+=count;
        }
        auto first=std::find_if(y.begin(),y.end(),[](float v){return std::abs(v)>.01f;});
        check(first-y.begin()==lag,"Measured MIMO latency");
        for(int i=0;i<n;++i)if(!std::isfinite(y[i])||std::abs(y[i]-direct[i])>2e-5)
            throw Failure("Direct convolution mismatch at "+std::to_string(i));
    }
    R r;R::Bank bank;bank.listenerStates=2;bank.responses.resize(2);
    for(int j=0;j<2;j++)for(auto& h:bank.responses[j].ears){h.resize(257);h[0]=j?.5f:1.f;h[256]=j?-.5f:.25f;}
    std::string error;if(!r.prepare(1,256,bank,error))throw Failure(error);
    float x[256],y[256],z[256];std::fill_n(x,256,1.f);
    const float* in=x;float* out[]{y,z};
    check(r.latencySamples()==256&&r.process(&in,1,out,256),"BRIR latency");
    checkNear(y[255],0,1e-6,"No early signal");
    check(r.setListenerState(1)&&r.process(&in,1,out,256),"Retarget");
    checkNear(y[0],1,1e-6,"First BRIR sample");
    check(r.process(&in,1,out,256),"Retained history");
    for(int i=0;i<256;i++)for(auto* ear:out)checkNear(ear[i],1.25*(1.-(i+1)/256.),2e-5,"Listener blend");
}

#if defined(__aarch64__) || defined(_M_X64) || defined(__x86_64__)
using Bin=std::complex<float>;

// Independent reference. The volatile products forbid a fused multiply-add
// here, so fusing in the vector path cannot be hidden by the build flags.
void multiplyAdd(Bin& output,Bin x,Bin h)
{
    const volatile float rr=x.real()*h.real(),ii=x.imag()*h.imag(),ri=x.real()*h.imag(),ir=x.imag()*h.real();
    const volatile float real=rr-ii,imaginary=ri+ir;
    output={output.real()+real,output.imag()+imaginary};
}

struct SimdError
{
    double absolute=0;std::int64_t ulp=0;
    static std::int64_t order(float v)
    {const auto b=std::bit_cast<std::int32_t>(v);return b<0?std::int64_t{std::numeric_limits<std::int32_t>::min()}-b:b;}
    void compare(const std::vector<Bin>& actual,const std::vector<Bin>& expected,const std::string& what)
    {
        for(size_t i=0;i<actual.size();++i)for(int part=0;part<2;++part)
        {
            const float a=part?actual[i].imag():actual[i].real(),e=part?expected[i].imag():expected[i].real();
            check(std::isfinite(a)&&std::isfinite(e),what+": finite at "+std::to_string(i));
            absolute=std::max(absolute,std::abs(double(a)-double(e)));
            ulp=std::max(ulp,std::abs(order(a)-order(e)));
            check(std::bit_cast<std::uint32_t>(a)==std::bit_cast<std::uint32_t>(e),
                what+": bin "+std::to_string(i)+" differs, max abs "+std::to_string(absolute)+", max ULP "+std::to_string(ulp));
        }
    }
};

constexpr int simdValueKinds=5;
float simdValue(std::mt19937& random,int kind)
{
    const float v=(float)((double)random()/2147483648.-1.);
    switch(kind)
    {
        case 0:return v;                                         // audio range
        case 1:return -std::abs(v)-.01f;                         // all negative
        case 2:return std::ldexp(v,-60-(int)(random()%40));      // products are denormal or vanish
        case 3:return std::ldexp(v,(int)(random()%81)-40);       // wide finite range, cancellation
        default:return random()%3?std::copysign(0.f,v):v;        // signed zeros
    }
}

// The scalar butterfly of every caller, unfused like multiplyAdd above.
void butterfly(Bin& first,Bin& second,Bin w,bool inverse)
{
    if(inverse)w=std::conj(w);
    const Bin even=first,value=second;
    const volatile float rr=w.real()*value.real(),ii=w.imag()*value.imag(),ri=w.real()*value.imag(),ir=w.imag()*value.real();
    const volatile float real=rr-ii,imaginary=ri+ir;
    first={even.real()+real,even.imag()+imaginary};second={even.real()-real,even.imag()-imaginary};
}

// Every stage width, unaligned, with the values around both halves untouched.
// Then whole transforms, where one wrong bit in any stage would spread.
void fftButterflies()
{
    using xtc::detail::preparedFftButterflies;
#if defined(__aarch64__)
    const auto handled=[](int half){return half;};
#else
    const auto handled=[](int half){return half&~1;};
#endif
    constexpr int guard=5;
    std::mt19937 random(0x5baf);
    SimdError error;
    for(const bool flush:{false,true})
    {
        std::optional<juce::ScopedNoDenormals> noDenormals;if(flush)noDenormals.emplace(); // the audio thread's mode
        for(int kind=0;kind<simdValueKinds;++kind)for(const bool inverse:{false,true})
        {
            const auto where=" kind "+std::to_string(kind)+(inverse?" inverse":" forward")+(flush?" flushed":"");
            const auto make=[&](int count)
            {std::vector<Bin> v((size_t)count);for(auto& z:v)z={simdValue(random,kind),simdValue(random,kind)};return v;};
            for(int half:{0,1,2,3,4,5,7,8,9,16,128,256,512})for(int start:{0,1,3})
            {
                const auto name="Butterflies half "+std::to_string(half)+" start "+std::to_string(start)+where;
                const auto before=make(start+2*half+guard),twiddles=make(half+1);
                auto actual=before,expected=before;
                check(preparedFftButterflies(actual.data(),start,half,twiddles.data()+1,inverse,false)==0,name+": disabled");
                error.compare(actual,before,name+" disabled");
                check(preparedFftButterflies(actual.data(),start,half,twiddles.data()+1,inverse,true)==handled(half),name+": handled count");
                for(int k=0;k<handled(half);++k)
                    butterfly(expected[(size_t)(start+k)],expected[(size_t)(start+half+k)],twiddles[(size_t)(k+1)],inverse);
                error.compare(actual,expected,name);
            }
            for(int size:{2,256,512,1024})
            {
                auto actual=make(size),expected=actual;
                for(int half=1;half<size;half*=2)
                {
                    std::vector<Bin> w((size_t)half);
                    for(int k=0;k<half;++k)
                    {const double a=-3.14159265358979323846*k/half;w[(size_t)k]={(float)std::cos(a),(float)std::sin(a)};}
                    for(int start=0;start<size;start+=2*half)
                    {
                        for(int k=preparedFftButterflies(actual.data(),start,half,w.data(),inverse,true);k<half;++k)
                            butterfly(actual[(size_t)(start+k)],actual[(size_t)(start+half+k)],w[(size_t)k],inverse);
                        for(int k=0;k<half;++k)
                            butterfly(expected[(size_t)(start+k)],expected[(size_t)(start+half+k)],w[(size_t)k],inverse);
                    }
                }
                error.compare(actual,expected,"Transform "+std::to_string(size)+where);
            }
        }
    }
    checkNear(error.absolute,0,0,"Maximum absolute error");checkNear((double)error.ulp,0,0,"Maximum ULP error");
}

// Bit-exact against the scalar definition, including the bins around the range:
// one bin before (an unaligned start) and several after must stay untouched.
void brirSimd()
{
    using namespace retarget_detail;
#if defined(__aarch64__)
    check(supportsWide(),"NEON is always available on ARM64");
#endif
    if(!supportsWide())return;
    constexpr int first=1,guard=5;
    std::mt19937 random(0x5bac);
    const auto value=[&](int kind){return simdValue(random,kind);};
    SimdError error;
    for(const bool flush:{false,true})
    {
        std::optional<juce::ScopedNoDenormals> noDenormals;if(flush)noDenormals.emplace(); // the audio thread's mode
        for(int kind=0;kind<simdValueKinds;++kind)for(int count:{0,1,2,3,4,5,7,8,9,17,129,513})
        {
            const auto where=" kind "+std::to_string(kind)+" count "+std::to_string(count)+(flush?" flushed":"");
            const auto make=[&]{std::vector<Bin> v((size_t)(first+count+guard));for(auto& z:v)z={value(kind),value(kind)};return v;};
            const auto x=make(),xp=make(),hl=make(),hr=make(),oldl=make(),oldr=make();
            std::array<std::vector<Bin>,6> start;for(auto& v:start)v=make();
            const std::array<const std::vector<Bin>*,6> input{&x,&x,&x,&x,&xp,&xp},response{&hl,&hr,&oldl,&oldr,&hl,&hr};
            const auto verify=[&](const std::array<std::vector<Bin>,6>& actual,int used,const std::string& name)
            {
                for(int o=0;o<6;++o)
                {
                    auto expected=start[(size_t)o];
                    if(o<used)for(int k=first;k<first+count;++k)
                        multiplyAdd(expected[(size_t)k],(*input[(size_t)o])[(size_t)k],(*response[(size_t)o])[(size_t)k]);
                    error.compare(actual[(size_t)o],expected,name+where+" output "+std::to_string(o));
                }
            };
            auto y=start;const auto at=[&](int o){return y[(size_t)o].data()+first;};
            stereoWide(at(0),at(1),x.data()+first,hl.data()+first,hr.data()+first,count);
            verify(y,2,"stereoWide");
            y=start;
            fadeWide<false>(at(0),at(1),at(2),at(3),at(4),at(5),x.data()+first,nullptr,
                hl.data()+first,hr.data()+first,oldl.data()+first,oldr.data()+first,count);
            verify(y,4,"fadeWide<false>");
            y=start;
            fadeWide<true>(at(0),at(1),at(2),at(3),at(4),at(5),x.data()+first,xp.data()+first,
                hl.data()+first,hr.data()+first,oldl.data()+first,oldr.data()+first,count);
            verify(y,6,"fadeWide<true>");
        }
    }
    checkNear(error.absolute,0,0,"Maximum absolute error");checkNear((double)error.ulp,0,0,"Maximum ULP error");
}

std::vector<RetargetableBrirConvolver::Response> randomResponses(std::mt19937& random,int count,int taps)
{
    std::vector<RetargetableBrirConvolver::Response> responses((size_t)count);
    for(auto& response:responses)for(auto& ear:response.ears)
    {ear.resize((size_t)taps);for(auto& v:ear)v=(float)((double)random()/2147483648.-1.)*.02f;}
    return responses;
}

std::string firstDifference(const std::vector<float>& a,const std::vector<float>& b)
{
    if(a.size()!=b.size())return "length";
    for(size_t i=0;i<a.size();++i)if(std::bit_cast<std::uint32_t>(a[i])!=std::bit_cast<std::uint32_t>(b[i]))
        return "sample "+std::to_string(i)+": "+std::to_string(a[i])+" / "+std::to_string(b[i]);
    return {};
}

// The whole convolver, vectorised and not (optimizeLayout=false), through
// listener fades, source changes, silence and irregular callbacks.
void brirSimdConvolver()
{
    using R=RetargetableBrirConvolver;
    constexpr int inputs=3,heads=3,total=24000;
    for(const bool shortPartitions:{false,true})for(int taps:{200,5000})
    {
        std::mt19937 random(0x5bad);
        R::Bank bank;bank.sourceStates=inputs;bank.listenerStates=heads;bank.responses=randomResponses(random,inputs*heads,taps);
        std::vector<std::vector<float>> x((size_t)inputs,std::vector<float>((size_t)total));
        for(int c=0;c<inputs;++c)for(int n=0;n<total;++n)
            x[(size_t)c][(size_t)n]=(n/3000+c)%4==3?0.f:(float)((double)random()/2147483648.-1.)*.5f;
        const auto run=[&](bool optimized)
        {
            R r;std::string error;if(!r.prepare(inputs,512,bank,error,shortPartitions,optimized))throw Failure(error);
#if defined(__aarch64__)
            check(r.resources().complexSimdLanes==(optimized?2:1),"Reported NEON lanes");
#else
            check(r.resources().complexSimdLanes==(optimized&&retarget_detail::supportsWide()?4:2),"Reported x86 lanes");
#endif
            std::vector<float> y((size_t)(2*total));
            const std::array<int,5> blocks{64,1,257,512,95};
            for(int n=0,k=0;n<total;++k)
            {
                const int count=std::min(total-n,blocks[(size_t)k%blocks.size()]);
                check(r.setListenerState((k/2)%heads),"Listener state");
                if(k%7==0)check(r.setSourceState(k%inputs,(k/7)%inputs),"Source state");
                const std::array<const float*,inputs> in{x[0].data()+n,x[1].data()+n,x[2].data()+n};
                const std::array<float*,2> out{y.data()+n,y.data()+total+n};
                check(r.process(in.data(),inputs,out.data(),count),"Convolver process");n+=count;
            }
            check(r.stats().listenerTransitions>10,"Exercise listener fades");
            return y;
        };
        const auto wide=run(true),scalar=run(false);
        check(*std::max_element(wide.begin(),wide.end())>.01f,"Audible convolver output");
        const auto difference=firstDifference(wide,scalar);
        check(difference.empty(),"Convolver taps "+std::to_string(taps)+(shortPartitions?" short":" long")+" partitions, "+difference);
    }
}

// The 512-sample tail exists only in the vectorised layout, so its scalar
// counterpart is reached by preparing the decoder itself without vectors.
void brirSimdTail()
{
    using namespace retarget_detail;
    using R=RetargetableBrirConvolver;
    if(!supportsWide())return;
    constexpr int inputs=3,taps=LongTail::offset+5*LongTail::block-7,total=40*LongTail::block;
    static int accumulated;
    const LongTail::Accumulate add=[](Bin* l,Bin* r,const Bin* x,const Bin* hl,const Bin* hr,int count,bool wide)noexcept
    {
        ++accumulated;
        if(wide){stereoWide(l,r,x,hl,hr,count);return;}
        for(int k=0;k<count;++k){multiplyAdd(l[k],x[k],hl[k]);multiplyAdd(r[k],x[k],hr[k]);}
    };
    std::mt19937 random(0x5bae);
    std::vector<std::vector<R::Response>> banks;for(int b=0;b<3;++b)banks.push_back(randomResponses(random,inputs,taps));
    std::vector<float> x((size_t)(inputs*total));
    for(int n=0;n<total;++n)for(int c=0;c<inputs;++c) // whole silent blocks: old-only and new-only products
        x[(size_t)(n*inputs+c)]=(n/LongTail::block+c)%5==4?0.f:(float)((double)random()/2147483648.-1.)*.5f;
    const auto run=[&](bool wide)
    {
        accumulated=0;
        auto tail=LongTail::create(banks[0],R::maximumBytes,add,wide);check(tail!=nullptr,"Prepare tail");
        std::vector<float> y((size_t)(2*total));
        int base=0,jobs=0,accepted=0;
        for(int n=0;n<total;++n)
        {
            if(n%128==0) // the owner's partition boundary
            {
                if(tail->hasDecision())
                {
                    const int candidate=tail->candidate();const bool accept=candidate>=0&&jobs%4!=3;
                    tail->decide(accept);if(accept){base=candidate;++accepted;}
                }
                if(tail->needsJob())
                {
                    const int candidate=++jobs%3?1-base:-1;
                    if(candidate>=0)check(tail->publish(candidate,banks[(size_t)jobs%banks.size()]),"Publish tail");
                    tail->begin(base,candidate);
                }
            }
            float out[2]{};check(tail->mix(out),"Tail deadline");
            y[(size_t)n]=out[0];y[(size_t)(total+n)]=out[1];
            check(tail->capture(x.data()+n*inputs,1,0),"Tail capture");
        }
        check(accepted>10,"Exercise tail fades");
        check(*std::max_element(y.begin(),y.end())>.01f,"Audible tail output");
        return y;
    };
    const auto wide=run(true);[[maybe_unused]] const int wideCalls=accumulated;
    const auto scalar=run(false);
#if defined(__aarch64__)
    // Identical bits cannot show a disconnected NEON fade; the call count can.
    check(wideCalls<accumulated,"Tail fades use fadeWide");
#endif
    const auto difference=firstDifference(wide,scalar);
    check(difference.empty(),"Long tail, "+difference);
}
#endif

SpatialConfiguration yawTakes(const juce::File& folder)
{
    auto c=scene();
    for(int yaw:{0,20})
    {
        const auto file=folder.getChildFile(juce::String(yaw)+".wav");
        const int start=400+2*yaw;
        juce::AudioBuffer<float> b(4,8192);b.clear();
        b.setSample(0,start,.75f);b.setSample(1,start+12-yaw/2,.4f);
        b.setSample(3,start,.75f);b.setSample(2,start+12+yaw/2,.4f);
        juce::WavAudioFormat wav;
        std::unique_ptr<juce::OutputStream> stream=file.createOutputStream();
        auto writer=wav.createWriterFor(stream,juce::AudioFormatWriterOptions{}.withSampleRate(48000).withNumChannels(4).withBitsPerSample(32));
        check(writer&&writer->writeFromAudioSampleBuffer(b,0,b.getNumSamples()),"Yaw WAV");writer.reset();
        MeasuredYawPose p;p.yawDegrees=p.targetYawDegrees=yaw;
        for(int i=0;i<2;++i)
        {
            BrirAssignment a;a.channelId=i?"FR":"FL";a.stereoFile=file.getFullPathName();
            a.stereoSha256=juce::SHA256(file).toHexString();a.leftChannel=i*2;a.rightChannel=i*2+1;
            a.hasMeasuredDirection=true;a.azimuthDegrees=i?-30:30;a.distanceMetres=2;
            p.assignments.push_back(a);
        }
        if(!yaw)c.virtualBrirs=p.assignments;
        c.measuredYawPoses.push_back(p);
    }
    return c;
}

void yawAlignment()
{
    ScopedFolder dir;auto c=yawTakes(dir.path);c.brirPreparation.alignDirectSound=true;
    // Projects saved before the switch was locked for these sets still store it on.
    c.filterLatency.mode=0;
    for(const auto mode:{RendererMode::spatial,RendererMode::legacy})
    {
        auto saved=c;saved.rendererMode=mode;
        SpatialConfiguration opened;juce::String error;
        check(deserialise(serialise(saved),opened,error),error.toStdString());
        auto off=saved;off.brirPreparation.alignDirectSound=false;
        const auto offline=designSpatialBasis(brirSourcePreparationRequest(opened),outputs(),{},false,false,{},true);
        check(bool(offline),offline.error.toStdString());
        const auto graph=designSpatialGraph(opened,outputs(),{},false,{},offline.preparedSource),plain=designSpatialGraph(off,outputs());
        check(graph&&plain,"Saved head-turn project refused: "+(graph.error+plain.error).toStdString());
        const auto taps=[](const SpatialGraphDesign& d)
        {std::vector<std::vector<float>> all;for(const auto* part:{&d.binaural,&d.outputs})for(const auto& path:*part)all.push_back(path.taps);return all;};
        check(taps(graph)==taps(plain),"Alignment changed a head-turn set");
        check(graph.configuration.brirPreparation.alignDirectSound,"Stored preference lost");
        check(graph.preparedSource==offline.preparedSource,"Prepared source not used by the graph");
        check(bool(graph.measuredYaw)==(mode==RendererMode::spatial),"Rotation bank");
        if(graph.measuredYaw)for(size_t i=0;i<graph.measuredYaw->bank.responses.size();++i)
            check(graph.measuredYaw->bank.responses[i].ears==plain.measuredYaw->bank.responses[i].ears,"Turned take aligned");
        auto single=opened;single.measuredYawPoses.clear();
        const auto aligned=designSpatialGraph(single,outputs());
        check(aligned&&taps(aligned)!=taps(graph),"Single take is no longer aligned");
    }
    {
        IrExportSnapshot snapshot;snapshot.graph=prepare(designSpatialGraph(c,outputs()));
        const auto restored=roundTrip(snapshot.graph->design());
        check(restored.measuredYaw&&restored.configuration.brirPreparation.alignDirectSound,"Archive of a stored preference");
    }
    c.filterLatency.mode=2;
    check(designSpatialGraph(c,outputs()).error.contains(juce::String::fromUTF8("트림이 다릅니다")),"Trim conflict hidden by the stored preference");
    c.filterLatency.mode=0;
    auto dry=c;dry.stereoListening=true;dry.field.enabled=false;
    auto stereo=prepare(designSpatialGraph(dry,outputs()));
    dry.measuredYawPoses.clear();dry.virtualBrirs.clear();
    auto plain=prepare(designSpatialGraph(dry,outputs()));
    check(!stereo->design().measuredYaw&&stereo->design().targetReferenceSamples.brirLead==0
          &&stereo->latencySamples()==plain->latencySamples(),"Dormant takes leave dry stereo alone");
    c.brirPreparation.alignDirectSound=false;
    auto g=prepare(designSpatialGraph(c,outputs()));
    const auto& d=g->design();
    check(d.measuredYaw&&d.referenceDelaySamples==0,"Measured yaw accepted without transport padding");
    const auto& bank=d.measuredYaw->bank;
    const int fl=findChannel(d.sceneBasis,"FL");
    check(fl>=0&&bank.listenerStates==2,"Two FL poses");
    for(int i=0;i<2;++i)
    {
        const auto& ears=bank.responses[(size_t)(2*fl+i)].ears;
        const size_t at=i?440:400;
        checkNear(ears[0].at(at),.75,1e-6,"Per-take prefix retained");
        checkNear(ears[1].at(at+(i?2:12)),.4,1e-6,"Per-take ITD retained");
    }
    checkNear(g->latencySamples(),656,0,"Neutral reference, independent of turned take");
    c.filterLatency.mode=2;
    check(designSpatialGraph(c,outputs()).error.contains(juce::String::fromUTF8("트림이 다릅니다")),"Real trim conflict remains actionable");
}

// A complete head-turn set of one layout. Only a few samples of a take are not zero.
SpatialConfiguration turnSet(const juce::File& folder,const SpatialLayout& layout,int poses,int samples,int limit)
{
    auto c=scene();c.brirPlaybackTaps=limit;c.matrix.clear();c.inputCount=2;c.virtualBrirs.clear();
    std::vector<SpeakerDirection> speakers;
    for(const auto& d:layout.channels)if(!d.isLfe)speakers.push_back(d);
    const int channels=2*(int)speakers.size();
    for(int i=0;i<poses;++i)
    {
        const int yaw=10*(i-poses/2);const auto file=folder.getChildFile("turn"+juce::String(yaw)+".wav");
        juce::AudioBuffer<float> b(channels,samples);b.clear();
        for(int ear=0;ear<channels;++ear)
        {
            b.setSample(ear,480+ear%2,.5f);
            for(int n=600+ear;n<samples;n+=997)b.setSample(ear,n,.002f*(float)(1+(n+i)%7));
            b.setSample(ear,std::min(samples,limit)-1,.001f*(float)(i+1));
        }
        juce::WavAudioFormat wav;std::unique_ptr<juce::OutputStream> stream=file.createOutputStream();
        auto writer=wav.createWriterFor(stream,juce::AudioFormatWriterOptions{}.withSampleRate(48000)
            .withChannelLayout(juce::AudioChannelSet::discreteChannels(channels)).withBitsPerSample(32));
        check(writer&&writer->writeFromAudioSampleBuffer(b,0,samples),"Write turned take");writer.reset();
        MeasuredYawPose pose;pose.yawDegrees=pose.targetYawDegrees=yaw;
        const auto hash=juce::SHA256(file).toHexString();
        for(size_t k=0;k<speakers.size();++k)
        {
            BrirAssignment a;a.channelId=speakers[k].id;a.stereoFile=file.getFullPathName();a.stereoSha256=hash;
            a.leftChannel=(int)(2*k);a.rightChannel=(int)(2*k+1);a.hasMeasuredDirection=true;
            a.azimuthDegrees=speakers[k].azimuthDegrees;a.elevationDegrees=speakers[k].elevationDegrees;a.distanceMetres=2;
            pose.assignments.push_back(a);
        }
        if(yaw==0)c.virtualBrirs=pose.assignments;
        c.measuredYawPoses.push_back(pose);
    }
    for(const auto& d:layout.channels)if(d.id=="FL"||d.id=="FR")c.matrix.push_back({d.id=="FL"?0:1,d.id,1});
    c.virtualLayout=c.listeningLayout=layout.channels.size()==6?LayoutKind::surround51:LayoutKind::combined;
    return c;
}
size_t longestResponse(const SpatialGraphDesign& d,bool lfe=false)
{
    size_t longest=0;const auto& bank=d.measuredYaw->bank;
    for(int source=0;source<bank.sourceStates;++source)
        if(d.sceneBasis.channels[(size_t)source].isLfe==lfe)for(int pose=0;pose<bank.listenerStates;++pose)
            for(const auto& ear:bank.responses[(size_t)(source*bank.listenerStates+pose)].ears)longest=std::max(longest,ear.size());
    return longest;
}
// The estimate of the importer and the status is the admission rule of the design.
void yawBudget()
{
    const auto limit=[](int directions,int poses,int samples){return headTurnLength(directions,poses,samples).played;};
    for(int directions=1;directions<=31;++directions)for(int poses=2;poses<=13;++poses)
        for(const int samples:{64,8192,32768,40000,48000,65536,96000,131072})
        {
            const auto full=[&](int taps){return headTurnFits({directions+1,poses,taps,2u*(size_t)(directions+1)*(size_t)poses*(size_t)taps});};
            const int played=limit(directions,poses,samples);const auto where=std::to_string(directions)+"x"+std::to_string(poses)+"x"+std::to_string(samples);
            if(played==0){check(!full(std::min(samples+1999,32768)),"Refused although a shorter length fits: "+where);continue;}
            check(played==samples||played==32768||played==65536,"Not an allowed length: "+where);
            check(played==samples||!full(2*played)||samples+1999<2*played,"Shorter than necessary: "+where);
            check(limit(directions,poses-1,samples)>=played||poses==2,"Fewer takes play shorter: "+where);
        }
    // 9.1.6, 7.1.6, 7.1.4, 7.1 and 5.1 with one and two second takes.
    const struct{int directions,poses,samples,played;} known[]{{15,13,48000,32768},{15,11,48000,32768},{15,10,48000,48000},{13,13,48000,32768},
        {11,13,48000,48000},{11,7,96000,65536},{7,13,96000,65536},{5,13,131072,65536},{5,13,96000,96000},{2,13,131072,131072},{24,13,33000,0}};
    for(const auto& x:known)
        checkNear(limit(x.directions,x.poses,x.samples),x.played,0,"Length of "+std::to_string(x.directions)+" directions, "+std::to_string(x.poses)+" poses, "+std::to_string(x.samples));
    // The formula counts what the renderer really holds.
    for(const auto& [ports,poses,taps]:{std::array{3,2,300},{6,5,8192},{12,13,2049}})
    {
        MeasuredYawDesign design;design.bank.sourceStates=ports;design.bank.listenerStates=poses;
        for(int i=0;i<poses;++i)design.yawDegrees.push_back(i*10);
        design.bank.responses.resize((size_t)(ports*poses));
        for(auto& response:design.bank.responses)for(auto& ear:response.ears)ear.assign((size_t)taps,.1f);
        const auto size=headTurnBank(design.bank);MeasuredYawRenderer renderer;std::string error;
        check(renderer.prepare(design,ports,512,error),error);
        const auto held=renderer.memoryBytes()+(size_t)(ports+2)*512*sizeof(float)+size.samples*sizeof(float),counted=headTurnBytes(size,512);
        check(counted>=held&&counted-held<=1024,"Counted "+std::to_string(counted)+", held "+std::to_string(held));
    }
}
// Many takes of many speakers play with the longest limit that the memory budget allows.
void yawMemory()
{
    const auto text=[](const char* s){return juce::String::fromUTF8(s);};
    const struct{const char* name;LayoutKind kind;int poses,samples,limit,played;const char* said;} cases[]{
        {"9.1.6, 11 poses",LayoutKind::atmos916,11,48000,65536,32768,"재생 길이 682.7 ms"},
        {"5.1, 3 poses, unchanged",LayoutKind::surround51,3,48000,131072,48000,"재생 길이 1000.0 ms"},
        {"5.1, 3 poses, stored short",LayoutKind::surround51,3,48000,8192,8192,"재생 길이 170.7 ms"}};
    for(const auto& x:cases)
    {
        ScopedFolder dir;const std::string name=std::string(" of ")+x.name;
        auto saved=turnSet(dir.path,makeLayout(x.kind),x.poses,x.samples,x.limit);
        SpatialConfiguration c;juce::String error;check(deserialise(serialise(saved),c,error),error.toStdString());
        auto planned=designSpatialGraph(c,outputs());
        check(bool(planned),"Design"+name+": "+planned.error.toStdString());
        auto graph=std::make_shared<SpatialGraph>();
        const bool ready=graph->prepare(std::move(planned),8192,nullptr,error);
        check(ready,"Prepare"+name+": "+error.toStdString());
        const auto& design=graph->design();
        checkNear((double)longestResponse(design),x.played,0,"Played samples"+name);
        checkNear(design.configuration.brirPlaybackTaps,x.limit,0,"Stored limit"+name);
        check(design.report.contains(text(x.said)),"Reported length"+name+": "+design.report.substring(0,300).toStdString());
        // Every take is the start of its file: same onset, level and ear.
        const auto& bank=design.measuredYaw->bank;juce::AudioFormatManager formats;formats.registerBasicFormats();
        for(int pose=0;pose<x.poses;++pose)
        {
            const auto& take=c.measuredYawPoses[(size_t)pose];
            const std::unique_ptr<juce::AudioFormatReader> reader(formats.createReaderFor(juce::File(take.assignments.front().stereoFile)));
            check(reader!=nullptr,"Read take"+name);
            juce::AudioBuffer<float> file((int)reader->numChannels,x.played);reader->read(&file,0,x.played,0,true,true);
            for(const auto& a:take.assignments)for(int ear=0;ear<2;++ear)
            {
                const auto& taps=bank.responses[(size_t)(findChannel(design.sceneBasis,a.channelId)*x.poses+pose)].ears[(size_t)ear];
                const auto* source=file.getReadPointer(ear?a.rightChannel:a.leftChannel);
                check(taps.size()==(size_t)x.played&&std::equal(taps.begin(),taps.end(),source),"Take is not the start of its file"+name);
            }
        }
        if(x.played!=32768)continue;
        const auto replay=prepare(roundTrip(graph->design()));
        check(longestResponse(replay->design())==(size_t)x.played,"Saved length"+name);
        juce::AudioBuffer<float> in(2,1024);in.clear();in.setSample(0,0,1);double energy=0;
        for(auto* g:{graph.get(),replay.get()})
        {
            check(g->enqueueMeasuredYaw(20)&&g->process(in,1024),"Render"+name);
            energy+=g->output().getMagnitude(0,1024);
        }
        check(energy>.5,"Silent"+name);
    }
    // Even the shortest useful length is too long: say what to reduce.
    ScopedFolder dir;auto all=channelCatalogue();std::erase_if(all.channels,[](const auto& d){return d.isLfe;});
    all.channels.resize(std::min<size_t>(all.channels.size(),24));
    const auto refused=designSpatialGraph(turnSet(dir.path,all,13,33000,131072),outputs());
    check(!refused&&refused.error.contains(text("13개 자세"))&&refused.error.contains(text("자세를 "))&&refused.error.contains(text("이하로")),
        "Refused set: "+refused.error.toStdString());
}

void brirLatency(bool align,bool trim)
{
    ScopedFolder dir;auto c=yawTakes(dir.path);c.measuredYawPoses.clear();
    c.brirPreparation.alignDirectSound=align;c.filterLatency.mode=trim?2:0;
    auto g=prepare(designSpatialGraph(c,outputs()));
    const int lead=(trim?240:400)+(align?512:0);
    juce::AudioBuffer<float> x(2,1024);x.clear();x.setSample(0,0,1);
    check(g->process(x,1024),"BRIR impulse");
    checkNear(g->output().getSample(0,256+lead),.75,1e-5,"Unchanged FL arrival");
    checkNear(g->design().referenceDelaySamples,0,0,"No added transport");
    checkNear(g->latencySamples(),256+lead,0,"Displayed BRIR latency");
    checkNear(g->stageDiagnostics()[1].latencySamples,g->latencySamples(),0,"Stage matches total");
    auto replay=prepare(roundTrip(g->design()));
    checkNear(replay->latencySamples(),256+lead,0,"Restored BRIR latency");
    auto old=g->design();old.targetReferenceSamples.brirLead=0;
    auto previous=prepare(roundTrip(old));
    check(previous->latencySamples()==256&&previous->warmupSamples()==g->warmupSamples(),"Archive without lead keeps prior timing");
    g->reset();
    for(int block=0;block<10;++block)
    {
        check(g->process(x,1024)&&previous->process(x,1024)&&replay->process(x,1024),"Render both archive revisions");
        for(int ear=0;ear<2;++ear)
        {
            const auto* y=g->output().getReadPointer(ear);
            check(std::equal(y,y+1024,previous->output().getReadPointer(ear))
                  &&std::equal(y,y+1024,replay->output().getReadPointer(ear)),"Playback unchanged by timing metadata");
        }
        x.clear();
    }
}

void leadControls()
{
    StereoBrir shortPair;shortPair.direction.id="FL";
    for(auto& ear:shortPair.ears)ear.resize(128);
    shortPair.ears[1][16]=.5f;
    BrirSourcePreparationSettings untouched;untouched.alignDirectSound=false;
    const auto early=prepareBrirSource({shortPair},untouched);
    check(early&&early.commonLeadSamples==16&&early.responses[0].ears==shortPair.ears,"Short prefix and silent ear");
    ScopedFolder dir;auto c=yawTakes(dir.path);c.measuredYawPoses.clear();
    c.field.enabled=false;
    auto raw=prepare(designSpatialGraph(c,outputs()));
    check(!raw->design().preparedSource&&raw->latencySamples()==656,"Uncached original");
    c.rendererMode=RendererMode::legacy;
    auto legacy=prepare(designSpatialGraph(c,outputs()));
    juce::AudioBuffer<float> x(maximumProcessorInputChannels,1024);x.clear();x.setSample(0,0,1);
    check(legacy->process(x,1024),"Legacy auxiliary timing");
    checkNear(legacy->originalInputs().getSample(0,256),1,1e-6,"Dry alignment excludes recorded lead");
    checkNear(legacy->output().getSample(0,656),.75,1e-5,"Legacy wet timing");
    c.rendererMode=RendererMode::spatial;c.field.enabled=true;c.filterLatency.mode=2;
    c.brirPreparation.alignDirectSound=c.brirPreparation.bassEnabled=true;
    auto bass=prepare(designSpatialGraph(c,outputs()));
    checkNear(bass->design().referenceDelaySamples,1024,0,"Bass delay alone");
    checkNear(bass->latencySamples(),256+752+1024,0,"Bass and BRIR lead counted once");
    auto reused=prepare(designSpatialGraph(c,outputs(),{},false,{},bass->design().preparedSource));
    check(reused->design().preparedSource==bass->design().preparedSource&&reused->latencySamples()==bass->latencySamples(),"Cached BRIR lead");
}

void reviewCatalogue()
{
    ScopedFolder dir;IrExportSnapshot snapshot;snapshot.graph=prepare(designSpatialGraph(measured(dir.path),outputs()));
    bool source=false;
    for(const auto& row:irExportChoices(snapshot))
    {
        if(row.stage==IrExportStage::preparedSource)source=row.available();
        check(row.stage!=IrExportStage::preparedBrir||row.available(),"Unusable review row: "+row.unavailable.toStdString());
    }
    check(source,"Conditioned source still available");
    auto dest=dir.path.getChildFile("conditioned");
    exportStage(snapshot.graph,IrExportStage::preparedSource,dest);
    checkNear(readWav(dest.getChildFile("01_FL_BRIR.wav")).getSample(0,400),.75,1e-6,"Conditioned samples");
    snapshot.graph.reset();
    for(const auto& row:irExportChoices(snapshot))check(row.stage!=IrExportStage::preparedBrir,"No phantom review without a graph");
}

void designMessages()
{
    // Reasons pass through std::exception on their way to the playback card.
    auto c=scene();c.destination=RenderDestination::speakers;c.speakerXtcEnabled=true;
    c.stereoListening=c.stereoXtc=true;c.rendererMode=RendererMode::xtcOnly;c.field.enabled=false;
    checkText(designSpatialGraph(c,outputs({"FL","FR"})).error,juce::String::fromUTF8("스피커 XTC 필터가 없습니다. XTC 페이지에서 XTC 생성을 누르세요."),"Missing speaker XTC");
}

const Suite suite {"spatial",{
    {"yaw-alignment",yawAlignment},{"yaw-memory",yawMemory},{"yaw-budget",yawBudget},{"brir-review",reviewCatalogue},
    {"brir-original",[]{brirLatency(false,false);}},{"brir-trimmed",[]{brirLatency(false,true);}},
    {"brir-aligned",[]{brirLatency(true,true);}},{"brir-controls",leadControls},
    {"receiver-pcm",[]{receiver(false);}},{"receiver-mat",[]{receiver(true);}},
    {"speaker-trim",speakerTrim},{"stereo-prefix",stereoPrefix},{"ear-pair",earPair},
    {"attachment-geometry",geometry},{"complete-preset",completePreset},{"fir-messages",firMessages},
    {"builtin-latency",builtinLatency},{"receiver-controls",receiverControls},
    {"ear-controls",earControls},{"convolution",convolution},{"design-messages",designMessages},
#if defined(__aarch64__) || defined(_M_X64) || defined(__x86_64__)
    {"fft-butterflies",fftButterflies},{"brir-simd",brirSimd},{"brir-simd-convolver",brirSimdConvolver},{"brir-simd-tail",brirSimdTail}
#endif
}};
}
