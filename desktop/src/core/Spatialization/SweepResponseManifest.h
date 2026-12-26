#pragma once
#include "SpatialConfiguration.h"
#include <map>
#include <set>
#include <cmath>
#include <filesystem>
#include <memory>

namespace xtc::spatial
{
inline bool matchesSweepWavFile(const juce::String& name,const juce::File& wav)
{
    const auto selected=wav.getFileName();
    if(name==selected)return true;
    if(!name.equalsIgnoreCase(selected))return false;

    // Case sensitivity can vary per volume or directory. Accept a spelling
    // variant only if both paths resolve to the same file.
    const auto path=[](const juce::File& file)->std::filesystem::path
    {
       #if JUCE_WINDOWS
        return file.getFullPathName().toWideCharPointer();
       #else
        return file.getFullPathName().toRawUTF8();
       #endif
    };
    std::error_code error;
    return std::filesystem::equivalent(path(wav),path(wav.getSiblingFile(name)),error);
}
struct SweepResponseMap
{
    struct Direction {std::string id;int left=-1,right=-1,omni=-1;double distance=1;bool measured=false;double azimuth=0,elevation=0;};
    std::vector<Direction> directions;
    bool hasPose=false, centrePose=false, virtualOnly=false;
};
// Worker-only. The manifest is data, never executable instructions. Bind it to
// the selected WAV and require a complete one-to-one channel table.
inline bool readSweepResponseMap(const juce::File& wav,bool earPair,SweepResponseMap& out,juce::String& error,bool physical=false)
{
    SweepResponseMap parsed;
    const auto file=wav.getSiblingFile("layout-response.json");
    const auto fail=[&](juce::String why){error=wav.getFileName()+": "+why;return false;};
    if(!file.existsAsFile()||file.getSize()>1024*1024)return fail("Choose the exported WAV beside layout-response.json, or select an explicit measurement profile / custom order.");
    const auto json=juce::JSON::parse(file);const auto* object=json.getDynamicObject();
    if(!object||object->getProperty("format").toString()!="SPARC-layout-response-v1"
        ||object->getProperty("purpose").toString()!="room-response")return fail("This is not a room-response measurement manifest.");
    parsed.virtualOnly=object->hasProperty("virtualAudition");
    parsed.hasPose=object->hasProperty("measurementPose");
    if(physical&&parsed.virtualOnly)return fail("Virtual audition responses cannot define physical geometry.");
    const bool room=physical&&parsed.hasPose;
    if(parsed.hasPose)
    {
        const auto pose=object->getProperty("measurementPose");
        const auto within=[](const juce::var& v,double margin)
        {return (v.isInt()||v.isInt64()||v.isDouble())&&std::abs(double(v))<=margin;};
        parsed.centrePose=within(pose["targetXCm"],0)&&within(pose["targetZCm"],0)
            &&within(pose["xCm"],3)&&within(pose["zCm"],3)&&within(pose["yCm"],4);
    }
    juce::AudioFormatManager formats;formats.registerBasicFormats();
    std::unique_ptr<juce::AudioFormatReader> reader(formats.createReaderFor(wav));
    if(!reader)return fail("Cannot open the selected response WAV.");
    if(!matchesSweepWavFile(object->getProperty("wavFile").toString(),wav)
        ||(int)object->getProperty("wavChannels")!=(int)reader->numChannels
        ||(juce::int64)object->getProperty("wavSamples")!=reader->lengthInSamples
        ||(double)object->getProperty("sampleRate")!=reader->sampleRate
        ||reader->numChannels>64)return fail("Manifest does not match the selected WAV's name, channels, length or sample rate.");
    const auto* rows=object->getProperty("channels").getArray();
    if(!rows||rows->size()!=(int)reader->numChannels)return fail("Manifest has an incomplete channel table.");
    const auto catalogue=channelCatalogue();std::set<int> used;std::map<std::string,size_t> groups;
    std::map<std::string,std::pair<int,int>> subs; // ear mask, physical output
    for(const auto& row:*rows)
    {
        auto* entry=row.getDynamicObject();if(!entry)return fail("Invalid channel entry.");
        const auto value=entry->getProperty("wavChannel");
        const int channel=(int)value-1;const auto id=entry->getProperty("directionId").toString().toStdString();
        const int direction=findChannel(catalogue,id);
        const bool sub=id.size()==4&&id.substr(0,3)=="SUB"&&id[3]>='1'&&id[3]<='4';
        if((!value.isInt()&&!value.isInt64())||channel<0||channel>=(int)reader->numChannels||!used.insert(channel).second||(direction<0&&!sub))
            return fail("Channel index or direction is invalid or duplicated.");
        const bool isLfe=sub||catalogue.channels[(size_t)direction].isLfe;
        if(!entry->getProperty("isLfe").isBool()||(bool)entry->getProperty("isLfe")!=isLfe)return fail("LFE identity disagrees with its direction.");
        const auto receiver=entry->getProperty("receiver").toString();
        if(earPair?(receiver!="leftEar"&&receiver!="rightEar"):receiver!="omni")return fail("Select a BRIR ear-pair export or an ORIR mono export as appropriate.");
        if(sub)
        {
            const auto output=entry->getProperty("physicalOutput");const int physical=(int)output;
            if((!output.isInt()&&!output.isInt64())||physical<1||physical>128)return fail("Subwoofer entry needs an explicit physical output.");
            auto [at,added]=subs.emplace(id,std::make_pair(0,physical));
            const int bit=receiver=="leftEar"?1:receiver=="rightEar"?2:4;
            if(at->second.second!=physical||(at->second.first&bit))return fail("Subwoofer ear entries are duplicated or disagree on output.");
            at->second.first|=bit;continue;
        }
        if(isLfe)continue; // Consume legacy LFE slots without changing old indices.
        const auto& nominal=catalogue.channels[(size_t)direction];
        const auto numeric=[](const juce::var& v){return (v.isInt()||v.isInt64()||v.isDouble())&&std::isfinite((double)v);};
        const auto distanceValue=entry->getProperty(room?"roomDistanceMetres":"distanceMetres");
        const bool hasDistance=room||entry->hasProperty("distanceMetres");
        if(hasDistance&&!numeric(distanceValue))return fail("Invalid measurement distance.");
        const double distance=hasDistance?(double)distanceValue:nominal.distanceMetres;
        if(!std::isfinite(distance)||distance<.1||distance>20)return fail("Invalid measurement distance.");
        const bool measured=room||entry->hasProperty("azimuthDegrees")||entry->hasProperty("elevationDegrees");
        const auto azValue=entry->getProperty(room?"roomAzimuthDegrees":"azimuthDegrees");
        const auto elValue=entry->getProperty(room?"roomElevationDegrees":"elevationDegrees");
        const double az=measured?(double)azValue:nominal.azimuthDegrees,el=measured?(double)elValue:nominal.elevationDegrees;
        if(measured&&(!numeric(azValue)||!numeric(elValue)||az< -180||az>180||el< -90||el>90))return fail("Measured angles need numeric azimuth [-180,180] and elevation [-90,90].");
        if(entry->hasProperty("sourceRoleId")&&entry->getProperty("sourceRoleId").toString()!=juce::String(id))return fail("Measured position must retain its original source/AVR role.");
        auto [it,added]=groups.emplace(id,parsed.directions.size());
        if(added)parsed.directions.push_back({id,-1,-1,-1,distance,measured,az,el});
        auto& target=parsed.directions[it->second];
        if(std::abs(target.distance-distance)>.001||target.measured!=measured
           ||std::abs(std::remainder(target.azimuth-az,360.0))>.001||std::abs(target.elevation-el)>.001)return fail("Ear entries disagree on physical speaker geometry.");
        int& slot=receiver=="leftEar"?target.left:receiver=="rightEar"?target.right:target.omni;
        if(slot>=0)return fail("Repeated ear/omni entry for a direction.");slot=channel;
    }
    if(parsed.directions.empty())return fail("No directional responses found.");
    std::set<int> subOutputs;
    for(const auto& [id,sub]:subs)
        if(sub.first!=(earPair?3:4)||!subOutputs.insert(sub.second).second)return fail("Subwoofer response is incomplete or reuses another subwoofer output.");
    for(const auto& d:parsed.directions)if(earPair?(d.left<0||d.right<0):d.omni<0)return fail("A direction is missing an ear or ORIR channel.");
    out=std::move(parsed);error.clear();
    return true;
}
// Geometry-only physical-layout import. The recorded receiver labels select
// the validation path explicitly; no channel-count guess or BRIR is invented.
inline bool readMeasuredSpeakerGeometry(const juce::File& wav,SpatialLayout& out,juce::String& error)
{
    const auto file=wav.getSiblingFile("layout-response.json");
    if(!file.existsAsFile()||file.getSize()>1024*1024){error="Select a measured response WAV beside its layout-response.json.";return false;}
    const auto manifest=juce::JSON::parse(file);const auto* rows=manifest["channels"].getArray();
    if(!rows||rows->isEmpty()){error="Measurement has no receiver channel table.";return false;}
    const auto receiver=(*rows)[0]["receiver"].toString();
    if(receiver!="omni"&&receiver!="leftEar"&&receiver!="rightEar"){error="Measurement receiver must explicitly identify omni or ear channels.";return false;}
    SweepResponseMap mapping;if(!readSweepResponseMap(wav,receiver!="omni",mapping,error,true))return false;
    SpatialLayout geometry{"measured-physical","Measured physical speaker geometry",{}};
    for(const auto& d:mapping.directions)
    {
        if(!d.measured){error="Physical layout import requires explicit measured azimuth and elevation for every speaker; nominal roles alone do not establish its position.";return false;}
        geometry.channels.push_back({d.id,d.id,d.azimuth,d.elevation,d.distance,false});
    }
    out=std::move(geometry);error.clear();return true;
}
}
