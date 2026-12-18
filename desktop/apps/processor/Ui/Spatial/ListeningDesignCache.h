#pragma once
#include "Audio/Spatial/SpatialGraph.h"
#include "Audio/Spatial/PreparedBrirSourceCache.h"
#include <list>

namespace xtc::spatial
{
// Owned exclusively by one session's serial design worker. Only value designs
// are retained: never a live convolver, transition, callback history or plugin.
class ListeningDesignCache
{
public:
    struct Key
    {
        juce::String settings, receipt;
        std::uint64_t routing=0;
        std::shared_ptr<const RmsFirBank> physical;
        std::uint64_t epoch=0;
        bool operator==(const Key&) const = default;
    };
    static Key keyFor(const SpatialConfiguration& c,const juce::String& receipt,
                      std::uint64_t routing,const std::shared_ptr<const RmsFirBank>& bank)
    {
        // Only trust assets covered by the worker's before/after file receipt.
        // Never let a cached result bypass an external EQ/model/file validator.
        if(!c.measuredYawPoses.empty()||!c.enabled||!c.fixedRmsGain||!c.roleManagedOutputs||c.spatialBypassed
            ||c.rendererMode==RendererMode::legacy||c.upmixMode!=UpmixMode::routingOnly
            ||c.stereoXtcTracking||usesModelledBrir(c)||c.learnedHrtfEnabled||c.headphoneVoicingDonorFile.isNotEmpty()
            // Reconstruction can read this file even with source decay off.
            // Its contents aren't always covered by the upstream receipt.
            ||(c.headphoneEtcTargetCsv.isNotEmpty()&&c.headphoneEtcTargetCsv!=builtInAnechoicTarget)
            ||(c.rawHeadphoneEqEnabled&&c.destination==RenderDestination::headphones&&c.postEq.headphone.enabled)
            ||(requiresMeasuredBrirPreparation(c)&&receipt.isEmpty())
            ||(rendererUsesXtc(c)&&!bank))return {};
        if(c.rendererMode==RendererMode::spatial&&!c.stereoListening&&c.virtualBrirs.empty()
            &&(c.destination==RenderDestination::headphones||rendererUsesXtc(c)))return {}; // SOFA validation
        for(const auto* routes:{&c.customOutputRoutes,&c.spatialToVirtual,&c.virtualToHardware})
            for(const auto& route:*routes)if(route.impulseFile.isNotEmpty())return {};
        auto settings=serialise(c);
        if(!settings.isObject())return {};
        // This marker belongs to installation, not to the native input transfer.
        settings.getDynamicObject()->setProperty("upmixInstalled",true);
        const auto text=juce::JSON::toString(settings,true,17);
        return {juce::SHA256(text.toRawUTF8(),text.getNumBytesAsUTF8()).toHexString(),
                receipt,routing,rendererUsesXtc(c)?bank:nullptr};
    }

    bool restore(const Key& key,const std::shared_ptr<const PreparedBrirSourceCache>& source,
                 SpatialGraphDesign& out)
    {
        if(key.settings.isEmpty())return false;
        for(auto it=entries.begin();it!=entries.end();++it)
            if(it->key==key)
            {
                // The receipt has been verified again on the worker. On a
                // previous-recipe return the session no longer owns its source.
                const auto& retained=it->design.preparedSource;
                if(source&&(!retained||source->key!=retained->key))return false;
                out=it->design;
                if(source)out.preparedSource=source;
                entries.splice(entries.begin(),entries,it);
                return true;
            }
        return false;
    }
    void remember(const Key& key,const SpatialGraphDesign& design)
    {
        if(key.settings.isEmpty()||!design||!design.sceneGraph||design.archiveVersion
            ||design.trackedField||design.trackedStereo||design.physicalXtc!=key.physical
            ||design.monoProfile||design.brirReview)return;
        size_t bytes=0;
        auto count=[&bytes](const auto& paths)
        {for(const auto& p:paths)bytes+=p.taps.size()*sizeof(float);};
        count(design.upmix);count(design.outputs);count(design.binaural);
        for(const auto& part:design.fieldComponents)count(part);
        if(design.rawGainTransfer)count(*design.rawGainTransfer);
        if(design.physicalXtc)
            for(const auto& h:design.physicalXtc->taps)bytes+=h.size()*sizeof(float);
        for(const auto& h:design.monoParentW4)bytes+=h.size()*sizeof(float);
        // Keep the exact immutable export reference with its FIR. Count shared
        // storage conservatively for each entry, including both ears and ORIR.
        if(key.receipt.isNotEmpty()&&!design.preparedSource)return;
        if(const auto& prepared=design.preparedSource)
        {
            if(key.receipt.isEmpty())return;
            bytes+=prepared->source.bassKernel.size()*sizeof(double);
            for(const auto& response:prepared->source.responses)
            {
                for(const auto& ear:response.ears)bytes+=ear.size()*sizeof(float);
                bytes+=response.omnidirectionalImpulse.size()*sizeof(float);
            }
        }
        if(bytes>maxFirBytes)return;
        for(auto it=entries.begin();it!=entries.end();)
            if(it->key==key){used-=it->bytes;it=entries.erase(it);}
            else ++it;
        while(!entries.empty()&&(entries.size()>=4||used+bytes>maxFirBytes))
        {used-=entries.back().bytes;entries.pop_back();}
        entries.push_front({key,design,bytes});
        used+=bytes;
    }
private:
    static constexpr size_t maxFirBytes=64u*1024u*1024u;
    struct Entry {Key key;SpatialGraphDesign design;size_t bytes;};
    std::list<Entry> entries;
    size_t used=0;
};
}
