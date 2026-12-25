#pragma once
#include "JuceIncludes.h"
#include <cmath>

namespace xtc::project_audio_devices
{
inline juce::String setupOrDisconnected(const juce::String& xml)
{
    return xml.isNotEmpty() ? xml : juce::String(
        "<DEVICESETUP audioInputDeviceName=\"\" audioOutputDeviceName=\"\" audioDeviceInChans=\"0\" audioDeviceOutChans=\"0\"/>");
}
inline bool namesDevice(const juce::String& setup)
{
    const auto xml=juce::parseXML(setup);
    return xml!=nullptr&&(xml->getStringAttribute("audioInputDeviceName").isNotEmpty()
        ||xml->getStringAttribute("audioOutputDeviceName").isNotEmpty()||xml->getStringAttribute("audioDeviceName").isNotEmpty());
}
// Also written to the app settings by a37cfa9. A disconnect that the user asked
// for comes from JUCE and always has a driver type.
inline bool isUnrecorded(const juce::String& setup)
{
    const auto xml=juce::parseXML(setup);
    return xml!=nullptr&&!xml->hasAttribute("deviceType")&&!namesDevice(setup);
}
// a37cfa9 stored a setup without a name while it played on the unchosen default.
// Such a file recorded no primary device, so it opens on the current one.
inline juce::var withRecordedPrimary(const juce::var& stored,const juce::var& current)
{
    if(namesDevice(stored["primary"].toString()))return stored;
    auto result=stored.clone();
    result.getDynamicObject()->setProperty("primary",current["primary"]);
    return result;
}
// A project saved while a device was missing holds "unavailable" in its place.
// The restored device setup and the channel counts decide for such a file.
inline bool matchesTopology(const juce::String& stored,const juce::String& current)
{
    if(stored==current)return true;
    const auto wanted=juce::StringArray::fromTokens(stored,";",""),actual=juce::StringArray::fromTokens(current,";","");
    if(wanted.size()!=actual.size())return false;
    bool unrecorded=false;
    for(int i=0;i<wanted.size();++i)
    {
        if(wanted[i]==actual[i])continue;
        if(wanted[i].endsWith("|unavailable"))unrecorded=true;
        else if(!unrecorded||!wanted[i].startsWith("transport:")||!actual[i].startsWith("transport:"))return false;
    }
    return true;
}
// An empty saved ID means follow the current Windows default for this flow.
template <typename Endpoints>
bool hasSelectedEndpoint(const Endpoints& endpoints, const juce::String& id)
{
    for (const auto& endpoint : endpoints)
        if (id.isEmpty() ? endpoint.isDefault : endpoint.id == id)
            return true;
    return false;
}

inline bool validate(const juce::var& value, juce::String& error)
{
    const auto fail=[&](const char* why){error=why;return false;};
    if(!value.isObject() || !value["version"].isInt() || (int)value["version"]!=1
        || !value["primary"].isString() || !value["auxiliary"].isArray()
        || !value["inputMode"].isInt() || (int)value["inputMode"]<0 || (int)value["inputMode"]>3
        || !value["loopback"].isString() || !value["capture"].isString()
        || !(value["latencyMs"].isDouble()||value["latencyMs"].isInt())
        || !std::isfinite((double)value["latencyMs"]) || (double)value["latencyMs"]<5 || (double)value["latencyMs"]>40)
        return fail("Invalid Project audio-device settings.");
    const auto validXml=[](const juce::var& text){
        if(!text.isString() || text.toString().length()>65536)return false;
        auto xml=juce::parseXML(text.toString());return xml&&xml->hasTagName("DEVICESETUP");};
    if(!validXml(value["primary"]))return fail("Invalid Project primary device setup.");
    const auto* aux=value["auxiliary"].getArray();
    if(aux->size()>16)return fail("Too many Project auxiliary devices.");
    for(const auto& entry:*aux)
        if(!(entry.isString() && entry.toString().isEmpty()) && !validXml(entry))
            return fail("Invalid Project auxiliary device setup.");
    error.clear();return true;
}
inline juce::String fingerprint(const juce::var& value)
{return juce::JSON::toString(value,true);}
}
