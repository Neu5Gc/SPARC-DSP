#pragma once
#include "Spatialization/SpatialConfiguration.h"
#include <juce_cryptography/juce_cryptography.h>
#include <set>

namespace xtc::spatial
{
// One immutable upstream snapshot, owned by a graph/job. Never global, serialized
// or accessed by process(). Field settings are downstream of this snapshot.
struct PreparedBrirSourceCache
{
    juce::String key, importReport, latencyReport;
    BrirSourcePreparationResult source; // Pure IR edits -> MIMO, before any reconstruction. All references use these exact responses.
    int appliedBrirTrim=0, appliedTargetTrim=0, suggestedBrirTrim=0, suggestedTargetTrim=0;
};

// Cheap, message-thread-safe recipe identity. Source preparation is independent
// of Scene inputs, room reconstruction, XTC design and output assignments.
// File contents are verified separately by brirSourceKey on the worker.
inline juce::String brirSourceRecipe(const SpatialConfiguration& request)
{
    SpatialConfiguration c;c.rawBrirPlayback=true;c.destination=RenderDestination::headphones;
    c.virtualBrirs=request.virtualBrirs;c.brirPlaybackTaps=request.brirPlaybackTaps;
    c.filterLatency=request.filterLatency;c.brirPreparation=effectiveBrirPreparation(request);
    c.headphoneRoom.decayEnabled=request.headphoneRoom.decayEnabled;
    c.headphoneEtc=request.headphoneEtc;c.headphoneEtcTargetCsv=request.headphoneEtcTargetCsv;
    c.correctionMode=request.correctionMode;c.sourceMimoSharedReference=request.sourceMimoSharedReference;
    c.sourceMimoFile=request.sourceMimoFile;c.sourceMimoSha256=request.sourceMimoSha256;
    c.correctionUpperHz=request.correctionUpperHz;c.fdwCycles=request.fdwCycles;
    const auto saved=serialise(c);
    auto* recipe=new juce::DynamicObject;
    for(const auto* name:{"virtualBrirs","brirPlaybackTaps","filterLatency","brirPreparation"})
        recipe->setProperty(name,saved[name]);
    recipe->setProperty("sourceDecay",c.headphoneRoom.decayEnabled);
    const bool fixedVirtualXtc=isVirtualStereoXtc(request)&&!request.stereoXtcTracking;
    recipe->setProperty("stereoSourceOnly",(fixedVirtualXtc||(!request.field.enabled&&request.headphoneRoom.mode==1))&&request.correctionMode==0);
    if(c.headphoneRoom.decayEnabled)recipe->setProperty("headphoneEtc",saved["headphoneEtc"]);
    recipe->setProperty("correctionMode",c.correctionMode);
    if(c.correctionMode!=0)
        for(const auto* name:{"sourceMimoSharedReference","sourceMimoFile","sourceMimoSha256","correctionUpperHz","fdwCycles"})
            recipe->setProperty(name,saved[name]);
    return juce::JSON::toString(juce::var(recipe));
}

inline bool requiresMeasuredBrirPreparation(const SpatialConfiguration& c)
{
    if(!c.enabled||c.spatialBypassed||c.rendererMode==RendererMode::direct||c.rendererMode==RendererMode::xtcOnly)return false;
    const bool virtualXtc=c.destination==RenderDestination::headphones&&c.headphoneRoom.mode==1;
    if(c.stereoListening&&!virtualXtc)return false;
    const bool earTarget=c.destination==RenderDestination::headphones||rendererUsesXtc(c)||c.stereoListening;
    return earTarget&&(virtualXtc||!c.virtualBrirs.empty());
}

// Source-only adapter: every selected measured direction, before modelling or
// virtual XTC. Dummy endpoints satisfy the retained offline adapter; no device
// or runtime graph is prepared by this request.
inline SpatialConfiguration brirSourcePreparationRequest(const SpatialConfiguration& c)
{
    auto source=c;source.rendererMode=RendererMode::legacy;source.destination=RenderDestination::headphones;
    source.continuousBrir=false;source.stereoListening=source.stereoXtc=source.stereoXtcTracking=false;
    source.rawBrirPlayback=source.enabled=source.fixedRmsGain=true;
    const bool fixedVirtualXtc=isVirtualStereoXtc(c)&&!c.stereoXtcTracking;
    source.field.enabled=!fixedVirtualXtc;source.headphoneRoom.mode=fixedVirtualXtc?1:0;
    source.spatialAutoGain=source.rawHeadphoneEqEnabled=source.postEq.enabled=false;
    source.upmixMode=UpmixMode::routingOnly;source.upmixBypassed=false;
    source.explicitOutputRouting=true;source.virtualToHardware={{0,0,1},{1,1,1}};source.spatialToVirtual={{0,0,1},{1,1,1}};
    source.matrix.clear();
    if(fixedVirtualXtc)
    {source.virtualLayout=source.listeningLayout=LayoutKind::stereo;source.secondaryListeningLayout.reset();source.matrix={{0,"FL",1},{1,"FR",1}};return source;}
    for(const auto& direction:measuredResponseLayout(makeLayout(source.virtualLayout),source.virtualBrirs).channels)
        if(!direction.isLfe&&std::any_of(source.virtualBrirs.begin(),source.virtualBrirs.end(),[&](const auto& b){return b.channelId==direction.id;}))
            source.matrix.push_back({0,direction.id,1});
    return source;
}

inline juce::String brirSourceKey(const SpatialConfiguration& request,
    const std::function<bool()>& cancelled,juce::String& error)
{
    if(!request.field.enabled&&request.headphoneRoom.mode!=1)return {};
    if(cancelled&&cancelled()){error="Source verification superseded.";return {};}
    juce::String identity="effective-original-then-mimo-v2\n"+brirSourceRecipe(request);
    std::set<juce::String> files;
    const auto catalogue=channelCatalogue();
    for(const auto& entry:request.virtualBrirs)
    {
        const auto channel=findChannel(catalogue,entry.channelId);
        if(channel<0||catalogue.channels[(size_t)channel].isLfe||entry.stereoFile.isEmpty())continue;
        if(entry.stereoFile.isNotEmpty())files.insert(entry.stereoFile);
        if(request.correctionMode!=0&&entry.omniFile.isNotEmpty())files.insert(entry.omniFile);
    }
    if(request.correctionMode==4&&request.sourceMimoFile.isNotEmpty())files.insert(request.sourceMimoFile);
    if(request.brirPreparation.bassEnabled&&request.brirPreparation.bassTargetFile.isNotEmpty())
        files.insert(request.brirPreparation.bassTargetFile);
    if(request.headphoneRoom.decayEnabled&&request.headphoneEtcTargetCsv.isNotEmpty())files.insert(request.headphoneEtcTargetCsv);
    std::vector<char> block(65536); // Worker storage, not a large nested stack frame.
    juce::int64 totalBytes=0;
    for(const auto& name:files)
    {
        if(name==builtInBassTarget||name==builtInAnechoicTarget)continue;
        const juce::File file(name);
        if(!file.existsAsFile()){error="Source response no longer exists: "+name;return {};}
        // Cache acceleration is optional. An oversized source takes the normal
        // loader/validator path rather than spending unbounded time hashing it.
        if(file.getSize()>128ll*1024*1024||totalBytes+file.getSize()>128ll*1024*1024)return {};
        auto stream=file.createInputStream();
        if(!stream){error="Cannot verify source response: "+name;return {};}
        juce::String chunks;
        while(!stream->isExhausted())
        {
            if(cancelled&&cancelled()){error="Source verification superseded.";return {};}
            const auto count=stream->read(block.data(),(int)block.size());
            if(count<=0){error="Source verification read failed: "+name;return {};}
            totalBytes+=count;
            if(totalBytes>128ll*1024*1024)return {};
            chunks+=juce::SHA256(block.data(),(size_t)count).toHexString();
        }
        identity+="\n"+name+":"+juce::String(stream->getPosition())+":"+juce::SHA256(chunks.toRawUTF8(),chunks.getNumBytesAsUTF8()).toHexString();
    }
    if(cancelled&&cancelled()){error="Source verification superseded.";return {};}
    return juce::SHA256(identity.toRawUTF8(),identity.getNumBytesAsUTF8()).toHexString();
}

// Readiness can outlive the optional resident cache budget. This receipt uses
// constant-sized streaming storage and cancellation at every block; it never
// loads a source container into memory or loosens DSP/cache admission limits.
inline juce::String brirSourceReceiptKey(const SpatialConfiguration& request,
    const std::function<bool()>& cancelled,juce::String& error)
{
    if(cancelled&&cancelled()){error="Source verification superseded.";return {};}
    juce::String identity="prepared-brir-receipt-v1\n"+brirSourceRecipe(request);
    std::set<juce::String> files;const auto catalogue=channelCatalogue();
    for(const auto& entry:request.virtualBrirs)
    {
        const int at=findChannel(catalogue,entry.channelId);
        if(at<0||catalogue.channels[(size_t)at].isLfe||entry.stereoFile.isEmpty())continue;
        files.insert(entry.stereoFile);
        if(request.correctionMode!=0&&entry.omniFile.isNotEmpty())files.insert(entry.omniFile);
    }
    if(request.correctionMode==4&&request.sourceMimoFile.isNotEmpty())files.insert(request.sourceMimoFile);
    if(request.brirPreparation.bassEnabled&&request.brirPreparation.bassTargetFile.isNotEmpty())files.insert(request.brirPreparation.bassTargetFile);
    if(request.headphoneRoom.decayEnabled&&request.headphoneEtcTargetCsv.isNotEmpty())files.insert(request.headphoneEtcTargetCsv);
    std::vector<char> block(65536);
    for(const auto& name:files)
    {
        if(name==builtInBassTarget||name==builtInAnechoicTarget)continue;
        const juce::File file(name);const auto size=file.getSize();auto stream=file.createInputStream();
        if(!file.existsAsFile()||!stream){error="Cannot verify source response: "+name;return {};}
        juce::String digest="source-block-chain-v1";
        juce::int64 read=0;
        while(read<size)
        {
            if(cancelled&&cancelled()){error="Source verification superseded.";return {};}
            const int count=(int)std::min<juce::int64>((juce::int64)block.size(),size-read);
            int filled=0;
            while(filled<count)
            {
                if(cancelled&&cancelled()){error="Source verification superseded.";return {};}
                const int got=stream->read(block.data()+filled,count-filled);
                if(got<=0){error="Source verification read failed: "+name;return {};}
                filled+=got;
            }
            const auto next=digest+juce::String(count)+":"+juce::SHA256(block.data(),(size_t)count).toHexString();
            digest=juce::SHA256(next.toRawUTF8(),next.getNumBytesAsUTF8()).toHexString();read+=count;
        }
        if(file.getSize()!=size||!stream->isExhausted()){error="Source response changed during verification: "+name;return {};}
        identity+="\n"+name+":"+juce::String(size)+":"+digest;
    }
    if(cancelled&&cancelled()){error="Source verification superseded.";return {};}
    return juce::SHA256(identity.toRawUTF8(),identity.getNumBytesAsUTF8()).toHexString();
}

inline bool brirSourceCacheFits(const BrirSourcePreparationResult& source,size_t limit=64u*1024u*1024u)
{
    size_t bytes=source.bassKernel.size()*sizeof(double);
    for(const auto& response:source.responses)
    {
        bytes+=(response.ears[0].size()+response.ears[1].size()+response.omnidirectionalImpulse.size())*sizeof(float);
        if(bytes>limit)return false;
    }
    return true;
}
}
