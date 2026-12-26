#include "MimoAuthoring.h"
#include "Measurements/RoomCorrectionPrediction.h"
#include "Spatialization/SpatialBrir.h"
#include "Spatialization/SourceOrirMimoPolicy.h"
#include "Spatialization/SourceVirtualReference.h"
#include <juce_cryptography/juce_cryptography.h>
#include <algorithm>
#include <cmath>
#include <map>
#include <set>
#include <stdexcept>

namespace xtc::mimo
{
namespace
{
void require(bool value,const juce::String& error){if(!value)throw std::runtime_error(error.toStdString());}
void checkpoint(const std::function<bool()>& c){require(!c||!c(),"Measurement snapshot cancelled.");}
juce::var object(){return juce::var(new juce::DynamicObject());}
void put(juce::var& v,const char* key,const juce::var& value){v.getDynamicObject()->setProperty(key,value);}
void putFinite(juce::var& v,const char* key,double value){put(v,key,std::isfinite(value)?juce::var(value):juce::var{});}
constexpr int commonPadding=64;
juce::String writeSnapshot(const juce::File& file,const std::vector<float>& samples,const std::function<bool()>& cancel)
{
    require(!samples.empty()&&samples.size()<=524224,"MIMO input exceeds full-response capacity.");
    juce::FileOutputStream out(file);require(out.openedOk(),"Cannot create managed measurement snapshot.");
    const int count=(int)samples.size()+commonPadding,bytes=count*4;
    out.write("RIFF",4);out.writeInt(36+bytes);out.write("WAVEfmt ",8);out.writeInt(16);out.writeShort(3);out.writeShort(1);
    out.writeInt(48000);out.writeInt(192000);out.writeShort(4);out.writeShort(32);out.write("data",4);out.writeInt(bytes);
    for(int n=0;n<commonPadding;++n)out.writeFloat(0);
    for(size_t n=0;n<samples.size();++n){if((n&4095)==0)checkpoint(cancel);require(std::isfinite(samples[n]),"Nonfinite MIMO measurement.");out.writeFloat(samples[n]);}
    out.flush();require(out.getStatus().wasOk(),"Could not finish measurement snapshot.");return juce::SHA256(file).toHexString();
}
juce::var speaker(const juce::String& id,bool sub=false)
{auto v=object();put(v,"id",id);put(v,"low_hz",sub?10:15);put(v,"high_hz",sub?200:22000);put(v,"enabled",true);put(v,"as_input",!sub);return v;}
juce::var position(const juce::String& id,bool timing)
{auto v=object();put(v,"id",id);put(v,"split","train");put(v,"weight",1.0);put(v,"enabled",true);put(v,"timing_eligible",timing);return v;}
juce::var cell(const juce::String& p,const juce::String& s,const juce::File& file,const juce::String& hash,int arrival,int length)
{
    auto v=object();put(v,"position",p);put(v,"speaker",s);put(v,"path",file.getFullPathName());put(v,"sha256",hash);put(v,"channel",0);put(v,"crop_start_sample",0);
    put(v,"arrival_sample",arrival+commonPadding);put(v,"direct_end_sample",std::min(length+commonPadding,arrival+commonPadding+96));put(v,"arrival_kind","unqualified");return v;
}
}
Capture captureSource(const spatial::SpatialConfiguration& configuration,const juce::File& directory,const std::function<bool()>& cancel)
{
    Capture result;
    try
    {
        require(directory.createDirectory().wasOk(),"Cannot create source measurement snapshot directory.");
        const auto effectiveIdentity=spatial::effectiveBrirSourceIdentity(configuration,cancel);
        require(effectiveIdentity.isNotEmpty(),"Cannot verify effective source preparation inputs.");
        auto m=emptyRecipe(true)["measurement"];juce::Array<juce::var> speakers,cells,positions;
        const auto catalogue=spatial::channelCatalogue();juce::AudioFormatManager formats;formats.registerBasicFormats();
        size_t total=0;std::set<std::string> ids;std::map<juce::String,juce::String> responseOwners;
        std::vector<spatial::StereoBrir> raw;
        struct Original{juce::String hash,path;int channel=0;juce::String brirHash,brirPath;int left=0,right=1;};std::vector<Original> originals;
        std::map<juce::String,juce::String> brirHashes;
        for(const auto& assignment:configuration.virtualBrirs)
        {
            checkpoint(cancel);const int index=spatial::findChannel(catalogue,assignment.channelId);
            if(index<0||catalogue.channels[(size_t)index].isLfe||assignment.stereoFile.isEmpty())continue;
            require(ids.insert(assignment.channelId).second,"Duplicate source direction.");
            const juce::File source(assignment.omniFile);require(source.existsAsFile()&&source.getSize()<=128ll*1024*1024,"Attach a complete ORIR for "+juce::String(assignment.channelId));
            juce::MemoryBlock bytes;require(source.loadFileAsData(bytes),"Cannot snapshot original ORIR.");const auto originalHash=juce::SHA256(bytes.getData(),bytes.getSize()).toHexString();
            if(!brirHashes.count(assignment.stereoFile))brirHashes[assignment.stereoFile]=juce::SHA256(juce::File(assignment.stereoFile)).toHexString();
            const auto& channel=catalogue.channels[(size_t)index];
            spatial::SpatialDirection direction{juce::String(channel.id),channel.azimuthDegrees,channel.elevationDegrees,1.0,false};
            auto loaded=spatial::loadStereoBrir(direction,juce::File(assignment.stereoFile),formats,assignment.leftChannel,assignment.rightChannel,
                configuration.brirPlaybackTaps,cancel,assignment.stereoSha256);
            require((bool)loaded,loaded.error);
            auto stream=std::make_unique<juce::MemoryInputStream>(bytes,false);std::unique_ptr<juce::AudioFormatReader> reader(formats.createReaderFor(std::move(stream)));
            require(reader&&reader->sampleRate==48000&&reader->numChannels>=1&&reader->numChannels<=64&&reader->lengthInSamples>1&&reader->lengthInSamples<=262144,"Source ORIR must be finite full-length 48 kHz audio.");
            require(assignment.omniChannel>=0&&assignment.omniChannel<(int)reader->numChannels,"ORIR file-channel index is invalid.");
            total+=(size_t)reader->lengthInSamples+loaded.response.ears[0].size()+loaded.response.ears[1].size();require(total<=40000000,"Source snapshot exceeds the 40M-sample tensor budget.");
            juce::AudioBuffer<float> buffer((int)reader->numChannels,(int)reader->lengthInSamples);require(reader->read(&buffer,0,buffer.getNumSamples(),0,true,true),"Cannot decode ORIR snapshot.");
            loaded.response.omnidirectionalImpulse.assign(buffer.getReadPointer(assignment.omniChannel),buffer.getReadPointer(assignment.omniChannel)+buffer.getNumSamples());
            raw.push_back(std::move(loaded.response));originals.push_back({originalHash,source.getFullPathName(),assignment.omniChannel,
                brirHashes[assignment.stereoFile],assignment.stereoFile,assignment.leftChannel,assignment.rightChannel});
        }
        require(raw.size()>=2&&raw.size()<=24,"Attach at least two matched BRIR / ORIR directions.");
        std::vector<float> target;juce::String report,error;
        if(configuration.brirPreparation.bassEnabled)
            require(spatial::loadBassResponseTarget(configuration.brirPreparation.bassTargetFile,configuration.brirPreparation.bassTargetChannel,target,report,error,cancel),error);
        auto timing=spatial::prepareFilterLatency(raw,target,configuration.filterLatency,cancel);require((bool)timing,timing.error);
        require(spatial::applyBrirSourceOmniPrefix(timing.responses,timing.appliedBrirTrimSamples,error,cancel),error);
        auto effective=spatial::prepareEffectiveBrirSource(timing.responses,configuration,timing.target,report,cancel);require((bool)effective,effective.error);
        require(effective.responses.size()==originals.size(),"Effective source direction count changed during preparation.");
        auto reference=spatial::prepareSourceVirtualReference(effective.responses,effectiveIdentity,cancel);require(bool(reference),reference.error);
        put(m,"timing_reference",spatial::sourceVirtualTiming);put(m,"source_virtual_reference",reference.certificate);
        for(size_t index=0;index<reference.responses.size();++index)
        {
            checkpoint(cancel);const auto& response=reference.responses[index];const auto& original=originals[index];
            const auto& signal=response.omnidirectionalImpulse;
            const auto arrival=spatial::detectBrirDirectArrival(signal,12,cancel);require((bool)arrival,response.direction.id+": direct arrival needs a valid effective ORIR: "+arrival.error);
            const auto file=directory.getChildFile(juce::String((int)cells.size())+".wav");const auto hash=writeSnapshot(file,signal,cancel);
            auto c=cell("source",response.direction.id,file,hash,arrival.peakSample,(int)signal.size());
            // The solver sees this effective snapshot. The immutable original
            // trace remains independent, so no source WAV is rewritten or relabelled.
            put(c,"original_sha256",original.hash);put(c,"original_channel",original.channel);put(c,"original_path",original.path);put(c,"common_padding_samples",commonPadding);
            put(c,"effective_source_preparation_sha256",effectiveIdentity);
            put(c,"original_brir_sha256",original.brirHash);put(c,"original_brir_path",original.brirPath);
            put(c,"original_brir_left",original.left);put(c,"original_brir_right",original.right);
            put(c,"arrival_kind","verified_direct");put(c,"source_virtual_reference",reference.certificate);
            put(c,"source_virtual_reference_sha256",reference.certificate["sha256"]);
            put(c,"source_virtual_reference_binding_json",spatial::sourceVirtualCellBindingJson(c));
            put(c,"source_virtual_reference_binding_sha256",spatial::sourceVirtualCellBinding(c));
            auto direction=speaker(response.direction.id);
            const auto aliasKey=spatial::sourceVirtualSamplesHash(signal);
            if(const auto owner=responseOwners.find(aliasKey);owner!=responseOwners.end())put(direction,"shared_response_of",owner->second);
            else responseOwners.emplace(aliasKey,response.direction.id);
            cells.add(c);speakers.add(direction);
        }
        require(spatial::effectiveBrirSourceIdentity(configuration,cancel)==effectiveIdentity,"Source responses or preparation inputs changed during capture; capture again.");
        positions.add(position("source",true));put(m,"positions",positions);put(m,"speakers",speakers);put(m,"measurements",cells);result.measurement=m;
        require(spatial::sourceVirtualMeasurementQualified(m),"Digital source reference did not bind its complete snapshot.");
    }
    catch(const std::exception& e){result.error=e.what();}
    return result;
}
Capture capturePhysical(const measurements::RoomCorrectionWorkspace::Snapshot& snapshot,const RoutingState& routing,const juce::File& directory,const std::function<bool()>& cancel,const juce::String& currentTopology,const juce::String& calibrationIdentity)
{
    Capture result;
    try
    {
        require(directory.createDirectory().wasOk(),"Cannot create RC measurement snapshot directory.");
        auto m=emptyRecipe(false)["measurement"];juce::Array<juce::var> speakers,cells,positions;std::set<juce::String> speakerIds;
        struct Timing{bool eligible=true,has=false;double origin=0;int reference=-1,microphone=-1,guard=0;};
        struct Entry{const measurements::MeasurementPath* path;juce::String position;int output,peak;double origin;};
        std::map<juce::String,Timing> times;
        std::vector<Entry> entries;
        size_t total=0;
        for(const auto& path:snapshot.measurements.pathsInDisplayOrder())
        {
            checkpoint(cancel);
            if(path.key.target.domain!=measurements::MeasurementTargetDomain::hardwareOutput||path.key.receiver!=measurements::MeasurementReceiverRole::omnidirectionalMicrophone)continue;
            const int out=path.routingOutputIndex>=0?path.routingOutputIndex:path.key.target.logicalIndex;
            require(juce::isPositiveAndBelow(out,(int)routing.outputChannels.size()),"Measured output no longer exists.");
            const auto& output=routing.outputChannels[(size_t)out];if(output.role!=OutputRole::speaker&&output.role!=OutputRole::lfe)continue;
            require(measurements::responseCalibrationMatches(path.responseCalibrationIdentity, calibrationIdentity),
                    "The measured speaker calibration differs from the current output. Measure the room again before designing MIMO.");
            require(path.verificationAppliedRevision==0&&path.verificationOutputChannels.empty()&&!path.verificationLimited,"Verification responses contain applied correction. Capture the uncorrected speaker plant for MIMO design.");
            const auto id=output.speakerPosition;require(id.isNotEmpty(),"Assign unique speaker identities in RC Output assignments before MIMO generation.");
            require(path.sampleRate==48000&&!path.impulseSamples.empty()&&path.impulseSamples.size()<=262144,"RC MIMO requires complete 48 kHz measurements.");
            const auto p=path.measurementPositionId.isEmpty()?snapshot.measurementPositionId:path.measurementPositionId;require(p.isNotEmpty(),"Measurement position identity is missing.");
            total+=path.impulseSamples.size();require(total<=40000000,"RC snapshot exceeds tensor budget.");
            const auto detected=spatial::detectBrirDirectArrival(path.impulseSamples,12,cancel);
            const int peak=path.validatedDirectPeakSample>=0?path.validatedDirectPeakSample:(detected?detected.peakSample:-1);
            require(peak>=0&&peak<(int)path.impulseSamples.size()-1,"Measured direct arrival is unavailable. Select a valid measurement before MIMO generation.");
            const auto& timing=path.acousticTiming;auto& t=times[p];
            require(measurements::hasConsistentRelativeDelay(timing,path.sampleRate),
                    "Measured relative delay in samples and milliseconds disagrees.");
            const double origin=timing.status==measurements::AcousticTimingStatus::referenceAligned?timing.referenceOriginSample:peak-timing.relativeDelaySamples;
            bool topology=currentTopology.isNotEmpty()&&path.capturedTopologyIdentifier==currentTopology&&path.capturedOutputChannelCount==(int)routing.outputChannels.size()&&path.capturedOutputRoles.size()==routing.outputChannels.size();
            for(size_t index=0;topology&&index<routing.outputChannels.size();++index)topology=path.capturedOutputRoles[index]==routing.outputChannels[index].role;
            const bool usable=topology&&path.physicalMicChannel>=0&&timing.status==measurements::AcousticTimingStatus::valid&&path.validatedDirectPeakSample>=0&&timing.confidence>0&&measurements::isUsableAcousticTiming(timing)&&timing.clockDriftAvailable&&std::abs(timing.clockDriftPpm)<=400&&timing.snrDb>=12;
            if(t.has)
            {
                t.eligible&=t.reference==timing.referenceOutputIndex&&t.microphone==path.physicalMicChannel;
                t.origin=std::max(t.origin,origin);
            }
            else{t.origin=origin;t.reference=timing.referenceOutputIndex;t.microphone=path.physicalMicChannel;t.has=true;}
            t.eligible&=usable;
            entries.push_back({&path,p,out,peak,origin});
        }
        // Independent direct-peak crops need a common origin, never an advance or a clipped tail.
        for(const auto& entry:entries)
        {
            auto& t=times.at(entry.position);
            if(!t.eligible)continue;
            const double shift=t.origin-entry.origin;
            require(std::isfinite(shift)&&shift>=0&&shift<=524224,juce::String::fromUTF8("측정 간 시간차가 너무 큽니다. 시간 기준을 확인하세요."));
            if(std::abs(shift-std::round(shift))>1.e-9)t.guard=measurements::acousticSincRadius;
        }
        for(const auto& entry:entries)
        {
            checkpoint(cancel);
            const auto& path=*entry.path;
            const auto& p=entry.position;
            const auto out=entry.output,peak=entry.peak;
            const auto& output=routing.outputChannels[(size_t)out];
            const auto& id=output.speakerPosition;
            const auto& timing=path.acousticTiming;
            const auto origin=entry.origin;
            const auto& t=times.at(p);
            double shift=t.eligible?t.origin-origin:0;
            if(std::abs(shift-std::round(shift))<=1.e-9)shift=std::round(shift);
            const int whole=(int)std::floor(shift);
            const double fraction=shift-whole;
            const int prefix=whole+(fraction>0?0:t.guard);
            const auto extra=(size_t)(prefix+(fraction>0?2*t.guard:0));
            total+=extra;
            require(total<=40000000&&path.impulseSamples.size()+extra<=524224,
                    juce::String::fromUTF8("시간 정렬 후 측정 길이가 한도를 넘습니다. 시간 기준을 확인하세요."));
            std::vector<float> aligned;
            if(fraction>0)
            {
                juce::String error;
                aligned=measurements::delayAcousticFraction(path.impulseSamples,fraction,cancel,error);
                checkpoint(cancel);
                require(!aligned.empty(),juce::String::fromUTF8("측정 시간 정렬에 실패했습니다. 시간 기준을 확인하세요."));
            }
            else if(prefix>0)aligned=path.impulseSamples;
            if(prefix>0)aligned.insert(aligned.begin(),(size_t)prefix,0.f);
            const auto& signal=aligned.empty()?path.impulseSamples:aligned;
            const auto file=directory.getChildFile(juce::String(cells.size())+".wav");const auto hash=writeSnapshot(file,signal,cancel);
            auto recorded=cell(p,id,file,hash,peak+whole+t.guard,(int)signal.size());auto provenance=object();
            if(fraction>0)put(recorded,"arrival_sample",peak+shift+t.guard+commonPadding);
            if(shift+t.guard>0)put(provenance,"registration_delay_samples",shift+t.guard);
            put(provenance,"input_identity",snapshot.measurementInputIdentity);put(provenance,"microphone_channel",path.physicalMicChannel);put(provenance,"output_index",out);
            put(provenance,"response_calibration",path.responseCalibrationIdentity);put(provenance,"captured_topology",path.capturedTopologyIdentifier);put(provenance,"captured_utc",path.capturedUtc);put(provenance,"timing_status",(int)timing.status);
            put(provenance,"reference_output",timing.referenceOutputIndex);putFinite(provenance,"relative_delay_samples",timing.relativeDelaySamples);putFinite(provenance,"reference_origin_sample",origin);
            put(provenance,"clock_drift_available",timing.clockDriftAvailable);putFinite(provenance,"clock_drift_ppm",timing.clockDriftPpm);putFinite(provenance,"snr_db",timing.snrDb);putFinite(provenance,"confidence",timing.confidence);put(provenance,"timing_message",timing.message);
            put(recorded,"app_capture",provenance);cells.add(recorded);
            if(speakerIds.insert(id).second)speakers.add(speaker(id,output.role==OutputRole::lfe));
        }
        require(!cells.isEmpty(),"No raw RC speaker measurements. Measure the speaker paths in RC > Measurements, then return here. Spatial ORIR is a different source-room dataset.");
        for(const auto& [id,t]:times)positions.add(position(id,t.eligible));
        put(m,"positions",positions);put(m,"speakers",speakers);put(m,"measurements",cells);result.measurement=m;
    }
    catch(const std::exception& e){result.error=e.what();}
    return result;
}
}
