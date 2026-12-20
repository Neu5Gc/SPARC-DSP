#include "Persistence/AppPaths.h"
#include "Persistence/AppPaths.h"
#pragma once
#include "SpatialConfiguration.h"
#include "SweepResponseManifest.h"
#include "MeasuredYawImport.h"
#include "DiracMeasurementSequence.h"
#include <algorithm>
#include <cmath>
#include <functional>
#include <set>
#include <map>

namespace xtc::spatial
{
enum class ImpulseBatchSource { multichannelWav, namedFolder, projectArchive, measuredYawFolder };
struct ImpulseBatchOptions
{
    ImpulseBatchSource source = ImpulseBatchSource::multichannelWav;
    juce::File brirFile, omniFile, folder;
    juce::String channelOrder;
    int packing = 0; // 0: interleaved ears, 1: all left then all right, 2: explicit 1-based indices.
    juce::String leftChannels, rightChannels, omniChannels;
    double distanceMetres = 1.0;
    bool wideUsesFrontOmni = false;
    bool useSweepMetadata = false;
    juce::File managedAssetDirectory; // Worker-owned copies; original WAVs are never overwritten.
};
struct ImpulseBatchResult
{
    std::vector<BrirAssignment> assignments;
    juce::String report, error;
    bool cancelled = false;
    std::vector<MeasuredYawPose> measuredYawPoses;
    explicit operator bool() const noexcept { return error.isEmpty() && !cancelled && !assignments.empty(); }
};
inline juce::String impulseExportOrder()
{
    // Intentional exported-WAV order; NOT SpatialLayout catalogue order.
    return "FL, FC, FR, SL, SR, BL, BR, HFL, HFR, HFC, HSL, HSR, TFL, TFR, TML, TMR, TBL, TBR, TC, FWL, FWR";
}
// The built-in sweep generator traverses layout.channels. This is not an AVR
// manufacturer's internal test-tone sequence or the legacy packed WAV order.
inline juce::String measurementImpulseOrder(const SpatialLayout& layout,bool includeLfe)
{
    juce::StringArray ids;
    for(const auto& channel:layout.channels)
        if(!channel.isLfe)ids.add(juce::String(channel.id));else if(includeLfe)ids.add("SKIP");
    return ids.joinIntoString(", ");
}
// Layout-based recorded-response convention, independent of file/user/model.
// Raw calibration events (subs/reference/repeated layouts) are a separate plan.
inline juce::String recordedSweepImpulseOrder(const SpatialLayout& layout)
{
    return diracLayoutOrder(layout);
}
inline juce::String receiverImpulseOrder(LayoutKind kind)
{return recordedSweepImpulseOrder(makeLayout(kind));}
namespace impulse_batch_detail
{
constexpr juce::int64 maximumImpulseSamples=262144;
inline bool parseOrder(const juce::String& text,std::vector<std::string>& ids,juce::String& error)
{
    const auto catalogue=channelCatalogue();std::set<std::string> seen;
    for(const auto& item:juce::StringArray::fromTokens(text,",",""))
    {
        auto id=item.trim().toUpperCase();
        if(id=="C")id="FC";if(id=="HBL")id="HSL";if(id=="HBR")id="HSR";if(id=="TOP")id="TC";
        if(id=="SKIP"){ids.push_back("SKIP");continue;}
        const auto value=id.toStdString();const int index=findChannel(catalogue,value);
        if(index<0||catalogue.channels[(size_t)index].isLfe||!seen.insert(value).second)
        {error="Use unique directional IDs; use SKIP for an unused/LFE slot: "+item;return false;}
        ids.push_back(value);
    }
    if(ids.empty()||ids.size()>32||seen.empty()){error="Select 1..32 measured directions in file order.";return false;}
    return true;
}
inline juce::File named(const juce::File& folder,const std::string& id,bool omni)
{
    return folder.getChildFile(juce::String(id)+(omni?"_omni.wav":".wav"));
}
// Bounded block reads validate all referenced samples off the UI thread. The
// source file is never rewritten, normalised, deconvolved or conditioned.
inline bool validateFile(const juce::File& file,int channels,juce::AudioFormatManager& formats,
                         juce::String& error,const std::function<bool()>& cancelled,bool truncateTail=false)
{
    std::unique_ptr<juce::AudioFormatReader> reader(formats.createReaderFor(file));
    if(!reader){error="Cannot read impulse WAV: "+file.getFullPathName();return false;}
    if(reader->sampleRate!=48000||reader->lengthInSamples<64||(!truncateTail&&reader->lengthInSamples>maximumImpulseSamples)
       ||reader->numChannels!=(unsigned)channels)
    {
        error=file.getFileName()+": expected "+juce::String(channels)+" WAV channels at 48 kHz, 64..262144 impulse samples; found "
            +juce::String((int)reader->numChannels)+" channels, "+juce::String(reader->sampleRate,0)+" Hz, "+juce::String(reader->lengthInSamples)+" samples. Check the order or use Import sweeps for recordings.";
        return false;
    }
    juce::AudioBuffer<float> block(channels,8192);std::vector<float*> pointers((size_t)channels);
    for(int c=0;c<channels;++c)pointers[(size_t)c]=block.getWritePointer(c);
    const auto retained=std::min(reader->lengthInSamples,maximumImpulseSamples);
    for(juce::int64 start=0;start<retained;start+=8192)
    {
        if(cancelled&&cancelled())return false;
        const int count=(int)std::min<juce::int64>(8192,retained-start);
        if(!reader->read(pointers.data(),channels,start,count)){error="Impulse read failed: "+file.getFileName();return false;}
        for(int c=0;c<channels;++c)for(int n=0;n<count;++n)if(!std::isfinite(block.getSample(c,n)))
        {error="Non-finite impulse sample: "+file.getFileName();return false;}
    }
    return true;
}
// Only new imports opt into the explicit tail policy. Existing Project loads
// keep strict validation. All channels share the same sample-zero and cutoff.
inline bool prepareImportedFile(const juce::File& file,int channels,juce::AudioFormatManager& formats,
    const juce::File& requestedDirectory,juce::File& prepared,juce::String& warning,juce::String& error,
    const std::function<bool()>& cancelled)
{
    if(!validateFile(file,channels,formats,error,cancelled,true))return false;
    std::unique_ptr<juce::AudioFormatReader> reader(formats.createReaderFor(file));
    if(!reader){error="Cannot reopen impulse WAV: "+file.getFileName();return false;}
    if(reader->sampleRate!=48000||reader->numChannels!=(unsigned)channels||reader->lengthInSamples<64)
    {error="Impulse format changed during review. Review the file again.";return false;}
    prepared=file;
    if(reader->lengthInSamples<=maximumImpulseSamples)return true;
    const auto originalSamples=reader->lengthInSamples;
    const auto directory=requestedDirectory==juce::File{}?
        app_paths::getSharedDataDirectory().getChildFile("Imported responses"):requestedDirectory;
    if(directory.createDirectory().failed()){error="Cannot create the imported-response folder.";return false;}
    const auto destination=directory.getChildFile("tail-trimmed-"+juce::Uuid().toString()+".wav");
    juce::TemporaryFile temporary(destination);
    auto stream=temporary.getFile().createOutputStream();
    if(!stream){error="Cannot write the shortened impulse copy.";return false;}
    juce::WavAudioFormat wav;
    std::unique_ptr<juce::AudioFormatWriter> writer(wav.createWriterFor(stream.get(),48000,(unsigned)channels,32,{},0));
    if(!writer){error="Cannot create the shortened impulse WAV.";return false;}
    stream.release();juce::AudioBuffer<float> block(channels,8192);
    for(juce::int64 start=0;start<maximumImpulseSamples;start+=8192)
    {
        if(cancelled&&cancelled())return false;
        const int count=(int)std::min<juce::int64>(8192,maximumImpulseSamples-start);
        if(!reader->read(&block,0,count,start,true,true))
        {error="Could not read the retained impulse samples.";return false;}
        // Recheck during the copy too: a source edited after validation cannot
        // introduce a non-finite sample into an attachable managed asset.
        for(int channel=0;channel<channels;++channel)for(int sample=0;sample<count;++sample)
            if(!std::isfinite(block.getSample(channel,sample)))
            {error="Non-finite retained impulse sample: "+file.getFileName();return false;}
        if(!writer->writeFromAudioSampleBuffer(block,0,count))
        {error="Could not write the retained impulse samples.";return false;}
    }
    if(!writer->flush()){error="Could not finish the shortened impulse copy.";return false;}
    writer.reset();
    if(cancelled&&cancelled())return false;
    if(!temporary.overwriteTargetFileWithTemporary()){error="Could not publish the shortened impulse copy.";return false;}
    prepared=destination;
    warning=file.getFileName()+": tail trimmed from "+juce::String(maximumImpulseSamples/48000.0,6)
        +" s to "+juce::String(originalSamples/48000.0,6)+" s ("+juce::String(originalSamples-maximumImpulseSamples)
        +" samples removed). Kept 0.000000 s to "+juce::String(maximumImpulseSamples/48000.0,6)
        +" s on every channel; original file unchanged.\n";
    return true;
}
}

// Worker only. Complete validation precedes returning any attachable batch.
inline ImpulseBatchResult reviewImpulseBatch(const ImpulseBatchOptions& options,
                                             const std::function<bool()>& shouldCancel = {})
{
    ImpulseBatchResult result;
    const auto fail=[&](const juce::String& error){result.error=error;result.assignments.clear();return result;};
    const auto cancelled=[&]{if(shouldCancel&&shouldCancel()){result.cancelled=true;result.assignments.clear();result.measuredYawPoses.clear();return true;}return false;};
    if(cancelled())return result;
    if(options.source==ImpulseBatchSource::projectArchive)return fail("Project measurement banks require managed asset extraction in the import window.");
    if(options.source==ImpulseBatchSource::measuredYawFolder)
    {
        juce::AudioFormatManager formats;formats.registerBasicFormats();
        const auto valid=[&](const juce::File& file,int channels,juce::String& error)
        {return impulse_batch_detail::validateFile(file,channels,formats,error,shouldCancel);};
        if(!reviewMeasuredYawFolder(options.folder,result.measuredYawPoses,result.assignments,
                                    result.report,result.error,valid,shouldCancel))
        {
            if(cancelled())result.error.clear();
            return result;
        }
        cancelled();
        return result;
    }
    if(options.useSweepMetadata&&options.source==ImpulseBatchSource::multichannelWav)
    {
        SweepResponseMap brir,omni;auto mapped=options;mapped.useSweepMetadata=false;mapped.packing=2;
        const bool hasBrir=options.brirFile!=juce::File(),hasOmni=options.omniFile!=juce::File();
        if(!hasBrir&&!hasOmni)return fail("Select a measurement WAV first.");
        if((hasBrir&&!readSweepResponseMap(options.brirFile,true,brir,result.error))
            ||(hasOmni&&!readSweepResponseMap(options.omniFile,false,omni,result.error)))return result;
        // A centred listener may turn relative to the room. Compare the
        // speaker in room coordinates, then attach the original head ray.
        SweepResponseMap room;
        if(hasBrir&&hasOmni)
        {
            if(brir.virtualOnly||omni.virtualOnly)return fail("Do not stack ORIR on a virtual audition response.");
            if(brir.hasPose)
            {
                if(!brir.centrePose)return fail("Off-centre BRIR needs its own verified omni position. Import BRIR alone.");
                if(!readSweepResponseMap(options.brirFile,true,room,result.error,true))return result;
            }
        }
        const auto& directions=hasBrir?brir.directions:omni.directions;
        if(hasBrir&&hasOmni&&brir.directions.size()!=omni.directions.size())return fail("BRIR and ORIR measurements contain different direction sets.");
        juce::StringArray ids,left,right,indices;
        for(const auto& d:directions)
        {
            ids.add(juce::String(d.id));left.add(juce::String(d.left+1));right.add(juce::String(d.right+1));
            if(hasOmni)
            {
                const auto found=std::find_if(omni.directions.begin(),omni.directions.end(),[&](const auto& o){return o.id==d.id;});
                if(found==omni.directions.end())return fail("BRIR and ORIR direction IDs do not match.");
                const auto sameRole=std::find_if(room.directions.begin(),room.directions.end(),[&](const auto& r){return r.id==d.id;});
                if(brir.hasPose&&sameRole==room.directions.end())return fail("Missing speaker room geometry.");
                const auto& speaker=brir.hasPose?*sameRole:d;
                if(found->measured!=speaker.measured||std::abs(std::remainder(found->azimuth-speaker.azimuth,360.0))>.001
                    ||std::abs(found->elevation-speaker.elevation)>.001||std::abs(found->distance-speaker.distance)>.001)
                    return fail("BRIR and ORIR physical speaker geometry does not match.");
                indices.add(juce::String(found->omni+1));
            }
        }
        mapped.channelOrder=ids.joinIntoString(",");mapped.leftChannels=left.joinIntoString(",");mapped.rightChannels=right.joinIntoString(",");mapped.omniChannels=indices.joinIntoString(",");
        result=reviewImpulseBatch(mapped,shouldCancel);
        if(result){for(size_t i=0;i<result.assignments.size();++i){auto& assignment=result.assignments[i];const auto& d=directions[i];assignment.distanceMetres=d.distance;assignment.hasMeasuredDirection=d.measured;assignment.azimuthDegrees=d.azimuth;assignment.elevationDegrees=d.elevation;}
            result.report="Mapping verified from layout-response.json; LFE slots are excluded without shifting ear channels.\n"+result.report;}
        return result;
    }
    if(!std::isfinite(options.distanceMetres)||options.distanceMetres<.1||options.distanceMetres>20)return fail("Invalid default speaker distance.");
    std::vector<std::string> ids;if(!impulse_batch_detail::parseOrder(options.channelOrder,ids,result.error))return result;
    const bool folder=options.source==ImpulseBatchSource::namedFolder;
    if(options.packing<0||options.packing>2)return fail("Invalid WAV packing.");
    if(!folder&&options.source!=ImpulseBatchSource::multichannelWav)return fail("Unknown impulse source mode.");
    bool hasBrir=options.brirFile!=juce::File(),hasOmni=options.omniFile!=juce::File();
    if(folder)
    {
        if(!options.folder.isDirectory())return fail("Select the folder containing FL.wav / FL_omni.wav etc.");
        hasBrir=hasOmni=false;
        for(const auto& id:ids)
        {
            hasBrir=hasBrir||impulse_batch_detail::named(options.folder,id,false).existsAsFile();
            hasOmni=hasOmni||impulse_batch_detail::named(options.folder,id,true).existsAsFile();
            if(options.wideUsesFrontOmni&&(id=="FWL"||id=="FWR"))
                hasOmni=hasOmni||impulse_batch_detail::named(options.folder,id=="FWL"?"FL":"FR",true).existsAsFile();
        }
    }
    if(!hasBrir&&!hasOmni)return fail("Select BRIR, ORIR, or both. No matching response files were found.");
    juce::AudioFormatManager formats;formats.registerBasicFormats();std::map<juce::String,juce::File> preparedFiles;
    juce::String trimWarnings;
    const auto check=[&](const juce::File& file,int channels)
    {
        if(preparedFiles.count(file.getFullPathName()))return true;
        juce::File prepared;juce::String warning;
        if(!impulse_batch_detail::prepareImportedFile(file,channels,formats,options.managedAssetDirectory,prepared,warning,result.error,shouldCancel))
        {if(shouldCancel&&shouldCancel())result.cancelled=true;return false;}
        preparedFiles[file.getFullPathName()]=prepared;trimWarnings+=warning;
        return true;
    };
    std::vector<int> left,right,omni;
    if(!folder)
    {
        const auto parseMap=[&](const juce::String& text,std::vector<int>& values)
        {
            for(const auto& item:juce::StringArray::fromTokens(text,",",""))
            {
                const auto token=item.trim();
                if(token.isEmpty()||!token.containsOnly("0123456789"))return false;
                const int n=token.getIntValue();if(n<1||n>64)return false;values.push_back(n-1);
            }
            return values.size()==ids.size();
        };
        if(options.packing==2)
        {
            if((hasBrir&&(!parseMap(options.leftChannels,left)||!parseMap(options.rightChannels,right)))
                ||(hasOmni&&!parseMap(options.omniChannels,omni)))
                return fail("Explicit channel lists need one 1-based WAV index per direction/slot (1..64).");
        }
        else for(int i=0;i<(int)ids.size();++i)
        {left.push_back(options.packing==0?2*i:i);right.push_back(options.packing==0?2*i+1:i+(int)ids.size());omni.push_back(i);}
        if(options.packing!=2&&hasBrir&&hasOmni&&options.brirFile==options.omniFile)
            return fail("Use explicit indices when BRIR and ORIR share one WAV.");
        const auto validateMapped=[&](const juce::File& file,int expected,const std::vector<int>& a,const std::vector<int>& b)
        {
            std::unique_ptr<juce::AudioFormatReader> reader(formats.createReaderFor(file));
            if(!reader){result.error="Cannot read impulse WAV: "+file.getFullPathName();return false;}
            const int count=(int)reader->numChannels;
            if(count<1||count>64){result.error="WAV must contain 1..64 channels.";return false;}
            for(const auto* list:{&a,&b})for(int index:*list)if(index>=count){result.error="Selected WAV channel is outside "+file.getFileName();return false;}
            return check(file,options.packing==2?count:expected);
        };
        if((hasBrir&&!validateMapped(options.brirFile,(int)ids.size()*2,left,right))
           ||(hasOmni&&!validateMapped(options.omniFile,(int)ids.size(),omni,{})))return result;
        if(hasBrir)for(size_t i=0;i<ids.size();++i)if(left[i]==right[i])return fail("Left and right ears must use different WAV channels.");
    }
    result.report="Reviewed impulse attachment. Responses longer than 262144 samples are tail-trimmed in a separate copy; no alignment, normalization or automatic correction is performed.\n"
                  "WAV channel numbers below start at 1. Verify each ear and direction against the receiver export.\n";
    for(size_t index=0;index<ids.size();++index)
    {
        if(cancelled())return result;
        if(ids[index]=="SKIP"){result.report+="Slot "+juce::String((int)index+1)+": skipped (no ear target).\n";continue;}
        BrirAssignment entry;entry.channelId=ids[index];entry.distanceMetres=options.distanceMetres;
        if(hasBrir)
        {
            const auto file=folder?impulse_batch_detail::named(options.folder,ids[index],false):options.brirFile;
            if(folder&&!check(file,2)){result.assignments.clear();return result;}
            entry.stereoFile=preparedFiles.at(file.getFullPathName()).getFullPathName();entry.leftChannel=folder?0:left[index];entry.rightChannel=folder?1:right[index];
        }
        if(hasOmni)
        {
            auto file=folder?impulse_batch_detail::named(options.folder,ids[index],true):options.omniFile;
            if(folder&&!file.existsAsFile()&&options.wideUsesFrontOmni&&(ids[index]=="FWL"||ids[index]=="FWR"))
            {
                const std::string front=ids[index]=="FWL"?"FL":"FR";
                file=impulse_batch_detail::named(options.folder,front,true);
                result.report+=juce::String(ids[index])+" ORIR -> "+juce::String(front)+" (explicit head-turn reuse).\n";
            }
            if(folder&&!check(file,1)){result.assignments.clear();return result;}
            entry.omniFile=preparedFiles.at(file.getFullPathName()).getFullPathName();entry.omniChannel=folder?0:omni[index];
        }
        result.report+=juce::String(entry.channelId)+" | BRIR "+(entry.stereoFile.isEmpty()?juce::String("keep existing"):
            juce::File(entry.stereoFile).getFileName()+" [L "+juce::String(entry.leftChannel+1)+", R "+juce::String(entry.rightChannel+1)+"]")
            +" | ORIR "+(entry.omniFile.isEmpty()?juce::String("keep existing"):
            juce::File(entry.omniFile).getFileName()+" ["+juce::String(entry.omniChannel+1)+"]")+"\n";
        result.assignments.push_back(std::move(entry));
    }
    if(cancelled())return result;
    if(trimWarnings.isNotEmpty())result.report="TAIL TRIM NOTICE\n"+trimWarnings+"\n"+result.report;
    result.report+="Attach updates these virtual responses together; other directions, physical speakers, EQ and input routing are retained. Generate and apply after reviewing.\n";
    return result;
}

// A centre ORIR belongs to the fixed world source at every yaw. If the
// underlying ear pair or geometry changed, it is no longer this tracked set.
inline void reconcileMeasuredYaw(SpatialConfiguration& c)
{
    const auto neutral=std::find_if(c.measuredYawPoses.begin(),c.measuredYawPoses.end(),
        [](const auto& p){return p.targetYawDegrees==0;});
    if(neutral==c.measuredYawPoses.end())return;
    bool same=neutral->assignments.size()==c.virtualBrirs.size();
    for(auto& pose:c.measuredYawPoses)for(auto& a:pose.assignments)
    {
        const auto it=std::find_if(c.virtualBrirs.begin(),c.virtualBrirs.end(),[&](const auto& r){return r.channelId==a.channelId;});
        if(it==c.virtualBrirs.end()){same=false;continue;}
        if(pose.targetYawDegrees==0&&(a.stereoFile!=it->stereoFile||a.stereoSha256!=it->stereoSha256
            ||a.leftChannel!=it->leftChannel||a.rightChannel!=it->rightChannel||!it->hasMeasuredDirection
            ||std::abs(a.azimuthDegrees-it->azimuthDegrees)>.001||std::abs(a.elevationDegrees-it->elevationDegrees)>.001
            ||std::abs(a.distanceMetres-it->distanceMetres)>.001))same=false;
        a.omniFile=it->omniFile;a.omniChannel=it->omniChannel;
    }
    if(!same)c.measuredYawPoses.clear();
}

// Message-thread transaction: pure metadata only, no I/O or filter generation.
inline bool applyImpulseBatch(SpatialConfiguration& configuration,const ImpulseBatchResult& batch,juce::String& error)
{
    if(!batch){error=batch.error.isNotEmpty()?batch.error:juce::String("No reviewed batch to attach.");return false;}
    auto next=configuration;std::set<std::string> seen;bool newBrir=false;const auto catalogue=channelCatalogue();
    // A measured set is one complete replacement. Never mix an old direction
    // or its ORIR into the neutral take, including on a failed transaction.
    if(!batch.measuredYawPoses.empty())next.virtualBrirs.clear();
    for(const auto& entry:batch.assignments)
    {
        const int index=findChannel(catalogue,entry.channelId);
        if(index<0||catalogue.channels[(size_t)index].isLfe||!seen.insert(entry.channelId).second
           ||entry.leftChannel<0||entry.rightChannel<0||entry.leftChannel>63||entry.rightChannel>63||entry.leftChannel==entry.rightChannel
           ||entry.omniChannel<0||entry.omniChannel>63||!std::isfinite(entry.distanceMetres)||entry.distanceMetres<.1||entry.distanceMetres>20
           ||!validMeasuredDirection(entry)||(entry.stereoFile.isEmpty()&&entry.omniFile.isEmpty()))
        {error="Invalid reviewed response mapping; draft unchanged.";return false;}
        auto it=std::find_if(next.virtualBrirs.begin(),next.virtualBrirs.end(),[&](const auto& v){return v.channelId==entry.channelId;});
        if(it==next.virtualBrirs.end())
        {
            if(entry.stereoFile.isEmpty()){error="ORIR-only import needs an existing BRIR for "+juce::String(entry.channelId)+".";return false;}
            if(next.virtualBrirs.size()>=32){error="Too many virtual responses.";return false;}
            next.virtualBrirs.push_back(entry);newBrir=true;
        }
        else
        {
            // ORIR describes the same physical source. Do not attach a matching
            // role from a different installation over a measured BRIR.
            if(entry.stereoFile.isEmpty()&&entry.hasMeasuredDirection&&it->hasMeasuredDirection
                &&(std::abs(std::remainder(entry.azimuthDegrees-it->azimuthDegrees,360.0))>.001
                    ||std::abs(entry.elevationDegrees-it->elevationDegrees)>.001||std::abs(entry.distanceMetres-it->distanceMetres)>.001))
            {error="ORIR geometry differs from the retained BRIR; draft unchanged.";return false;}
            if(entry.stereoFile.isEmpty()&&it->stereoFile.isEmpty()){error="Missing existing BRIR for "+juce::String(entry.channelId)+".";return false;}
            if(entry.stereoFile.isNotEmpty()){it->stereoFile=entry.stereoFile;it->leftChannel=entry.leftChannel;it->rightChannel=entry.rightChannel;it->stereoSha256=entry.stereoSha256;newBrir=true;}
            // A compatible ORIR can round the room angles differently, even
            // representing the rear direction as -180 instead of +180.
            if(entry.hasMeasuredDirection&&(entry.stereoFile.isNotEmpty()||next.measuredYawPoses.empty()||!it->hasMeasuredDirection))
            {it->hasMeasuredDirection=true;it->azimuthDegrees=entry.azimuthDegrees;it->elevationDegrees=entry.elevationDegrees;it->distanceMetres=entry.distanceMetres;}
            if(entry.omniFile.isNotEmpty()){it->omniFile=entry.omniFile;it->omniChannel=entry.omniChannel;}
        }
    }
    next.sharedModel=false;
    if(newBrir)
    {
        next.measuredYawPoses=batch.measuredYawPoses;
        next.virtualLayout=LayoutKind::combined;
        std::set<std::string> attachedIds;
        for(const auto& entry:next.virtualBrirs)if(entry.stereoFile.isNotEmpty())attachedIds.insert(entry.channelId);
        for(int layoutIndex=0;layoutIndex<=25;++layoutIndex)
        {
            const auto kind=(LayoutKind)layoutIndex;const auto layout=makeLayout(kind);size_t count=0;bool exact=true;
            for(const auto& channel:layout.channels)if(!channel.isLfe){++count;exact=exact&&attachedIds.count(channel.id)>0;}
            if(exact&&count==attachedIds.size()){next.listeningLayout=kind;if(attachedIds.count("BC")||!batch.measuredYawPoses.empty())next.virtualLayout=kind;break;}
        }
    }
    else reconcileMeasuredYaw(next);
    configuration=std::move(next);error.clear();return true;
}
}
