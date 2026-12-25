#include "IrExport.h"
#include "InstalledHeadphoneExport.h"
#include "PreparedBrirSourceCache.h"
#include "Spatialization/SourceOrirMimoPolicy.h"
#include "Spatialization/ResponseDefaults.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <set>
#include <stdexcept>

namespace xtc::spatial
{
namespace
{
void require(bool ok,const juce::String& message)
{if(!ok)throw std::runtime_error(message.toStdString());}
void checkpoint(const std::function<bool()>& cancel)
{require(!(cancel&&cancel()),"IR export cancelled. The partial folder remains INCOMPLETE.");}
juce::String nameFor(IrExportStage stage)
{
    switch(stage)
    {
        case IrExportStage::installedHeadphone:return "installed_headphone_neutral";
        case IrExportStage::renderedBrir:return "rendered_brir_neutral";
        case IrExportStage::rawAttachments:return "attached_measurement_responses";
        case IrExportStage::timePrepared:return "common_prefix_prepared";
        case IrExportStage::sourceMimo:return "source_mimo_corrected";
        case IrExportStage::preparedSource:return "conditioned_source";
        case IrExportStage::preparedBrir:return "prepared_brir";
        case IrExportStage::roomMeasurements:return "room_measurements";
        case IrExportStage::appliedRoomFilters:return "last_applied_room_firs";
    }
    return {};
}
bool writeWave(const juce::File& file,const std::vector<const std::vector<float>*>& channels,
               double sampleRate,const std::function<bool()>& cancel)
{
    require(!channels.empty()&&channels.size()<=2,"IR export requires mono or binaural data.");
    require(std::isfinite(sampleRate)&&sampleRate>=8000&&sampleRate<=384000,"Invalid IR sample rate.");
    size_t frames=0;
    for(const auto* c:channels)
    {
        require(c&&!c->empty()&&c->size()<=(1u<<22),"Empty or oversized impulse response.");
        require(std::all_of(c->begin(),c->end(),[](float v){return std::isfinite(v);}),"Nonfinite impulse response.");
        frames=std::max(frames,c->size());
    }
    const size_t bytes=frames*channels.size()*4;
    auto stream=file.createOutputStream();
    if(!stream||!stream->openedOk()||bytes>0xffffffffu-48u)return false;
    const int rate=(int)std::lround(sampleRate),width=(int)channels.size()*4;
    bool ok=stream->write("RIFF",4)&&stream->writeInt((int)bytes+48)&&stream->write("WAVEfmt ",8)
        &&stream->writeInt(16)&&stream->writeShort(3)&&stream->writeShort((short)channels.size())
        &&stream->writeInt(rate)&&stream->writeInt(rate*width)&&stream->writeShort((short)width)&&stream->writeShort(32)
        &&stream->write("fact",4)&&stream->writeInt(4)&&stream->writeInt((int)frames)
        &&stream->write("data",4)&&stream->writeInt((int)bytes);
    std::array<unsigned char,8192> block{};
    for(size_t start=0;ok&&start<frames;start+=1024)
    {
        checkpoint(cancel);size_t used=0;const auto count=std::min<size_t>(1024,frames-start);
        for(size_t n=0;n<count;++n)for(const auto* channel:channels)
        {
            const float value=start+n<channel->size()?(*channel)[start+n]:0;
            std::uint32_t bits=0;std::memcpy(&bits,&value,4);
            for(int byte=0;byte<4;++byte)block[used++]=(unsigned char)(bits>>(8*byte));
        }
        ok=stream->write(block.data(),used);
    }
    stream->flush();return ok&&stream->getStatus().wasOk();
}
void writeSet(const std::vector<StereoBrir>& set,const juce::File& directory,
              juce::Array<juce::var>& files,const std::function<bool()>& cancel)
{
    require(!set.empty(),"No responses are available in this stage.");
    std::set<juce::String> names;
    for(size_t i=0;i<set.size();++i)
    {
        checkpoint(cancel);const auto& r=set[i];
        const auto stem=juce::String((int)i+1).paddedLeft('0',2)+"_"+juce::File::createLegalFileName(r.direction.id);
        require(names.insert(stem.toLowerCase()).second,"Duplicate IR identity.");
        auto record=std::make_unique<juce::DynamicObject>();record->setProperty("direction",r.direction.id);
        record->setProperty("azimuthDegrees",r.direction.azimuthDegrees);record->setProperty("elevationDegrees",r.direction.elevationDegrees);
        record->setProperty("distanceMetres",r.direction.distanceMetres);
        record->setProperty("sampleRate",r.sampleRate);record->setProperty("brirFile",stem+"_BRIR.wav");
        record->setProperty("brirChannels","1: left ear; 2: right ear");
        require(writeWave(directory.getChildFile(stem+"_BRIR.wav"),{&r.ears[0],&r.ears[1]},r.sampleRate,cancel),"Cannot write BRIR WAV.");
        if(!r.omnidirectionalImpulse.empty())
        {
            require(writeWave(directory.getChildFile(stem+"_ORIR.wav"),{&r.omnidirectionalImpulse},r.sampleRate,cancel),"Cannot write ORIR WAV.");
            record->setProperty("orirFile",stem+"_ORIR.wav");
        }
        files.add(juce::var(record.release()));
    }
}
std::vector<StereoBrir> loadAttachments(const SpatialGraphDesign& graph,bool playbackPrefix,
                                      juce::Array<juce::var>& sources,const std::function<bool()>& cancel)
{
    juce::AudioFormatManager formats;formats.registerBasicFormats();
    const auto& c=graph.configuration;
    const auto catalogue=measuredResponseLayout(channelCatalogue(),c.virtualBrirs);
    std::vector<StereoBrir> result;size_t bytes=0;
    std::vector<const BrirAssignment*> ordered;
    if(!playbackPrefix)
        for(const auto& a:c.virtualBrirs)ordered.push_back(&a);
    else
    {
        SpatialLayout needed=listeningLayoutFor(c);
        if(graph.preparedSource)
        {
            needed.channels.clear();
            for(const auto& response:graph.preparedSource->source.responses)
            {
                const auto index=findChannel(catalogue,response.direction.id.toStdString());
                require(index>=0,"Accepted source cache contains an unknown direction.");
                needed.channels.push_back(catalogue.channels[(size_t)index]);
            }
        }
        else
        {
            if(c.field.enabled||c.correctionMode==3||c.correctionMode==4)
            {
                needed.channels.clear();
                for(const auto& a:c.virtualBrirs)
                {
                    const auto index=findChannel(catalogue,a.channelId);
                    if(index>=0&&!catalogue.channels[(size_t)index].isLfe&&a.stereoFile.isNotEmpty())needed.channels.push_back(catalogue.channels[(size_t)index]);
                }
            }
            int mode=c.headphoneRoom.mode;
            if(c.field.enabled||c.destination!=RenderDestination::headphones)mode=0;
            // Unified Scene prepares source BRIRs before applying virtual XTC.
            if(graph.sceneGraph&&c.rendererMode==RendererMode::spatial&&c.headphoneRoom.mode==1&&c.headphoneRoom.useSpeakerGenerator)mode=0;
            if(mode==1&&c.correctionMode!=3&&c.correctionMode!=4)needed=makeLayout(LayoutKind::stereo);
            else if(mode==2)for(const auto& p:makeLayout(LayoutKind::stereo).channels)
                if(findChannel(needed,p.id)<0)needed.channels.push_back(p);
        }
        for(const auto& p:needed.channels)if(!p.isLfe)
        {
            const auto found=std::find_if(c.virtualBrirs.begin(),c.virtualBrirs.end(),[&](const auto& a){return a.channelId==p.id;});
            require(found!=c.virtualBrirs.end(),"Accepted source direction has no attached response: "+juce::String(p.id));
            ordered.push_back(&*found);
        }
    }
    for(const auto* assignment:ordered)
    {
        const auto& a=*assignment;
        checkpoint(cancel);const auto index=findChannel(catalogue,a.channelId);
        if(index<0||catalogue.channels[(size_t)index].isLfe||a.stereoFile.isEmpty())continue;
        const auto& p=catalogue.channels[(size_t)index];
        SpatialDirection direction{juce::String(p.id),p.azimuthDegrees,p.elevationDegrees,p.distanceMetres,p.isLfe};
        auto loaded=loadStereoBrir(direction,juce::File(a.stereoFile),formats,a.leftChannel,a.rightChannel,
                                   playbackPrefix?c.brirPlaybackTaps:0,cancel,a.stereoSha256);
        require((bool)loaded,loaded.error);
        if(a.omniFile.isNotEmpty())
        {
            juce::String error;require(loadOmnidirectionalImpulse(loaded.response,juce::File(a.omniFile),formats,error,a.omniChannel),error);
        }
        bytes+=(loaded.response.ears[0].size()+loaded.response.ears[1].size()+loaded.response.omnidirectionalImpulse.size())*sizeof(float);
        require(bytes<=128u*1024u*1024u,"Attached response export exceeds 128 MiB worker budget.");
        auto source=std::make_unique<juce::DynamicObject>();source->setProperty("direction",direction.id);
        source->setProperty("brirPath",a.stereoFile);source->setProperty("expectedBrirSha256",a.stereoSha256);
        source->setProperty("leftChannelZeroBased",a.leftChannel);source->setProperty("rightChannelZeroBased",a.rightChannel);
        source->setProperty("orirPath",a.omniFile);source->setProperty("orirChannelZeroBased",a.omniChannel);
        source->setProperty("originalBrirSamples",loaded.sourceSamples);
        source->setProperty("identityPolicy",a.stereoSha256.isNotEmpty()?"BRIR immutable hash verified; ORIR provenance verified separately for source MIMO":"Current attached file; original installed bytes are not independently proven");
        sources.add(juce::var(source.release()));result.push_back(std::move(loaded.response));
    }
    require(!result.empty(),"No attached measured BRIR directions.");return result;
}
void applyRecordedPrefix(std::vector<StereoBrir>& set,int trim)
{
    require(trim>=0,"Invalid accepted common BRIR prefix.");
    for(auto& r:set)for(auto& ear:r.ears)
    {require((size_t)trim<ear.size(),"Accepted prefix exceeds the current attached BRIR.");ear.erase(ear.begin(),ear.begin()+trim);}
}
}

std::vector<IrExportChoice> irExportChoices(const IrExportSnapshot& snapshot)
{
    const auto* g=snapshot.graph?&snapshot.graph->design():nullptr;
    const bool headphone=g&&g->configuration.rawBrirPlayback&&!g->configuration.spatialBypassed
        &&g->configuration.destination==RenderDestination::headphones;
    const bool attached=g&&!g->configuration.virtualBrirs.empty();
    const juce::String noGraph="Apply a measured BRIR Renderer first. Draft controls are never exported as installed filters.";
    std::vector<IrExportChoice> result{
        {IrExportStage::installedHeadphone,"Installed headphone filters | neutral 000","Rendered BRIR, virtual reflections / XTC and headphone EQ. Exact accepted coefficients; downstream hardware RC and engine makeup excluded.",headphone?juce::String{}:noGraph},
        {IrExportStage::renderedBrir,"Rendered BRIR | neutral 000","The accepted directional filters including virtual early/late reflections, before headphone EQ. Live head pose is never read.",headphone?juce::String{}:noGraph},
        {IrExportStage::rawAttachments,"Attached BRIR / ORIR measurements","Selected ears / microphone channels from current attached files, preserving their sample origins and level. Saved BRIR hashes checked when present.",attached?juce::String{}:noGraph},
        {IrExportStage::timePrepared,"BRIR / ORIR common-prefix preparation","Accepted playback length and recorded BRIR prefix removal. With source MIMO active, ORIR follows the same prefix. Alignment, bass replacement, source decay and MIMO are excluded.",attached?juce::String{}:noGraph},
        {IrExportStage::sourceMimo,"Source MIMO corrected BRIR + ORIR","Effective original (prefix, alignment, bass and source decay) followed by the accepted complete source MIMO matrix on both ears and ORIR. Before HRIR / field reconstruction.",g&&(g->configuration.correctionMode==3||g->configuration.correctionMode==4)?juce::String{}:"Apply source ORIR MIMO to the Renderer first."},
        {IrExportStage::preparedSource,"Conditioned BRIR / ORIR source","Exact immutable processed source: effective original preparation followed by optional source MIMO. This is the shared HRIR, direct, room and decoder reference before field modelling and headphone EQ.",g&&g->preparedSource?juce::String{}:"The accepted graph has no source cache (for example, a restored archive). Reapply the Renderer to retain this stage."},
        {IrExportStage::roomMeasurements,"Room Correction measurements","Raw captured measurement IRs with path / receiver labels. These are measurement data, not a claim that correction is active.",snapshot.roomMeasurementsAvailable||(snapshot.room&&!snapshot.room->measurements.pathsInDisplayOrder().empty())?juce::String{}:"No Room Correction measurements are loaded."},
        {IrExportStage::appliedRoomFilters,"Last applied Room Correction FIRs","Persisted FIR coefficients from the last applied RC workspace record. Nonlinear protection and compressors cannot be represented by an IR.",snapshot.appliedRoomAvailable||snapshot.appliedRoom?juce::String{}:"No applied Room Correction record is available."}
    };
    if(g&&g->brirReview)
        result.push_back({IrExportStage::preparedBrir,"Prepared BRIR review set + headphone EQ IR","Exact retained preparation snapshot, timing report and separate headphone EQ. This is not the final synthesized directional field.",{}});
    return result;
}

bool exportIrSnapshot(const IrExportSnapshot& snapshot,IrExportStage stage,const juce::File& directory,
                      juce::String& error,const std::function<bool()>& cancel)
{
    try
    {
        const auto choices=irExportChoices(snapshot);
        const auto choice=std::find_if(choices.begin(),choices.end(),[&](const auto& c){return c.stage==stage;});
        require(choice!=choices.end()&&choice->available(),choice==choices.end()?"Unknown IR stage.":choice->unavailable);
        const auto* graph=snapshot.graph?&snapshot.graph->design():nullptr;
        if(stage==IrExportStage::installedHeadphone||stage==IrExportStage::renderedBrir)
        {
            const bool exported=exportInstalledHeadphoneFilters(*graph,snapshot.graph->earOutputIndices(),!snapshot.spatialEnabled,
                directory,error,cancel,true,stage==IrExportStage::installedHeadphone);
            if(!exported)return false;
            require(directory.getChildFile("COMPLETE.txt").replaceWithText("Neutral 000 export complete. Read installed.json for exact scope, channels and timing."),"Cannot write completion marker.");
            return true;
        }
        if(stage==IrExportStage::preparedBrir)return exportSpatialBrirSet(*graph->brirReview,directory,error,cancel);
        require(directory!=juce::File{}&&!directory.exists(),"Choose a new export folder. Existing files are never overwritten.");
        checkpoint(cancel);require(directory.createDirectory().wasOk(),"Cannot create export folder.");
        const auto incomplete=directory.getChildFile("INCOMPLETE.txt");
        require(incomplete.replaceWithText("Export has not completed. Do not use partial filters."),"Cannot create incomplete marker.");
        auto metadata=std::make_unique<juce::DynamicObject>();juce::Array<juce::var> files,sources;
        metadata->setProperty("formatVersion",1);metadata->setProperty("stage",nameFor(stage));metadata->setProperty("scope",choice->description);
        metadata->setProperty("createdUtc",juce::Time::getCurrentTime().toISO8601(true));
        metadata->setProperty("sampleEncoding","IEEE float32 WAV; no normalization, resampling or inferred speaker mask");
        metadata->setProperty("livePoseExcluded",true);metadata->setProperty("rotationDegrees",juce::Array<juce::var>{0,0,0});
        metadata->setProperty("translationMetres",juce::Array<juce::var>{0,0,0});
        if(graph)
        {
            metadata->setProperty("acceptedConfiguration",serialise(graph->configuration));
            metadata->setProperty("sourceMimoSha256",graph->configuration.sourceMimoSha256);
            metadata->setProperty("spatialEnabledAtCapture",snapshot.spatialEnabled);
        }
        if(stage==IrExportStage::rawAttachments||stage==IrExportStage::timePrepared||stage==IrExportStage::sourceMimo)
        {
            auto responses=loadAttachments(*graph,stage!=IrExportStage::rawAttachments,sources,cancel);
            if(stage!=IrExportStage::rawAttachments)
            {
                applyRecordedPrefix(responses,graph->appliedBrirTrimSamples);
                metadata->setProperty("commonBrirPrefixRemovedSamples",graph->appliedBrirTrimSamples);
                juce::String prefixError;
                const bool sourceMimo=graph->configuration.correctionMode==3||graph->configuration.correctionMode==4;
                if(sourceMimo)require(applyBrirSourceOmniPrefix(responses,graph->appliedBrirTrimSamples,prefixError,cancel),prefixError);
                metadata->setProperty("orirPrefixRemovedSamples",sourceMimo?graph->appliedBrirTrimSamples:0);
            }
            if(stage==IrExportStage::sourceMimo)
            {
                std::vector<float> target;juce::String report,targetError;
                const auto& preparation=graph->configuration.brirPreparation;
                if(preparation.bassEnabled)
                {
                    require(loadBassResponseTarget(preparation.bassTargetFile,preparation.bassTargetChannel,target,report,targetError,cancel),targetError);
                    require(graph->appliedTargetTrimSamples>=0&&(size_t)graph->appliedTargetTrimSamples<target.size(),"Accepted target prefix exceeds the current bass response.");
                    target.erase(target.begin(),target.begin()+graph->appliedTargetTrimSamples);
                }
                auto corrected=prepareProcessedBrirSource(responses,graph->configuration,target,report,cancel);
                require((bool)corrected,corrected.error);responses=std::move(corrected.responses);
                metadata->setProperty("sourcePreparationReferenceDelaySamples",corrected.delaySamples);
                metadata->setProperty("sourceMimoReport",report+corrected.report);
                metadata->setProperty("processingOrder","immutable imported samples -> common prefix -> alignment / bass / source decay -> optional source MIMO -> downstream HRIR / room / field");
                metadata->setProperty("provenance","Reconstructed through the production processed-source pipeline from the accepted recipe and current attachment bytes; complete artifacts and ORIR hashes verified by production source-MIMO policy.");
            }
            metadata->setProperty("sources",sources);writeSet(responses,directory,files,cancel);
        }
        else if(stage==IrExportStage::preparedSource)
        {
            writeSet(graph->preparedSource->source.responses,directory,files,cancel);
            metadata->setProperty("provenance","Exact immutable accepted source cache; no source files reread.");
            metadata->setProperty("preparationReport",graph->preparedSource->source.report);
        }
        else if(stage==IrExportStage::roomMeasurements)
        {
            require(snapshot.room.has_value(),"Room measurement export needs an owning workspace snapshot.");
            for(const auto& path:snapshot.room->measurements.pathsInDisplayOrder())
            {
                checkpoint(cancel);if(path.impulseSamples.empty())continue;
                const auto id=measurements::measurementPathStableId(path.key);
                const auto file=juce::String(files.size()+1).paddedLeft('0',2)+"_"+juce::File::createLegalFileName(id)+".wav";
                require(writeWave(directory.getChildFile(file),{&path.impulseSamples},path.sampleRate,cancel),"Cannot write room measurement.");
                auto record=std::make_unique<juce::DynamicObject>();record->setProperty("file",file);record->setProperty("pathId",id);
                record->setProperty("label",path.stableLabel);record->setProperty("sampleRate",path.sampleRate);
                record->setProperty("positionId",path.measurementPositionId);record->setProperty("captureUtc",path.capturedUtc);
                record->setProperty("validatedDirectPeakSample",path.validatedDirectPeakSample);files.add(juce::var(record.release()));
            }
            metadata->setProperty("workspaceRevision",(juce::int64)snapshot.room->revision);
        }
        else if(stage==IrExportStage::appliedRoomFilters)
        {
            require(snapshot.appliedRoom.has_value(),"Applied RC export needs an owning workspace snapshot.");
            for(const auto& design:snapshot.appliedRoom->designs)
            {
                checkpoint(cancel);if(!design.included||!design.preview||design.preview->design.impulseResponse.empty())continue;
                const auto file=juce::String(files.size()+1).paddedLeft('0',2)+"_"+juce::File::createLegalFileName(design.stableId)+"_RC.wav";
                require(writeWave(directory.getChildFile(file),{&design.preview->design.impulseResponse},design.preview->design.sampleRate,cancel),"Cannot write applied room FIR.");
                auto record=std::make_unique<juce::DynamicObject>();record->setProperty("file",file);record->setProperty("pathId",design.stableId);
                record->setProperty("appliedDelayMs",design.preview->appliedDelayMs);record->setProperty("appliedGainDb",design.preview->appliedGainDb);
                record->setProperty("scope","Stored design FIR only. Separately recorded delay/gain and output routing are not silently baked into these coefficients.");files.add(juce::var(record.release()));
            }
            metadata->setProperty("appliedWorkspaceRevision",snapshot.appliedRoomRevision);
        }
        require(!files.isEmpty(),"This snapshot contains no exportable IR coefficients for the selected stage.");
        metadata->setProperty("files",files);checkpoint(cancel);
        require(directory.getChildFile("manifest.json").replaceWithText(juce::JSON::toString(juce::var(metadata.release()))),"Cannot write export manifest.");
        require(directory.getChildFile("COMPLETE.txt").replaceWithText("Export complete. Read manifest.json for timing, channel mapping and scope."),"Cannot write completion marker.");
        require(incomplete.deleteFile(),"Cannot remove incomplete marker.");error.clear();return true;
    }
    catch(const std::exception& e){error=juce::String::fromUTF8(e.what());return false;}
}
}
