#include "RoutingStateSerializer.h"

#include "Routing/TrOutputProcessing.h"

#include <limits>

namespace xtc::persistence
{
juce::String serialiseRoutingState (const RoutingState& state)
{
    auto root = std::make_unique<juce::DynamicObject>();

    const auto serialisePeqBands = [] (const std::vector<PeqBandConfig>& bands)
    {
        juce::Array<juce::var> result;
        for (const auto& band : bands)
        {
            auto object = std::make_unique<juce::DynamicObject>();
            object->setProperty ("enabled", band.enabled);
            object->setProperty ("type", (int) band.type);
            object->setProperty ("frequencyHz", band.frequencyHz);
            object->setProperty ("gainDb", band.gainDb);
            object->setProperty ("q", band.q);
            result.add (juce::var (object.release()));
        }
        return juce::var (result);
    };

    const auto serialiseTrSlope = [] (const TrSlopeShapingConfig& rawConfig)
    {
        const auto config = sanitiseTrSlopeShapingConfig (rawConfig);
        auto object = std::make_unique<juce::DynamicObject>();
        object->setProperty ("slopeCapSchemaVersion", 1);
        object->setProperty ("enabled", config.enabled);
        object->setProperty ("pivotFrequencyHz", config.pivotFrequencyHz);
        object->setProperty ("slopeDbPerOct", config.slopeDbPerOct);
        object->setProperty ("maxBoostDb", config.maxBoostDb);
        object->setProperty ("minCutDb", config.minCutDb);
        return juce::var (object.release());
    };

    const auto serialiseTrCompressor = [](const TrCompressorConfig& raw)
    {
        const auto c=sanitiseTrCompressorConfig(raw);auto* o=new juce::DynamicObject;
        o->setProperty("enabled",c.enabled);o->setProperty("thresholdDb",c.thresholdDb);o->setProperty("ratio",c.ratio);
        o->setProperty("kneeDb",c.kneeDb);o->setProperty("makeupDb",c.makeupDb);o->setProperty("attackMs",c.attackMs);o->setProperty("releaseMs",c.releaseMs);
        return juce::var(o);
    };

    const auto serialiseDsp = [&serialisePeqBands, &serialiseTrSlope, &serialiseTrCompressor] (const ChannelDspConfig& dsp)
    {
        auto object = std::make_unique<juce::DynamicObject>();
        object->setProperty ("gainDb", dsp.gainDb);
        object->setProperty ("delayMs", dsp.delayMs);
        object->setProperty ("peqBands", serialisePeqBands (dsp.peqBands));
        object->setProperty ("trSlope", serialiseTrSlope (dsp.trSlope));
        object->setProperty ("trCompressor", serialiseTrCompressor (dsp.trCompressor));
        object->setProperty("trDeviceGainDb",dsp.trDeviceGainDb);
        return juce::var (object.release());
    };

    juce::Array<juce::var> inputArray;
    root->setProperty ("inputPreampDb", state.inputPreampDb);
    // Omit identity for canonical compatibility with existing Projects.
    if(state.atmosGainDb!=0.0)root->setProperty("atmosGainDb",state.atmosGainDb);
    // Only the exact default is absent: disabled edited tone remains portable.
    if (state.inputTone != InputToneConfig {})
    {
        auto tone = std::make_unique<juce::DynamicObject>();
        tone->setProperty ("enabled", state.inputTone.enabled);
        tone->setProperty ("gainDb", state.inputTone.gainDb);
        tone->setProperty ("peqBands", serialisePeqBands (state.inputTone.peqBands));
        root->setProperty ("inputTone", juce::var (tone.release()));
    }
    for (const auto& channel : state.inputChannels)
    {
        auto object = std::make_unique<juce::DynamicObject>();
        object->setProperty ("dsp", serialiseDsp (channel.dsp));
        object->setProperty ("convMode", (int) channel.convolution.mode);
        object->setProperty ("convFilePath", channel.convolution.filePath);
        object->setProperty ("convSourceChannel", channel.convolution.sourceChannelIndex);
        inputArray.add (juce::var (object.release()));
    }
    root->setProperty ("inputs", juce::var (inputArray));

    juce::Array<juce::var> outputArray;
    for (const auto& channel : state.outputChannels)
    {
        auto object = std::make_unique<juce::DynamicObject>();
        object->setProperty ("source", (int) channel.source);
        object->setProperty ("outputRole", toPersistentString (channel.role));
        object->setProperty ("speakerPosition", channel.speakerPosition);
        object->setProperty ("sceneEndpoint", serialiseSceneEndpoint(channel.endpoint));
        if(channel.speakerCalibration!=OutputResponseCalibration{})
            object->setProperty ("speakerCalibration", serialiseOutputResponseCalibration(channel.speakerCalibration));
        if(channel.trCalibration!=OutputResponseCalibration{})
            object->setProperty ("trCalibration", serialiseOutputResponseCalibration(channel.trCalibration));
        // Keep the legacy mirror so older builds retain TR routing semantics.
        object->setProperty ("trOutputEnabled", isTrOutput (channel.role));
        object->setProperty ("dsp", serialiseDsp (channel.dsp));
        object->setProperty ("convMode", (int) channel.convolution.mode);
        object->setProperty ("convFilePath", channel.convolution.filePath);
        object->setProperty ("convSourceChannel", channel.convolution.sourceChannelIndex);
        outputArray.add (juce::var (object.release()));
    }
    root->setProperty ("outputs", juce::var (outputArray));

    juce::Array<juce::var> linkArray;
    for (const auto& group : state.linkGroups)
    {
        auto object = std::make_unique<juce::DynamicObject>();
        object->setProperty ("layer", (int) group.layer);
        object->setProperty ("hostChannel", group.hostChannel);
        object->setProperty ("colourId", group.colourId);
        juce::Array<juce::var> members;
        for (const auto member : group.memberChannels)
            members.add (member);
        object->setProperty ("members", juce::var (members));
        linkArray.add (juce::var (object.release()));
    }
    root->setProperty ("links", juce::var (linkArray));

    return juce::JSON::toString (juce::var (root.release()));
}

RoutingState deserialiseRoutingState (const juce::String& json)
{
    RoutingState state;

    if (json.isEmpty())
        return state;

    const auto parsed = juce::JSON::parse (json);
    auto* root = parsed.getDynamicObject();
    if (root == nullptr)
        return state;

    state.inputPreampDb = root->hasProperty ("inputPreampDb") ? (double) root->getProperty ("inputPreampDb")
                                                               : state.inputPreampDb;
    if(root->hasProperty("atmosGainDb"))state.atmosGainDb=(double)root->getProperty("atmosGainDb");

    if (root->hasProperty ("inputTone"))
    {
        // This new field has no permissive legacy forms. Keep malformed input
        // detectably invalid so Project and runtime admission can reject it.
        state.inputTone.gainDb = std::numeric_limits<double>::quiet_NaN();
        const auto parseTone = [] (const juce::var& value, InputToneConfig& result)
        {
            const auto numeric = [] (const juce::var& number)
            { return (number.isInt() || number.isInt64() || number.isDouble()) && std::isfinite ((double) number); };
            const auto* object = value.getDynamicObject();
            const auto* bands = value["peqBands"].getArray();
            if (! object || object->getProperties().size() != 3 || ! value["enabled"].isBool()
                || ! numeric (value["gainDb"]) || ! bands || bands->size() > (int) maximumPeqBandCount)
                return false;
            InputToneConfig tone;
            tone.enabled = (bool) value["enabled"];
            tone.gainDb = (double) value["gainDb"];
            tone.peqBands.clear();
            tone.peqBands.reserve ((size_t) bands->size());
            for (const auto& entry : *bands)
            {
                const auto* bandObject = entry.getDynamicObject();
                if (! bandObject || bandObject->getProperties().size() != 5 || ! entry["enabled"].isBool()
                    || ! entry["type"].isInt() || ! numeric (entry["frequencyHz"])
                    || ! numeric (entry["gainDb"]) || ! numeric (entry["q"]))
                    return false;
                PeqBandConfig band;
                band.enabled = (bool) entry["enabled"];
                band.type = (PeqBandType) (int) entry["type"];
                band.frequencyHz = (double) entry["frequencyHz"];
                band.gainDb = (double) entry["gainDb"];
                band.q = (double) entry["q"];
                tone.peqBands.push_back (band);
            }
            if (! validInputToneConfig (tone)) return false;
            result = std::move (tone);
            return true;
        };
        parseTone (root->getProperty ("inputTone"), state.inputTone);
    }

    const auto appendLegacyFilterBand = [] (std::vector<PeqBandConfig>& bands,
                                            PeqBandType type,
                                            double frequencyHz,
                                            double q)
    {
        PeqBandConfig band;
        band.enabled = true;
        band.type = type;
        band.frequencyHz = frequencyHz;
        band.q = q;
        band.gainDb = 0.0;
        bands.push_back (band);
    };

    const auto parsePeqBands = [] (const juce::var& value, std::vector<PeqBandConfig>& bands)
    {
        if (const auto* array = value.getArray())
        {
            bands.clear();
            bands.reserve ((size_t) array->size());

            for (int index = 0; index < array->size(); ++index)
            {
                if (auto* object = array->getReference (index).getDynamicObject())
                {
                    PeqBandConfig band;
                    band.enabled = object->getProperty ("enabled");
                    band.type = (PeqBandType) (int) object->getProperty ("type");
                    band.frequencyHz = object->hasProperty ("frequencyHz") ? (double) object->getProperty ("frequencyHz") : band.frequencyHz;
                    band.gainDb = object->hasProperty ("gainDb") ? (double) object->getProperty ("gainDb") : band.gainDb;
                    band.q = object->hasProperty ("q") ? (double) object->getProperty ("q") : band.q;
                    bands.push_back (band);
                }
            }
        }
    };

    const auto parseTrSlope = [] (const juce::var& value, TrSlopeShapingConfig& config)
    {
        if (auto* object = value.getDynamicObject())
        {
            const auto hasCurrentCapSchema = object->hasProperty ("slopeCapSchemaVersion");
            config.enabled = object->hasProperty ("enabled") ? (bool) object->getProperty ("enabled") : config.enabled;
            config.pivotFrequencyHz = object->hasProperty ("pivotFrequencyHz") ? (double) object->getProperty ("pivotFrequencyHz") : config.pivotFrequencyHz;
            config.slopeDbPerOct = object->hasProperty ("slopeDbPerOct") ? (double) object->getProperty ("slopeDbPerOct") : config.slopeDbPerOct;
            config.maxBoostDb = object->hasProperty ("maxBoostDb") ? (double) object->getProperty ("maxBoostDb") : config.maxBoostDb;
            config.minCutDb = object->hasProperty ("minCutDb") ? (double) object->getProperty ("minCutDb") : config.minCutDb;
            if (! hasCurrentCapSchema)
            {
                config.maxBoostDb = 12.0;
                config.minCutDb = -120.0;
            }
            config = sanitiseTrSlopeShapingConfig (config);
        }
    };

    const auto parseTrCompressor = [](const juce::var& value,TrCompressorConfig& c)
    {
        if(auto* o=value.getDynamicObject())
        {
            c.enabled=(bool)o->getProperty("enabled");
            if(o->hasProperty("thresholdDb"))c.thresholdDb=(double)o->getProperty("thresholdDb");
            if(o->hasProperty("ratio"))c.ratio=(double)o->getProperty("ratio");
            if(o->hasProperty("kneeDb"))c.kneeDb=(double)o->getProperty("kneeDb");
            if(o->hasProperty("makeupDb"))c.makeupDb=(double)o->getProperty("makeupDb");
            if(o->hasProperty("attackMs"))c.attackMs=(double)o->getProperty("attackMs");
            if(o->hasProperty("releaseMs"))c.releaseMs=(double)o->getProperty("releaseMs");
            c=sanitiseTrCompressorConfig(c);
        }
    };

    const auto parseDsp = [&appendLegacyFilterBand, &parsePeqBands, &parseTrSlope, &parseTrCompressor] (const juce::var& value, ChannelDspConfig& dsp)
    {
        if (auto* object = value.getDynamicObject())
        {
            dsp.gainDb = object->hasProperty ("gainDb") ? (double) object->getProperty ("gainDb") : dsp.gainDb;
            dsp.delayMs = object->hasProperty ("delayMs") ? (double) object->getProperty ("delayMs") : dsp.delayMs;
            parsePeqBands (object->getProperty ("peqBands"), dsp.peqBands);
            sanitisePeqBandList (dsp.peqBands);
            parseTrSlope (object->getProperty ("trSlope"), dsp.trSlope);
            parseTrCompressor (object->getProperty ("trCompressor"), dsp.trCompressor);
            dsp.trDeviceGainDb=object->hasProperty("trDeviceGainDb")?(double)object->getProperty("trDeviceGainDb"):0;

            if ((bool) object->getProperty ("hpEnabled"))
            {
                const auto frequencyHz = object->hasProperty ("hpFrequencyHz") ? (double) object->getProperty ("hpFrequencyHz") : 20.0;
                const auto q = object->hasProperty ("hpQ") ? (double) object->getProperty ("hpQ") : 0.70710678;
                appendLegacyFilterBand (dsp.peqBands, PeqBandType::highPass, frequencyHz, q);
            }

            if ((bool) object->getProperty ("lpEnabled"))
            {
                const auto frequencyHz = object->hasProperty ("lpFrequencyHz") ? (double) object->getProperty ("lpFrequencyHz") : 20000.0;
                const auto q = object->hasProperty ("lpQ") ? (double) object->getProperty ("lpQ") : 0.70710678;
                appendLegacyFilterBand (dsp.peqBands, PeqBandType::lowPass, frequencyHz, q);
            }

            sanitisePeqBandList (dsp.peqBands);
        }
    };


    if (const auto* inputs = root->getProperty ("inputs").getArray())
    {
        state.inputChannels.resize ((size_t) inputs->size());
        for (int index = 0; index < inputs->size(); ++index)
        {
            if (auto* object = inputs->getReference (index).getDynamicObject())
            {
                auto& channel = state.inputChannels[(size_t) index];
                parseDsp (object->getProperty ("dsp"), channel.dsp);
                channel.convolution.mode = object->hasProperty ("convMode")
                                               ? sanitiseInputConvolutionMode ((int) object->getProperty ("convMode"))
                                               : channel.convolution.mode;
                channel.convolution.filePath = object->getProperty ("convFilePath").toString();
                channel.convolution.sourceChannelIndex = object->hasProperty ("convSourceChannel")
                    ? juce::jmax (-1, (int) object->getProperty ("convSourceChannel")) : -1;
            }
        }
    }

    if (const auto* outputs = root->getProperty ("outputs").getArray())
    {
        state.outputChannels.resize ((size_t) outputs->size());
        for (int index = 0; index < outputs->size(); ++index)
        {
            if (auto* object = outputs->getReference (index).getDynamicObject())
            {
                auto& channel = state.outputChannels[(size_t) index];
                channel.source = (OutputSourceSelect) (int) object->getProperty ("source");
                channel.speakerPosition = object->getProperty ("speakerPosition").toString();
                if(object->hasProperty("sceneEndpoint")&&!deserialiseSceneEndpoint(object->getProperty("sceneEndpoint"),channel.endpoint))return {};
                if(object->hasProperty("speakerCalibration")&&!deserialiseOutputResponseCalibration(object->getProperty("speakerCalibration"),channel.speakerCalibration))return {};
                if(object->hasProperty("trCalibration")&&!deserialiseOutputResponseCalibration(object->getProperty("trCalibration"),channel.trCalibration))return {};
                auto roleLoaded = false;
                if (object->hasProperty ("outputRole"))
                {
                    if (const auto role = outputRoleFromPersistentString (
                            object->getProperty ("outputRole").toString()))
                    {
                        channel.role = *role;
                        roleLoaded = true;
                    }
                }
                if (! roleLoaded
                    && object->hasProperty ("trOutputEnabled")
                    && (bool) object->getProperty ("trOutputEnabled"))
                {
                    channel.role = OutputRole::tr;
                }
                parseDsp (object->getProperty ("dsp"), channel.dsp);
                channel.convolution.mode = object->hasProperty ("convMode")
                                               ? sanitiseInputConvolutionMode ((int) object->getProperty ("convMode"))
                                               : channel.convolution.mode;
                channel.convolution.filePath = object->getProperty ("convFilePath").toString();
                channel.convolution.sourceChannelIndex = object->hasProperty ("convSourceChannel")
                    ? juce::jmax (-1, (int) object->getProperty ("convSourceChannel")) : -1;
            }
        }
    }

    if (const auto* links = root->getProperty ("links").getArray())
    {
        for (const auto& entry : *links)
        {
            if (auto* object = entry.getDynamicObject())
            {
                LinkGroup group;
                group.layer = (ChannelLayer) (int) object->getProperty ("layer");
                if (group.layer != ChannelLayer::inputSource && group.layer != ChannelLayer::hardwareOutput)
                    continue;
                group.hostChannel = (int) object->getProperty ("hostChannel");
                group.colourId = (int) object->getProperty ("colourId");
                if (const auto* members = object->getProperty ("members").getArray())
                {
                    for (const auto& member : *members)
                        group.memberChannels.push_back ((int) member);
                }
                state.linkGroups.push_back (std::move (group));
            }
        }
    }

    return state;
}
} // namespace xtc::persistence
