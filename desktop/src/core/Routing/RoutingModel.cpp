#include "RoutingModel.h"

namespace xtc
{
bool validOutputResponseCalibration(const OutputResponseCalibration& response) noexcept
{
    const auto in=[](double value,double lo,double hi){return std::isfinite(value)&&value>=lo&&value<=hi;};
    if(!in(response.gainDb,-120,24)||response.peqBands.size()>maximumPeqBandCount)return false;
    for(const auto& band:response.peqBands)
        if((int)band.type<(int)PeqBandType::bell||(int)band.type>(int)PeqBandType::lowPass
            ||!in(band.frequencyHz,10,40000)||!in(band.gainDb,-120,24)||!in(band.q,.1,100))return false;
    return (response.convolution.mode==InputConvolutionMode::off || response.convolution.mode==InputConvolutionMode::customFile)
        && response.convolution.sourceChannelIndex>=-1
        && (response.convolution.mode==InputConvolutionMode::off || response.convolution.filePath.isNotEmpty());
}

juce::var serialiseOutputResponseCalibration(const OutputResponseCalibration& response)
{
    auto* object=new juce::DynamicObject; object->setProperty("version",1);
    object->setProperty("enabled",response.enabled); object->setProperty("gainDb",response.gainDb);
    juce::Array<juce::var> bands;
    for(const auto& band:response.peqBands)
    {
        auto* entry=new juce::DynamicObject;entry->setProperty("enabled",band.enabled);entry->setProperty("type",(int)band.type);
        entry->setProperty("frequencyHz",band.frequencyHz);entry->setProperty("gainDb",band.gainDb);entry->setProperty("q",band.q);bands.add(entry);
    }
    object->setProperty("peqBands",bands);object->setProperty("convMode",(int)response.convolution.mode);
    object->setProperty("convFilePath",response.convolution.filePath);object->setProperty("convSourceChannel",response.convolution.sourceChannelIndex);
    return object;
}

bool deserialiseOutputResponseCalibration(const juce::var& value,OutputResponseCalibration& result)
{
    const auto numeric=[](const juce::var& n){return (n.isInt()||n.isInt64()||n.isDouble())&&std::isfinite((double)n);};
    const auto* object=value.getDynamicObject();const auto* bands=value["peqBands"].getArray();
    if(!object||object->getProperties().size()!=7||!value["version"].isInt()||(int)value["version"]!=1
        ||!value["enabled"].isBool()||!numeric(value["gainDb"])||!bands||bands->size()>(int)maximumPeqBandCount
        ||!value["convMode"].isInt()||!value["convFilePath"].isString()||!value["convSourceChannel"].isInt())return false;
    OutputResponseCalibration response;response.enabled=(bool)value["enabled"];response.gainDb=(double)value["gainDb"];response.peqBands.clear();
    for(const auto& entry:*bands)
    {
        const auto* band=entry.getDynamicObject();
        if(!band||band->getProperties().size()!=5||!entry["enabled"].isBool()||!entry["type"].isInt()
            ||!numeric(entry["frequencyHz"])||!numeric(entry["gainDb"])||!numeric(entry["q"]))return false;
        response.peqBands.push_back({(bool)entry["enabled"],(PeqBandType)(int)entry["type"],(double)entry["frequencyHz"],(double)entry["gainDb"],(double)entry["q"]});
    }
    response.convolution.mode=(InputConvolutionMode)(int)value["convMode"];response.convolution.filePath=value["convFilePath"].toString();
    response.convolution.sourceChannelIndex=(int)value["convSourceChannel"];
    if(!validOutputResponseCalibration(response))return false;result=std::move(response);return true;
}

bool validInputToneConfig (const InputToneConfig& tone) noexcept
{
    const auto in = [] (double value, double lo, double hi)
    { return std::isfinite (value) && value >= lo && value <= hi; };
    if (! in (tone.gainDb, -120.0, 24.0) || tone.peqBands.size() > maximumPeqBandCount)
        return false;
    for (const auto& band : tone.peqBands)
        if ((int) band.type < (int) PeqBandType::bell || (int) band.type > (int) PeqBandType::lowPass
            || ! in (band.frequencyHz, 10.0, 40000.0) || ! in (band.gainDb, -120.0, 24.0)
            || ! in (band.q, 0.1, 100.0))
            return false;
    return true;
}

bool validSceneEndpoint(const OutputChannelConfig::SceneEndpoint& e) noexcept
{
    const auto in=[](double v,double lo,double hi){return std::isfinite(v)&&v>=lo&&v<=hi;};
    return e.id.length()<=128&&in(e.azimuth,-180,180)&&in(e.elevation,-90,90)&&in(e.distance,.05,1000)
        &&in(e.lowHz,5,10000)&&in(e.highHz,20,24000)&&e.lowHz<e.highHz
        &&in(e.bassWeight,0,4)&&in(e.direct,0,4)&&in(e.early,0,4)&&in(e.late,0,4)&&in(e.lfe,0,4);
}
juce::var serialiseSceneEndpoint(const OutputChannelConfig::SceneEndpoint& e)
{
    auto* o=new juce::DynamicObject;o->setProperty("version",1);o->setProperty("id",e.id);
    o->setProperty("positioned",e.positioned);o->setProperty("azimuth",e.azimuth);o->setProperty("elevation",e.elevation);o->setProperty("distance",e.distance);
    o->setProperty("lowHz",e.lowHz);o->setProperty("highHz",e.highHz);o->setProperty("redirectBass",e.redirectBass);o->setProperty("bassSupport",e.bassSupport);
    o->setProperty("bassWeight",e.bassWeight);o->setProperty("direct",e.direct);o->setProperty("early",e.early);o->setProperty("late",e.late);o->setProperty("lfe",e.lfe);return o;
}
bool deserialiseSceneEndpoint(const juce::var& v,OutputChannelConfig::SceneEndpoint& result)
{
    if(!v.isObject()||!v["version"].isInt()||(int)v["version"]!=1||!v["id"].isString())return false;
    for(const char* k:{"positioned","redirectBass","bassSupport"})if(!v[k].isBool())return false;
    for(const char* k:{"azimuth","elevation","distance","lowHz","highHz","bassWeight","direct","early","late","lfe"})
        if((!v[k].isDouble()&&!v[k].isInt())||!std::isfinite((double)v[k]))return false;
    OutputChannelConfig::SceneEndpoint e;e.id=v["id"].toString();e.positioned=(bool)v["positioned"];
    e.azimuth=(double)v["azimuth"];e.elevation=(double)v["elevation"];e.distance=(double)v["distance"];
    e.lowHz=(double)v["lowHz"];e.highHz=(double)v["highHz"];e.redirectBass=(bool)v["redirectBass"];e.bassSupport=(bool)v["bassSupport"];
    e.bassWeight=(double)v["bassWeight"];e.direct=(double)v["direct"];e.early=(double)v["early"];e.late=(double)v["late"];e.lfe=(double)v["lfe"];
    if(!validSceneEndpoint(e)||v.getDynamicObject()->getProperties().size()!=15)return false;
    result=std::move(e);return true;
}
std::vector<PeqBandConfig> makeDefaultPeqBands (size_t count)
{
    std::vector<PeqBandConfig> bands;
    bands.resize (juce::jmin (count, maximumPeqBandCount));
    return bands;
}

void sanitisePeqBandList (std::vector<PeqBandConfig>& bands)
{
    if (bands.size() > maximumPeqBandCount)
        bands.resize (maximumPeqBandCount);
}

juce::String toDisplayString (ChannelLayer layer)
{
    switch (layer)
    {
        case ChannelLayer::inputSource:    return "Input Source";
        case ChannelLayer::hardwareOutput: return "Hardware Output";
    }

    return {};
}

juce::String toDisplayString (OutputSourceSelect source)
{
    switch (source)
    {
        case OutputSourceSelect::off:            return "Off";
        case OutputSourceSelect::programBusLeft: return "Input L";
        case OutputSourceSelect::programBusRight:return "Input R";
        case OutputSourceSelect::both:           return "L + R";
    }

    const auto channel = inputChannelForOutputSource (source);
    if (channel >= 0) return "Input " + juce::String (channel + 1);
    juce::StringArray inputs;
    for (int index = 0; index < maximumProcessorInputChannels; ++index)
        if (outputSourceIncludesProgramBus (source, index)) inputs.add (juce::String (index + 1));
    return inputs.isEmpty() ? juce::String() : "Inputs " + inputs.joinIntoString (" + ");
}

OutputSourceSelect outputSourceForInputChannel (int channel) noexcept
{
    if (channel < 0 || channel >= maximumProcessorInputChannels) return OutputSourceSelect::off;
    return (OutputSourceSelect) (channel < 2 ? channel + 1 : channel + 2);
}
int inputChannelForOutputSource (OutputSourceSelect source) noexcept
{
    const auto value = (int) source;
    if (value == 1 || value == 2) return value - 1;
    return value >= 4 && value < maximumProcessorInputChannels + 2 ? value - 2 : -1;
}
bool isValidOutputSource (OutputSourceSelect source) noexcept
{
    const auto value = (unsigned int) source;
    return source == OutputSourceSelect::off || source == OutputSourceSelect::both
        || inputChannelForOutputSource (source) >= 0
        || ((value & 0xffff0000u) == (unsigned int) OutputSourceSelect::inputSetFlag
            && (value & 0xffffu) != 0);
}

unsigned int outputSourceInputMask (OutputSourceSelect source) noexcept
{
    if (! isValidOutputSource (source)) return 0;
    if (source == OutputSourceSelect::both) return 3;
    const auto index = inputChannelForOutputSource (source);
    if (index >= 0) return 1u << index;
    return (unsigned int) source & 0xffffu;
}

juce::String toDisplayString (OutputRole role)
{
    switch (role)
    {
        case OutputRole::speaker:   return "Speaker";
        case OutputRole::lfe:       return "LFE";
        case OutputRole::tr:        return "TR";
        case OutputRole::headphone: return "Headphone";
        case OutputRole::none:      return "None";
        case OutputRole::custom:    return "Custom";
    }

    return "Speaker";
}

juce::String toPersistentString (OutputRole role)
{
    return role == OutputRole::none ? juce::String("none") : toDisplayString (role).toLowerCase();
}

std::optional<OutputRole> outputRoleFromPersistentString (const juce::String& text)
{
    const auto normalised = text.trim().toLowerCase();
    if (normalised == "none") return OutputRole::none;
    if (normalised == "custom") return OutputRole::custom;
    if (normalised == "speaker")   return OutputRole::speaker;
    if (normalised == "lfe")       return OutputRole::lfe;
    if (normalised == "tr")        return OutputRole::tr;
    if (normalised == "headphone") return OutputRole::headphone;
    return std::nullopt;
}

bool isTrOutput (OutputRole role) noexcept
{
    return role == OutputRole::tr;
}

bool outputSourceIncludesProgramBus (OutputSourceSelect source, int busIndex) noexcept
{
    return juce::isPositiveAndBelow (busIndex, maximumProcessorInputChannels)
        && (outputSourceInputMask (source) & (1u << busIndex)) != 0;
}

OutputSourceSelect setOutputSourceProgramBusAssignment (OutputSourceSelect source,
                                                        int busIndex,
                                                        bool shouldFeedOutput) noexcept
{
    if (! juce::isPositiveAndBelow (busIndex, maximumProcessorInputChannels)) return source;
    const auto bit = 1u << busIndex;
    const auto existing = outputSourceInputMask (source);
    const auto mask = shouldFeedOutput ? existing | bit : existing & ~bit;
    if (mask <= 3) return (OutputSourceSelect) mask;
    for (int channel = 2; channel < maximumProcessorInputChannels; ++channel)
        if (mask == (1u << channel)) return outputSourceForInputChannel (channel);
    return (OutputSourceSelect) ((unsigned int) OutputSourceSelect::inputSetFlag | mask);
}

juce::String toDisplayString (InputConvolutionMode mode)
{
    switch (mode)
    {
        case InputConvolutionMode::off:        return "Off";
        case InputConvolutionMode::customFile: return "Custom 1x2";
        case InputConvolutionMode::matrixFile: return "n x 2 Matrix";
    }

    return {};
}

InputConvolutionMode sanitiseInputConvolutionMode (int rawValue) noexcept
{
    switch (rawValue)
    {
        case (int) InputConvolutionMode::customFile: return InputConvolutionMode::customFile;
        case (int) InputConvolutionMode::matrixFile: return InputConvolutionMode::matrixFile;
        default:                                     return InputConvolutionMode::off;
    }
}



juce::String toDisplayString (PeqBandType type)
{
    switch (type)
    {
        case PeqBandType::bell:      return "Bell";
        case PeqBandType::lowShelf:  return "Low Shelf";
        case PeqBandType::highShelf: return "High Shelf";
        case PeqBandType::notch:     return "Notch";
        case PeqBandType::highPass:  return "High Pass";
        case PeqBandType::lowPass:   return "Low Pass";
    }

    return {};
}


}
