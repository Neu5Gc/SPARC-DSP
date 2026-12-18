#pragma once
#include "JuceIncludes.h"
#include <cmath>

namespace xtc::project_audio_devices
{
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
    for(const auto& entry:*aux)if(!validXml(entry))return fail("Invalid Project auxiliary device setup.");
    error.clear();return true;
}
inline juce::String fingerprint(const juce::var& value)
{return juce::JSON::toString(value,true);}
}
