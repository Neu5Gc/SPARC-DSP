#pragma once
#include "UxLabProfile.h"
#include "BoundedJson.h"
#include "Spatialization/SpatialPostEq.h"
#include <juce_cryptography/juce_cryptography.h>
#include <functional>
#include <algorithm>
#include <atomic>

namespace xtc::headphone_presets
{
bool publishNew(const juce::File& staged,const juce::File& destination);
inline std::atomic<unsigned>& revision(){static std::atomic<unsigned> value{0};return value;}
inline juce::File defaultDirectory()
{return ux_lab::dataRoot().getChildFile("Headphone presets");}
inline std::vector<juce::File> inventory(const juce::File& directory)
{
    std::vector<juce::File> result;
    for(const auto& file:directory.findChildFiles(juce::File::findFiles,false,"*.sparcheadphone"))
        if(!file.isSymbolicLink()&&result.size()<256)result.push_back(file);
    std::sort(result.begin(),result.end(),[](const auto& a,const auto& b){return a.getFileName().compareIgnoreCase(b.getFileName())<0;});
    return result;
}
inline std::array<juce::String*,5> paths(spatial::SpatialPostEqSettings& value)
{
    auto& h=value.headphone;
    return {&h.impulseFile,&h.targetCurveFile,&h.transferCurveFile,&h.referenceSiteFile,&h.personalReferenceFile};
}
// Worker path only. Each preset retains copies of every response used by its
// correction, so changing headphones does not depend on temporary import files.
inline bool save(const juce::File& directory,juce::String name,spatial::SpatialPostEqSettings settings,juce::String& error)
{
    error.clear();name=name.trim();
    if(name.isEmpty()||name.length()>80||name.containsAnyOf("<>:\"/\\|?*")||name.endsWithChar('.')||name=="."||name=="..")
    {error="Enter a short preset name without path characters.";return false;}
    for(auto c:name)if(c<32){error="Preset names cannot contain control characters.";return false;}
    const auto file=directory.getChildFile(name+".sparcheadphone");
    if(file.exists()){error="That preset exists. Use a new name to retain both versions.";return false;}
    spatial::SpatialPostEqSettings checked;
    if(!spatial::deserialisePostEq(spatial::serialisePostEq(settings),checked,error))return false;
    const auto assets=directory.getChildFile("Assets").getChildFile(juce::Uuid().toString());
    if(directory.isSymbolicLink()||directory.getChildFile("Assets").isSymbolicLink()||assets.exists()||assets.createDirectory().failed())
    {error="Cannot create the headphone preset asset folder.";return false;}
    struct PendingAssets
    {
        juce::File child;
        bool published=false;
        ~PendingAssets(){if(!published)child.deleteRecursively();}
    } pending{assets};
    juce::Array<juce::var> records;int index=0;
    for(auto* path:paths(settings))
    {
        if(path->isEmpty()){++index;continue;}
        const juce::File source(*path);
        if(!source.existsAsFile()||source.getSize()<1||source.getSize()>64*1024*1024)
        {error="Preset response is missing or exceeds 64 MiB: "+source.getFileName();return false;}
        const auto target=assets.getChildFile(juce::String(index)+source.getFileExtension());
        if(!source.copyFileTo(target)||!source.hasIdenticalContentTo(target))
        {error=juce::String::fromUTF8("응답 사본을 확인할 수 없습니다. 저장 공간을 확인하세요. ")+source.getFileName();return false;}
        juce::var record(new juce::DynamicObject());
        *path=target.getRelativePathFrom(directory).replaceCharacter('\\','/');
        record.getDynamicObject()->setProperty("slot",index);
        record.getDynamicObject()->setProperty("path",*path);
        record.getDynamicObject()->setProperty("sha256",juce::SHA256(target).toHexString());
        records.add(record);++index;
    }
    juce::var document(new juce::DynamicObject());auto* object=document.getDynamicObject();
    object->setProperty("format","SPARC-headphone-preset-v1");object->setProperty("name",name);
    object->setProperty("settings",spatial::serialisePostEq(settings));object->setProperty("assets",records);
    // Publish without replacing another writer's preset with the same name.
    juce::TemporaryFile staged(file);
    const auto text=juce::JSON::toString(document,true);
    if(!staged.getFile().replaceWithText(text)||staged.getFile().getSize()!=(juce::int64)text.getNumBytesAsUTF8()
        ||staged.getFile().loadFileAsString()!=text)
    {error=juce::String::fromUTF8("프리셋을 저장하지 못했습니다. 저장 공간을 확인하세요.");return false;}
    if(!publishNew(staged.getFile(),file))
    {error="Cannot publish this preset. The name may already exist.";return false;}
    pending.published=true;
    ++revision();return true;
}
inline bool load(const juce::File& file,spatial::SpatialPostEqSettings& settings,juce::String& error)
{
    error.clear();
    if(!file.existsAsFile()||file.isSymbolicLink()||file.getSize()>2*1024*1024)
    {error="Invalid headphone preset file.";return false;}
    const auto text=file.loadFileAsString();
    if(!persistence::detail::boundedJson(text.toRawUTF8(),text.getNumBytesAsUTF8()))
    {error=juce::String::fromUTF8("프리셋 형식을 확인하세요.");return false;}
    const auto document=juce::JSON::parse(text);
    if(document.getProperty("format",{}).toString()!="SPARC-headphone-preset-v1"
       ||!spatial::deserialisePostEq(document.getProperty("settings",{}),settings,error))
    {if(error.isEmpty())error="Unsupported headphone preset.";return false;}
    const auto assetData=document.getProperty("assets",{});const auto* records=assetData.getArray();
    if(!records||records->size()>5){error="Invalid preset asset table.";return false;}
    const auto directory=file.getParentDirectory();auto slots=paths(settings);std::array<bool,5> seen{};
    for(const auto& record:*records)
    {
        const auto slot=record.getProperty("slot",{});const int at=(int)slot;
        const auto relative=record.getProperty("path",{}).toString();
        const auto parts=juce::StringArray::fromTokens(relative,"/","");
        if(!slot.isInt()||at<0||at>=5||seen[(size_t)at]||relative.isEmpty()||relative.contains("..")||relative.containsChar('\\')||!relative.startsWith("Assets/"))
        {error="Invalid preset response reference.";return false;}
        if(parts.size()!=3||parts[1].length()<16||parts[1].length()>64||!parts[1].containsOnly("0123456789abcdefABCDEF-"))
        {error="Preset response must be inside its own direct asset folder.";return false;}
        const auto asset=directory.getChildFile(relative);
        if(!asset.isAChildOf(directory.getChildFile("Assets"))||asset.isSymbolicLink()||asset.getParentDirectory().isSymbolicLink()
            ||directory.getChildFile("Assets").isSymbolicLink()||!asset.existsAsFile()||asset.getSize()>64*1024*1024
            ||*slots[(size_t)at]!=relative||juce::SHA256(asset).toHexString()!=record.getProperty("sha256",{}).toString())
        {error="Headphone preset response is missing or changed: "+asset.getFileName();return false;}
        seen[(size_t)at]=true;*slots[(size_t)at]=asset.getFullPathName();
    }
    for(size_t i=0;i<slots.size();++i)if(slots[i]->isNotEmpty()&&!seen[i]){error="Preset has an unverified response path.";return false;}
    return true;
}
}
