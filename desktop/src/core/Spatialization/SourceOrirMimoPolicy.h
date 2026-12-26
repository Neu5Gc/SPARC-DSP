#pragma once
#include "SpatialConfiguration.h"
#include "SourceOrirMimo.h"
#include "BinauralBrirPreparation.h"
#include "BrirSourcePreparation.h"
#include "HeadphoneRoomSimulation.h"
#include "ResponseDefaults.h"
#include "SourceVirtualReference.h"
#include <map>
#include "Persistence/LowbandMimoSerializer.h"
#include <juce_cryptography/juce_cryptography.h>
#include <set>
#include <iterator>

namespace xtc::spatial
{
inline juce::String sourceOrirMimoUnavailable(const SpatialConfiguration& c)
{
    if(c.brirPreparation.binauralMimo&&c.correctionMode!=0)
        return juce::String::fromUTF8("양귀 저역 MIMO와 가상 소스 ORIR 보정 중 하나만 선택하세요.");
    if(!c.sharedModel&&(c.correctionMode==1||c.correctionMode==2))return "Independent SISO ORIR correction has been retired. Select source MIMO explicitly; no audible settings were automatically converted.";
    if(c.correctionMode!=3&&c.correctionMode!=4)return {};
    if(c.sharedModel)return "Source ORIR MIMO requires measured BRIRs, not the shared synthetic source model.";
    if(!c.rawBrirPlayback)return "Source ORIR MIMO requires measured BRIR source preparation, not the legacy speaker inverse path.";
    if(!c.sourceMimoSharedReference&&!(c.correctionMode==4&&sourceVirtualMeasurementQualified(c.sourceMimoRecipe["measurement"])))
        return "Confirm the capture reference, or capture a reproducible source-only digital BRIR/ORIR reference before source MIMO.";
    if(c.learnedHrtfEnabled)return "An imported fitted HRTF model cannot inherit new ORIR MIMO preprocessing; use measured BRIRs and refit the model.";
    if(c.correctionMode==4&&c.sourceMimoFile.isEmpty())return "Import a complete RC MIMO artifact first.";
    if(c.correctionMode==3&&(c.correctionUpperHz<40 || c.correctionUpperHz>300))return "Source ORIR MIMO upper transition must be 40..300 Hz.";
    return {};
}
// Exact upstream recipe identity. This excludes MIMO artifacts/recipes and all
// reconstruction/output settings, and includes selected source/target bytes.
inline juce::String effectiveBrirSourceIdentity(const SpatialConfiguration& c,
    const std::function<bool()>& cancel={})
{
    if(cancel&&cancel())return {};
    auto* value=new juce::DynamicObject;juce::var recipe(value);
    auto upstream=c;upstream.brirPreparation=effectiveBrirPreparation(c);upstream.rawBrirPlayback=true;upstream.destination=RenderDestination::headphones;
    const auto saved=serialise(upstream);
    value->setProperty("stage","effective-original-v1-prefix-align-bass-etc");
    value->setProperty("brirPlaybackTaps",c.brirPlaybackTaps);
    value->setProperty("filterLatency",saved["filterLatency"]);
    auto preparation=saved["brirPreparation"].clone();
    if(preparation.getDynamicObject())preparation.getDynamicObject()->setProperty("bassTargetFile","content-bound-target");
    value->setProperty("brirPreparation",preparation);
    value->setProperty("sourceDecay",c.headphoneRoom.decayEnabled);
    if(c.headphoneRoom.decayEnabled)
    {
        auto etc=saved["headphoneEtc"].clone();
        if(etc.getDynamicObject())etc.getDynamicObject()->setProperty("targetCsv","content-bound-target");
        value->setProperty("headphoneEtc",etc);
        // Target knots are worker-derived. The resolver replaces them from
        // the selected asset, or clears them for the analytic empty-path model;
        // dormant in-memory knots are not part of effective source provenance.
    }
    std::vector<char> block(65536);juce::int64 total=0;
    std::map<juce::String,juce::String> verified;
    const auto content=[&](const juce::String& name)->juce::String
    {
        if(name.isEmpty())return "none";
        if(isBuiltInResponseTarget(name))return name;
        if(const auto prior=verified.find(name);prior!=verified.end())return prior->second;
        const juce::File file(name);if(!file.existsAsFile()||file.getSize()>128ll*1024*1024)return {};
        auto stream=file.createInputStream();if(!stream)return {};juce::String chunks;
        while(!stream->isExhausted())
        {
            if(cancel&&cancel())return {};
            const auto count=stream->read(block.data(),(int)block.size());if(count<=0)return {};
            total+=count;if(total>512ll*1024*1024)return {};
            chunks+=juce::SHA256(block.data(),(size_t)count).toHexString();
        }
        const auto hash=juce::String(stream->getPosition())+":"
            +juce::SHA256(chunks.toRawUTF8(),chunks.getNumBytesAsUTF8()).toHexString();
        verified.emplace(name,hash);return hash;
    };
    std::map<juce::String,juce::String> sources;const auto catalogue=channelCatalogue();
    for(const auto& a:c.virtualBrirs)
    {
        const int at=findChannel(catalogue,a.channelId);
        if(at<0||catalogue.channels[(size_t)at].isLfe||a.stereoFile.isEmpty())continue;
        if(sources.count(a.channelId))return {};
        const auto brir=content(a.stereoFile),omni=content(a.omniFile);
        if(brir.isEmpty()||omni.isEmpty())return {};
        sources[a.channelId]=brir+"|"+juce::String(a.leftChannel)+"|"+juce::String(a.rightChannel)
            +"|"+omni+"|"+juce::String(a.omniChannel);
    }
    juce::String identity=juce::JSON::toString(recipe);
    for(const auto& item:sources)identity+="\n"+item.first+"="+item.second;
    if(c.brirPreparation.bassEnabled)
    {
        const auto target=content(c.brirPreparation.bassTargetFile);if(target.isEmpty())return {};
        identity+="\nbass-target:"+target;
    }
    if(c.headphoneRoom.decayEnabled)
    {
        const auto target=content(c.headphoneEtcTargetCsv);if(target.isEmpty())return {};
        identity+="\netc-target:"+target;
    }
    if(cancel&&cancel())return {};
    return juce::SHA256(identity.toRawUTF8(),identity.getNumBytesAsUTF8()).toHexString();
}
// Shared worker-only provenance preflight, also used before an app-authored
// candidate can replace the saved good source configuration.
inline juce::String verifySourceOrirMimoProvenance(const SpatialConfiguration& c,
    const LowbandMimoArtifact& artifact,const std::function<bool()>& cancel={})
{
    juce::String error;
    const auto metadata=juce::JSON::parse(juce::String(artifact.metadataJson));
    const auto measurements=metadata["source_measurements"];
    if(!measurements.isArray()){error="Source MIMO has no original ORIR provenance.";return error;}
    const auto effectiveIdentity=effectiveBrirSourceIdentity(c,cancel);
    if(effectiveIdentity.isEmpty())return "Cannot verify the effective original source preparation.";
    int digitalCount=0;juce::String digitalIdentity;
    for(const auto& entry:*measurements.getArray())if(entry["reference_kind"].toString()==sourceVirtualTiming||entry["source_virtual_reference"].isObject())
    {
        const auto certificate=entry["source_virtual_reference"];
        if(!artifact.sourceOnly)return "Digital source reference is source-only; a physical artifact cannot use its timing model.";
        if(artifact.offlineQualified)return "Digital source reference cannot claim physical offline qualification.";
        if(entry["reference_kind"].toString()!=sourceVirtualTiming)return "Digital source reference timing token changed. Capture and regenerate.";
        if(!sourceVirtualCertificateValid(certificate))return "Digital source reference certificate is invalid or edited. Capture and regenerate.";
        if(certificate["effective_source_preparation_sha256"].toString()!=effectiveIdentity)
            return "Digital source reference effective BRIR preparation changed. Capture and regenerate.";
        if(digitalIdentity.isNotEmpty()&&digitalIdentity!=certificate["sha256"].toString())return "Mixed digital source-reference models cannot be combined.";
        digitalIdentity=certificate["sha256"].toString();++digitalCount;
    }
    if(digitalCount&&digitalCount!=measurements.getArray()->size())return "Digital source reference is incomplete or mixed with another timing domain.";
    std::set<juce::String> commonPositions;bool first=true;
    const auto catalogue=channelCatalogue();
    for(const auto& assignment:c.virtualBrirs)
    {
        const auto index=findChannel(catalogue,assignment.channelId);
        if(index<0||catalogue.channels[(size_t)index].isLfe||assignment.stereoFile.isEmpty())continue;
        if(cancel&&cancel()){error="Source verification superseded.";return error;}
        const juce::File omni(assignment.omniFile);juce::MemoryBlock wave;
        if(omni.getSize()>128ll*1024*1024||!omni.loadFileAsData(wave)){error="Cannot verify original source ORIR.";return error;}
        const auto hash=juce::SHA256(wave.getData(),wave.getSize()).toHexString();std::set<juce::String> positions;
        for(const auto& entry:*measurements.getArray())
        if(entry["speaker"].toString().toStdString()==assignment.channelId&&entry["sha256"].toString()==hash
            &&entry["channel"].isInt()&&(int)entry["channel"]==assignment.omniChannel
            &&entry["crop_start_sample"].isInt()&&(int)entry["crop_start_sample"]==0
            &&entry["effective_source_preparation_sha256"].toString()==effectiveIdentity)positions.insert(entry["position"].toString());
        if(first){commonPositions=positions;first=false;}
        else{std::set<juce::String> intersection;std::set_intersection(commonPositions.begin(),commonPositions.end(),positions.begin(),positions.end(),std::inserter(intersection,intersection.end()));commonPositions=std::move(intersection);}
    }
    if(first||commonPositions.empty()){error="MIMO original ORIR hashes/channels, effective source preparation, or common uncropped receiver position no longer match. Rebuild and explicitly apply the source matrix.";return error;}
    return {};
}
inline juce::String loadSourceOrirMimoArtifact(const SpatialConfiguration& c,
    std::shared_ptr<const LowbandMimoArtifact>& artifact,const std::function<bool()>& cancel={})
{
    juce::MemoryBlock bytes;const juce::File file(c.sourceMimoFile);juce::String error;
    if(file.getSize()>129ll*1024*1024||!file.loadFileAsData(bytes)||juce::SHA256(bytes.getData(),bytes.getSize()).toHexString()!=c.sourceMimoSha256)
        return "Source MIMO artifact is missing, oversized or changed (SHA256).";
    if(!decodeLowbandMimoArtifact(bytes.getData(),bytes.getSize(),artifact,error))return error;
    return verifySourceOrirMimoProvenance(c,*artifact,cancel);
}
inline PreparedSpatialBrir prepareSourceOrirMimo(const std::vector<StereoBrir>& source,
    const SpatialConfiguration& c,juce::String& report,
    const std::function<bool()>& cancel = {}, int* referenceSamples = nullptr)
{
    PreparedSpatialBrir result;
    if(c.correctionMode==0)
    {
        if(cancel&&cancel()){result.error="Source preparation superseded.";return result;}
        result.responses=source;if(referenceSamples)*referenceSamples=0;return result;
    }
    if(const auto error=sourceOrirMimoUnavailable(c);error.isNotEmpty()){result.error=error;return result;}
    SourceOrirMimoSettings settings;settings.sharedTimeAndLevelReference=c.sourceMimoSharedReference;settings.upperHz=c.correctionUpperHz;
    SourceOrirMimoDesign design;std::vector<StereoBrir> alignedSource;const auto* plant=&source;int digitalGuard=0;
    if(c.correctionMode==4)
    {
        std::shared_ptr<const LowbandMimoArtifact> artifact;
        if(const auto error=loadSourceOrirMimoArtifact(c,artifact,cancel);error.isNotEmpty()){result.error=error;return result;}
        const auto metadata=juce::JSON::parse(juce::String(artifact->metadataJson));const auto entries=metadata["source_measurements"];
        if(entries.isArray()&&!entries.getArray()->isEmpty()&&entries[0]["reference_kind"].toString()==sourceVirtualTiming)
        {
            const auto certificate=entries[0]["source_virtual_reference"];
            auto digital=prepareSourceVirtualReference(source,effectiveBrirSourceIdentity(c,cancel),cancel);
            if(!digital||digital.certificate["sha256"].toString()!=certificate["sha256"].toString())
            {result.error=digital?"Effective BRIR/ORIR samples no longer match the source digital-reference model. Capture and regenerate.":digital.error;return result;}
            digitalGuard=digital.commonGuardSamples;alignedSource=std::move(digital.responses);plant=&alignedSource;
            report+="Source-only digital reference: "+juce::String(sourceVirtualModel)+"; common BRIR guard "+juce::String(digitalGuard)
                +" samples ("+juce::String(digitalGuard/48.0,3)+" ms); exact per-direction ORIR integer padding. BRIR levels, ITD and inter-direction timing retained; physical clock/propagation/SPL not qualified.\n";
        }
        design=sourceOrirMimoFromArtifact(*plant,*artifact,cancel);
    }
    else design=designSourceOrirMimo(source,settings,cancel);
    report+=design.report;
    if(!design){result.error=design.error;return result;}
    if(referenceSamples)*referenceSamples=design.referenceDelaySamples+digitalGuard;
    return applySourceOrirMimo(*plant,design,cancel);
}
// Caller has already applied its explicit retained import/prefix and the same
// ORIR common prefix. Pure IR edits change the effective original; they never
// refit an HRIR or build a room. Original caller-owned WAV samples stay immutable.
inline BrirSourcePreparationResult prepareEffectiveBrirSource(const std::vector<StereoBrir>& source,
    const SpatialConfiguration& c,const std::vector<float>& target,juce::String& report,
    const std::function<bool()>& cancel={},bool processOmnidirectional=true)
{
    auto result=prepareBrirSource(source,effectiveBrirPreparation(c),target,cancel,{},processOmnidirectional);
    if(!result)return result;
    if(c.headphoneRoom.decayEnabled)
    {
        auto envelope=c.headphoneEtc;envelope.enabled=true;juce::String error;
        if(!resolveEtcResponseTarget(c.headphoneEtcTargetCsv,envelope,report,error,cancel))
        {result.responses.clear();result.error=error;return result;}
        auto settings=c.headphoneRoom;settings.mode=0;settings.decayEnabled=true;
        auto decayed=prepareHeadphoneRoom(result.responses,settings,envelope,cancel,processOmnidirectional);
        if(!decayed){result.responses.clear();result.error=decayed.error;return result;}
        result.responses=std::move(decayed.responses);result.report+=decayed.report;
    }
    result.report+="Effective original prepared before source MIMO; recorded scale and declared source timing retained.\n";
    return result;
}
inline BrirSourcePreparationResult prepareProcessedBrirSource(const std::vector<StereoBrir>& source,
    const SpatialConfiguration& c,const std::vector<float>& target,juce::String& report,
    const std::function<bool()>& cancel={},
    const std::function<void(const std::vector<StereoBrir>&)>& observeEffective={})
{
    if(c.brirPreparation.binauralMimo&&c.correctionMode!=0)
    {
        BrirSourcePreparationResult failure;
        failure.error=sourceOrirMimoUnavailable(c);
        return failure;
    }
    auto result=prepareEffectiveBrirSource(source,c,target,report,cancel,c.correctionMode==3||c.correctionMode==4);
    if(!result)return result;
    if(observeEffective)observeEffective(result.responses);
    if(cancel&&cancel()){result.responses.clear();result.error="Source preparation superseded.";return result;}
    if(c.brirPreparation.binauralMimo)
        return prepareBinauralBrirs(std::move(result),cancel);
    if(c.correctionMode!=0)
    {
        int reference=0;auto processed=prepareSourceOrirMimo(result.responses,c,report,cancel,&reference);
        if(!processed){result.responses.clear();result.error=processed.error;return result;}
        result.responses=std::move(processed.responses);result.delaySamples+=reference;
        result.report+="Source MIMO applied once to the effective original BRIR and ORIR; every reconstruction reference uses this result.\n";
    }
    return result;
}

}
