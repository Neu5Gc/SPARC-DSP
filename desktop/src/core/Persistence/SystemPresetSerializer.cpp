#include "SystemPresetSerializer.h"
#include "BoundedJson.h"
#include "RoutingStateSerializer.h"
#include "SparcProjectSerializer.h"
#include "GeneratorSettingsSerializer.h"
#include "PlaybackOutputStateSerializer.h"

#include <juce_cryptography/juce_cryptography.h>
#include <algorithm>
#include <cmath>
#include <map>
#include <set>
#include <type_traits>

#include "ProjectFilePublication.h"

namespace xtc::persistence
{
namespace
{
constexpr juce::int64 maxEntryBytes = 512ll * 1024 * 1024;
constexpr juce::int64 maxTotalBytes = 768ll * 1024 * 1024;
constexpr int maxEntries = 512;
constexpr int maxSamples = 8 * 1024 * 1024;
constexpr int maxArtifacts = 128;
constexpr int maxJsonBytes = 4 * 1024 * 1024;
using Assets = std::map<juce::String, juce::MemoryBlock>;

struct DirectoryGuard
{
    juce::File directory;
    bool keep = false;
    ~DirectoryGuard() { if (!keep && directory.exists()) directory.deleteRecursively(); }
};

bool fail (juce::String& error, const juce::String& message)
{
    error = message;
    return false;
}
juce::var object() { return juce::var (new juce::DynamicObject()); }
void set (juce::var& value, const char* key, const juce::var& data)
{
    value.getDynamicObject()->setProperty (key, data);
}
juce::var get (const juce::var& value, const char* key)
{
    return value.getProperty (key, {});
}
bool validJson (const juce::var& value, int depth = 0)
{
    if (depth > 32) return false;
    if (value.isDouble()) return std::isfinite ((double) value);
    if (auto* a = value.getArray())
    {
        if (a->size() > 65536) return false;
        for (auto& v : *a) if (!validJson (v, depth + 1)) return false;
        return true;
    }
    if (auto* o = value.getDynamicObject())
    {
        for (auto& p : o->getProperties()) if (!validJson (p.value, depth + 1)) return false;
        return true;
    }
    return value.isVoid() || value.isBool() || value.isInt() || value.isInt64() || value.isString();
}
bool number (const juce::var& v, double& n)
{
    if (!v.isDouble() && !v.isInt() && !v.isInt64()) return false;
    n = (double) v;
    return std::isfinite (n);
}
bool integer (const juce::var& v, int& n, int low, int high)
{
    double d{};
    if (!number (v, d) || d < low || d > high || std::floor (d) != d) return false;
    n = (int) d;
    return true;
}
juce::MemoryBlock jsonBytes (const juce::var& value)
{
    auto text = juce::JSON::toString (value, true);
    return { text.toRawUTF8(), text.getNumBytesAsUTF8() };
}
juce::var parse (const juce::MemoryBlock& bytes)
{
    if (bytes.getSize() > maxJsonBytes || !detail::boundedJson (static_cast<const char*> (bytes.getData()), bytes.getSize())) return {};
    return juce::JSON::parse (juce::String::fromUTF8 ((const char*) bytes.getData(), (int) bytes.getSize()));
}
bool safeName (const juce::String& name)
{
    // All writers use flat generated names. Reject alternate paths, case
    // aliases and directory records before creating any filesystem entries.
    if (name.isEmpty() || name.length() > 96 || name != name.toLowerCase()) return false;
    for (auto c : name)
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '-')) return false;
    return !name.startsWithChar ('.') && !name.contains ("..");
}
bool budget (const Assets& assets)
{
    if (assets.size() > maxEntries) return false;
    juce::int64 total = 0;
    for (auto& [name, data] : assets)
    {
        const auto size = (juce::int64) data.getSize();
        if (!safeName (name) || size > maxEntryBytes || total > maxTotalBytes - size) return false;
        total += size;
    }
    return true;
}

template <typename T> bool writeVector (juce::MemoryOutputStream& out, const std::vector<T>& values)
{
    if (values.size() > maxSamples) return false;
    out.writeInt ((int) values.size());
    for (const auto value : values)
    {
        if (!std::isfinite (value)) return false;
        if constexpr (std::is_same_v<T, float>) out.writeFloat (value);
        else out.writeDouble (value);
    }
    return true;
}
template <typename T> bool readVector (juce::MemoryInputStream& in, std::vector<T>& values)
{
    if (in.getNumBytesRemaining() < 4) return false;
    const auto count = in.readInt();
    if (count < 0 || count > maxSamples || (juce::int64) count * (juce::int64) sizeof(T) > in.getNumBytesRemaining()) return false;
    values.resize ((size_t) count);
    for (auto& value : values)
    {
        if constexpr (std::is_same_v<T, float>) value = in.readFloat();
        else value = in.readDouble();
        if (!std::isfinite (value)) return false;
    }
    return true;
}

// Historical snapshots may contain arbitrary older settings without a presets
// key. Once a generator is present, validate it before publishing any archive.
bool validSavedGeneratorSelections (const juce::var& settings)
{
    const auto* object = settings.getDynamicObject();
    if (object == nullptr) return false;
    if (!object->hasProperty ("presets")) return true;
    const auto presets = object->getProperty ("presets");
    const auto* array = presets.getArray();
    if (array == nullptr) return false;
    for (const auto& preset : *array)
    {
        const auto* item = preset.getDynamicObject();
        if (item == nullptr) return false;
        generation::Settings generator;
        if (item->hasProperty ("generator")
            && !deserialiseGeneratorSettings (item->getProperty ("generator"), generator)) return false;
    }
    return true;
}

bool validGeneratorDiagnostics (const juce::String& text)
{
    if (text.isEmpty()) return true;
    if (text.getNumBytesAsUTF8() > 256u * 1024u
        || !detail::boundedJson (text.toRawUTF8(), text.getNumBytesAsUTF8())) return false;
    const auto value = juce::JSON::parse (text);
    return value.isObject() && validJson (value);
}

bool validGeneratorMetadata (const DesignedFilterSet& f)
{
    if (!generation::valid (f.generatorSettings) || (int) f.effectiveGenerator < 0
        || (int) f.effectiveGenerator > 5 || !validGeneratorDiagnostics (f.generatorDiagnosticsJson)
        || (!f.generatorRegularizationPerBin.empty()
            && f.generatorRegularizationPerBin.size() != f.frequenciesHz.size())) return false;
    for (const auto value : f.generatorRegularizationPerBin)
        if (!std::isfinite (value) || value < 0.0) return false;
    return true;
}

bool encodeFilter (const DesignedFilterSet& f, juce::var& metadata, juce::MemoryBlock& bytes)
{
    if (!f.isValid() || !validGeneratorMetadata (f) || f.filterLength > maxSamples || f.sampleRate > 768000.0
        || f.designDelaySamples < 0 || f.matrixLatencySamples < 0
        || f.matrixFilterLength < 0 || f.fftSize < 0
        || !std::isfinite (f.publicStaticPhysicalPlantScale) || f.publicStaticPhysicalPlantScale <= 0.0
        || f.publicStaticGammaScanFrequenciesHz.size() != f.publicStaticGammaScanPerfectNorms.size()
        || (int) f.staticVariant < 0 || (int) f.staticVariant > 1) return false;
    metadata = object();
    set (metadata, "staticVariant", (int) f.staticVariant);
    set (metadata, "generatorSettings", serialiseGeneratorSettings (f.generatorSettings));
    set (metadata, "effectiveGenerator", (int) f.effectiveGenerator);
    set (metadata, "generatorDiagnosticsJson", f.generatorDiagnosticsJson);
#define SAVE_FIELD(name) set (metadata, #name, f.name)
    SAVE_FIELD(sampleRate); SAVE_FIELD(fftSize); SAVE_FIELD(filterLength);
    SAVE_FIELD(matrixFilterLength); SAVE_FIELD(designDelaySamples); SAVE_FIELD(matrixLatencySamples);
    SAVE_FIELD(outputTrimLinear); SAVE_FIELD(recommendedXtcInputGainDb); SAVE_FIELD(hasRecommendedXtcInputGain);
    SAVE_FIELD(summary); SAVE_FIELD(publicStaticSpeakerEnvelopeCeilingLinear);
    SAVE_FIELD(publicStaticMinimumRegularizationLinear); SAVE_FIELD(publicStaticRequestedGammaLinear);
    SAVE_FIELD(publicStaticAutomaticGamma); SAVE_FIELD(publicStaticGammaLimitingFrequencyHz);
    SAVE_FIELD(publicStaticPhysicalPlant); SAVE_FIELD(publicStaticPhysicalPlantScale);
    SAVE_FIELD(publicStaticGammaScanFftSize); SAVE_FIELD(publicStaticGammaBandLowHz);
    SAVE_FIELD(publicStaticGammaBandHighHz); SAVE_FIELD(publicStaticLowPassPassbandHz); SAVE_FIELD(publicStaticLowPassStopbandHz);
#undef SAVE_FIELD
    if (!validJson (metadata)) return false;
    juce::MemoryOutputStream out;
    out.writeInt (0x53584633); // SXF3 appends generator penalties; all existing coefficient and axis blocks retain their order.
    for (auto* array : { &f.impulseResponses, &f.analysisImpulseResponses, &f.rawSolverImpulseResponses })
        for (auto& vector : *array) if (!writeVector (out, vector)) return false;
#define WRITE_VECTOR(name) if (!writeVector (out, f.name)) return false
    WRITE_VECTOR(publicStaticRawSolveAbsoluteRegularisationPerBin);
    WRITE_VECTOR(publicStaticRawSolveBetaLeftPerBin); WRITE_VECTOR(publicStaticRawSolveBetaRightPerBin);
    WRITE_VECTOR(publicStaticPerfectSpectralNormPerBin); WRITE_VECTOR(publicStaticAnalyticalSpectralNormPerBin);
    WRITE_VECTOR(publicStaticRenderedSpectralNormPerBin); WRITE_VECTOR(frequenciesHz);
    WRITE_VECTOR(publicStaticGammaScanFrequenciesHz); WRITE_VECTOR(publicStaticGammaScanPerfectNorms);
    WRITE_VECTOR(generatorRegularizationPerBin);
#undef WRITE_VECTOR
    bytes = out.getMemoryBlock();
    return bytes.getSize() <= (size_t) maxEntryBytes;
}

bool decodeFilter (const juce::var& metadata, const juce::MemoryBlock& bytes, DesignedFilterSet& f)
{
    if (!metadata.isObject()) return false;
    int variant{};
    if (!integer (get (metadata, "staticVariant"), variant, 0, 1)) return false;
    f.staticVariant = (StaticFilterVariant) variant;
#define READ_INT(name) if (!integer (get (metadata, #name), f.name, 0, maxSamples * 4)) return false
    READ_INT(fftSize); READ_INT(filterLength); READ_INT(matrixFilterLength);
    READ_INT(designDelaySamples); READ_INT(matrixLatencySamples); READ_INT(publicStaticGammaScanFftSize);
#undef READ_INT
#define READ_DOUBLE(name) if (!number (get (metadata, #name), f.name)) return false
    READ_DOUBLE(sampleRate); READ_DOUBLE(outputTrimLinear); READ_DOUBLE(recommendedXtcInputGainDb);
    READ_DOUBLE(publicStaticSpeakerEnvelopeCeilingLinear); READ_DOUBLE(publicStaticMinimumRegularizationLinear);
    READ_DOUBLE(publicStaticRequestedGammaLinear); READ_DOUBLE(publicStaticGammaLimitingFrequencyHz);
    READ_DOUBLE(publicStaticGammaBandLowHz); READ_DOUBLE(publicStaticGammaBandHighHz);
    READ_DOUBLE(publicStaticLowPassPassbandHz); READ_DOUBLE(publicStaticLowPassStopbandHz);
#undef READ_DOUBLE
    if (!get (metadata, "hasRecommendedXtcInputGain").isBool() || !get (metadata, "publicStaticAutomaticGamma").isBool()
        || !get (metadata, "summary").isString()) return false;
    f.hasRecommendedXtcInputGain = (bool) get (metadata, "hasRecommendedXtcInputGain");
    f.publicStaticAutomaticGamma = (bool) get (metadata, "publicStaticAutomaticGamma");
    f.summary = get (metadata, "summary").toString();
    juce::MemoryInputStream in (bytes, false);
    if (in.getNumBytesRemaining() < 4) return false;
    const auto format = in.readInt();
    if (format != 0x53584631 && format != 0x53584632 && format != 0x53584633) return false;
    f.generatorSettings = legacyGeneratorSettings();
    f.effectiveGenerator = generation::GeneratorKind::fdrpLegacy;
    f.generatorDiagnosticsJson.clear();
    f.generatorRegularizationPerBin.clear();
    if (format == 0x53584633)
    {
        int effective{};
        if (!deserialiseGeneratorSettings (get (metadata, "generatorSettings"), f.generatorSettings)
            || !integer (get (metadata, "effectiveGenerator"), effective, 0, 5)
            || !get (metadata, "generatorDiagnosticsJson").isString()) return false;
        f.effectiveGenerator = (generation::GeneratorKind) effective;
        f.generatorDiagnosticsJson = get (metadata, "generatorDiagnosticsJson").toString();
    }
    // Older exact-artifact presets predate physical-C diagnostics. Never infer
    // a new solver policy or rescale their already installed FIR coefficients.
    f.publicStaticPhysicalPlant = false;
    f.publicStaticPhysicalPlantScale = 1.0;
    f.publicStaticGammaScanFrequenciesHz.clear();
    f.publicStaticGammaScanPerfectNorms.clear();
    if (format == 0x53584632 || format == 0x53584633)
    {
        if (!get (metadata, "publicStaticPhysicalPlant").isBool()
            || !number (get (metadata, "publicStaticPhysicalPlantScale"), f.publicStaticPhysicalPlantScale)
            || f.publicStaticPhysicalPlantScale <= 0.0) return false;
        f.publicStaticPhysicalPlant = (bool) get (metadata, "publicStaticPhysicalPlant");
    }
    for (auto* array : { &f.impulseResponses, &f.analysisImpulseResponses, &f.rawSolverImpulseResponses })
        for (auto& vector : *array) if (!readVector (in, vector)) return false;
#define READ_VECTOR(name) if (!readVector (in, f.name)) return false
    READ_VECTOR(publicStaticRawSolveAbsoluteRegularisationPerBin);
    READ_VECTOR(publicStaticRawSolveBetaLeftPerBin); READ_VECTOR(publicStaticRawSolveBetaRightPerBin);
    READ_VECTOR(publicStaticPerfectSpectralNormPerBin); READ_VECTOR(publicStaticAnalyticalSpectralNormPerBin);
    READ_VECTOR(publicStaticRenderedSpectralNormPerBin); READ_VECTOR(frequenciesHz);
    if (format == 0x53584632 || format == 0x53584633)
    {
        READ_VECTOR(publicStaticGammaScanFrequenciesHz); READ_VECTOR(publicStaticGammaScanPerfectNorms);
        if (f.publicStaticGammaScanFrequenciesHz.size() != f.publicStaticGammaScanPerfectNorms.size()) return false;
    }
    if (format == 0x53584633) { READ_VECTOR(generatorRegularizationPerBin); }
#undef READ_VECTOR
    return in.getNumBytesRemaining() == 0 && validGeneratorMetadata (f) && f.isValid() && f.sampleRate <= 768000.0 && f.filterLength <= maxSamples;
}

template <typename Callback> bool forConvolutions (RoutingState& state, Callback callback)
{
    for (auto& c : state.inputChannels) if (!callback (c.convolution)) return false;
    for (auto& c : state.outputChannels)
        if (!callback (c.convolution) || !callback (c.speakerCalibration.convolution)
            || !callback (c.trCalibration.convolution)) return false;
    return true;
}

template <typename Callback> bool forSpatialFiles (spatial::SpatialConfiguration& state, Callback callback)
{
    for (auto* assignments : { &state.virtualBrirs, &state.speakerBrirs })
        for (auto& assignment : *assignments)
            if (!callback (assignment.stereoFile) || !callback (assignment.omniFile)) return false;
    for (auto& pose : state.measuredYawPoses)
        for (auto& assignment : pose.assignments)
            if (!callback (assignment.stereoFile) || !callback (assignment.omniFile)) return false;
    for (auto& cell : state.matrix) if (!callback (cell.impulseFile)) return false;
    // PluginInputRoute currently contains gain-only connections, with no FIR path.
    for (auto* routes : { &state.spatialToVirtual, &state.virtualToHardware, &state.customOutputRoutes })
        for (auto& route : *routes) if (!callback (route.impulseFile)) return false;
    const auto target=[&](juce::String& source){return spatial::isBuiltInResponseTarget(source)||callback(source);};
    return mimo::visitRecipeFiles(state.sourceMimoRecipe,callback) && callback(state.sourceMimoFile) && callback(state.learnedHrtfFile) && target (state.brirPreparation.bassTargetFile)
        && target (state.headphoneEtcTargetCsv) && callback (state.headphoneVoicingDonorFile)
        && callback (state.postEq.headphone.impulseFile) && callback (state.postEq.headphone.targetCurveFile)
        && callback (state.postEq.headphone.transferCurveFile)
        && callback (state.postEq.headphone.referenceSiteFile) && callback (state.postEq.headphone.personalReferenceFile);
}

bool canonicalSpatial (const juce::var& value, spatial::SpatialConfiguration& state, juce::String& error)
{
    if (!value.isObject() || !validJson (value) || jsonBytes (value).getSize() > maxJsonBytes
        || !spatial::deserialise (value, state, error))
    {if(error.isEmpty())error="Malformed spatial configuration.";return false;}
    auto canonical=spatial::serialise(state);
    // The latency release added these optional fields. Older prepared Projects
    // omit them, while the current writer explicitly records their defaults.
    // Compare against that specific historical representation only; keep all
    // other canonical, type and unknown-field checks intact. Saved FIR bytes
    // are not regenerated or modified by this metadata migration.
    if(!value.hasProperty("filterLatency"))canonical.getDynamicObject()->removeProperty("filterLatency");
    else if(!value["filterLatency"].hasProperty("targetPrefixPolicy"))
        canonical["filterLatency"].getDynamicObject()->removeProperty("targetPrefixPolicy");
    if(value.hasProperty("headphoneRoom")&&canonical.hasProperty("headphoneRoom"))
        for(const char* key:{"designDelayMs","automaticDelay","matchReferenceLevel"})
            if(!value["headphoneRoom"].hasProperty(key))canonical["headphoneRoom"].getDynamicObject()->removeProperty(key);
    // Earlier ETC recipes had an implicit attenuation cap. Deserialisation
    // preserves it; accept only this known omitted key in the old metadata.
    if(value.hasProperty("headphoneEtc")&&!value["headphoneEtc"].hasProperty("limitAttenuation"))
        canonical["headphoneEtc"].getDynamicObject()->removeProperty("limitAttenuation");
    if(juce::JSON::toString(value,true)!=juce::JSON::toString(canonical,true))
        return fail(error,"Unsupported or noncanonical spatial configuration fields.");
    return true;
}

bool canAddAsset (const Assets& assets, juce::int64 bytes)
{
    if (bytes <= 0 || bytes > maxEntryBytes || assets.size() >= maxEntries) return false;
    juce::int64 total = 0;
    for (const auto& [name, data] : assets)
    {
        juce::ignoreUnused (name);
        if (total > maxTotalBytes - (juce::int64) data.getSize()) return false;
        total += (juce::int64) data.getSize();
    }
    return total <= maxTotalBytes - bytes;
}

bool spatialAssetName (const juce::String& name)
{
    if (!safeName (name) || !name.startsWith ("spatial-")) return false;
    const auto suffix = name.substring (8);
    const auto dot = suffix.indexOfChar ('.');
    if (dot <= 0 || dot == suffix.length() - 1) return false;
    const auto index = suffix.substring (0, dot);
    if (index.length() > 3 || (index.length() > 1 && index.startsWithChar ('0'))) return false;
    for (const auto c : index) if (c < '0' || c > '9') return false;
    if (index.getIntValue() >= maxEntries) return false;
    for (const auto c : suffix.substring (dot + 1))
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'))) return false;
    return true;
}

bool readSourceAsset (const juce::File& source, juce::int64 expectedSize, juce::MemoryBlock& data)
{
    auto stream = source.createInputStream();
    if (!stream || stream->getTotalLength() != expectedSize) return false;
    // The preflight budget also bounds this read if a source grows while saving.
    stream->readIntoMemoryBlock (data, expectedSize);
    return (juce::int64) data.getSize() == expectedSize && stream->getTotalLength() == expectedSize;
}

struct SpatialAssetStaging
{
    std::map<juce::String, juce::String> sourceNames, contentNames;
    int index = 0;
    juce::String current; // the file being stored, for the error text
};
// A project contains its files, so one that is gone stops every save. Name it.
juce::String cannotStore (const char* what, const juce::String& path)
{
    const juce::File file (juce::File::isAbsolutePath (path) ? juce::File (path) : juce::File());
    return juce::String::fromUTF8 (what) + " \"" + (file == juce::File() ? path : file.getFileName()) + "\""
        + juce::String::fromUTF8 (file.existsAsFile()
            ? " 파일을 읽을 수 없거나 프로젝트 크기 한도를 넘어 저장하지 못했습니다."
            : " 파일을 찾을 수 없어 저장하지 못했습니다. 원래 폴더에 되돌리거나 이 파일의 사용을 해제한 뒤 다시 저장하세요.");
}
bool stageSpatialFiles (spatial::SpatialConfiguration& state, Assets& assets, SpatialAssetStaging& staging)
{
    auto& sourceNames=staging.sourceNames;auto& contentNames=staging.contentNames;
    auto& index=staging.index;
    mimo::forgetMissingDesign(state.sourceMimoRecipe);
    const bool staged=forSpatialFiles (state, [&] (juce::String& path)
    {
        if (path.isEmpty()) return true;
        staging.current = path;
        if (!juce::File::isAbsolutePath (path)) return false;
        const juce::File source (path);
        const auto sourceKey = source.getFullPathName();
        if (const auto cached = sourceNames.find (sourceKey); cached != sourceNames.end())
        { path = cached->second; return true; }
        const auto size = source.getSize();
        if (!source.existsAsFile() || !canAddAsset (assets, size)) return false;
        juce::MemoryBlock data;
        if (!readSourceAsset (source, size, data)) return false;
        const auto digest = juce::SHA256 (data.getData(), data.getSize()).toHexString();
        if (const auto duplicate = contentNames.find (digest); duplicate != contentNames.end())
        {
            if (assets.at (duplicate->second) != data) return false;
            sourceNames[sourceKey] = duplicate->second;
            path = duplicate->second;
            return true;
        }
        auto extension = source.getFileExtension().toLowerCase();
        if (extension.isEmpty()) extension = ".bin";
        const auto name = "spatial-" + juce::String (index++) + extension;
        if (!spatialAssetName (name)) return false;
        assets.emplace (name, std::move (data));
        contentNames[digest] = name; sourceNames[sourceKey] = name; path = name;
        return budget (assets);
    });
    if(!staged)return false;
    // Match the reviewed snapshot even when another reference has already
    // placed this WAV in the content-addressed asset table.
    for(const auto& pose:state.measuredYawPoses)for(const auto& entry:pose.assignments)
    {
        const auto it=contentNames.find(entry.stereoSha256);
        if(it==contentNames.end()||it->second!=entry.stereoFile)return false;
    }
    if(state.sourceMimoFile.isNotEmpty())
    {const auto& bytes=assets.at(state.sourceMimoFile);if(juce::SHA256(bytes.getData(),bytes.getSize()).toHexString()!=state.sourceMimoSha256)return false;}
    if(state.learnedHrtfFile.isNotEmpty())
    {
        const auto& bytes=assets.at(state.learnedHrtfFile);
        if(juce::SHA256(bytes.getData(),bytes.getSize()).toHexString()!=state.learnedHrtfSha256)return false;
    }
    return true;
}

bool referenceSpatialFiles (spatial::SpatialConfiguration& state, const Assets& assets,
                            std::set<juce::String>& referenced)
{
    if (!forSpatialFiles (state, [&] (juce::String& path)
    {
        if (path.isEmpty()) return true;
        if (!spatialAssetName (path) || !assets.count (path) || assets.at (path).getSize() == 0) return false;
        referenced.insert (path);
        return true;
    })) return false;
    // One immutable payload has one generated alias. Repeated references to
    // that alias are valid; extra byte-identical aliases are not canonical.
    std::map<juce::String, juce::String> contentNames;
    for (const auto& name : referenced)
        if (spatialAssetName (name))
        {
            const auto& data = assets.at (name);
            const auto digest = juce::SHA256 (data.getData(), data.getSize()).toHexString();
            if (!contentNames.emplace (digest, name).second) return false;
        }
    for(const auto& pose:state.measuredYawPoses)for(const auto& entry:pose.assignments)
    {
        const auto it=contentNames.find(entry.stereoSha256);
        if(it==contentNames.end()||it->second!=entry.stereoFile)return false;
    }
    if(state.sourceMimoFile.isNotEmpty())
    {const auto& bytes=assets.at(state.sourceMimoFile);if(juce::SHA256(bytes.getData(),bytes.getSize()).toHexString()!=state.sourceMimoSha256)return false;}
    if(state.learnedHrtfFile.isNotEmpty())
    {const auto& bytes=assets.at(state.learnedHrtfFile);if(juce::SHA256(bytes.getData(),bytes.getSize()).toHexString()!=state.learnedHrtfSha256)return false;}
    return true;
}

bool validRouting (const RoutingState& state)
{
    if (!validInputToneConfig(state.inputTone)) return false;
    if (!std::isfinite (state.inputPreampDb) || !std::isfinite(state.atmosGainDb)
        ||state.atmosGainDb < -24.0||state.atmosGainDb > 12.0||state.inputChannels.size() > maximumProcessorInputChannels
        || state.outputChannels.size() > 128 || state.linkGroups.size() > 256) return false;
    auto channelValid = [] (const auto& channel)
    {
        const auto mode = channel.convolution.mode;
        if (mode != InputConvolutionMode::off && mode != InputConvolutionMode::customFile && mode != InputConvolutionMode::matrixFile) return false;
        if (channel.convolution.sourceChannelIndex < -1 || channel.convolution.sourceChannelIndex > 127
            || !std::isfinite (channel.dsp.gainDb) || !std::isfinite (channel.dsp.delayMs)
            || channel.dsp.delayMs < 0.0 || channel.dsp.delayMs > 10000.0
            || channel.dsp.peqBands.size() > maximumPeqBandCount) return false;
        for (const auto& band : channel.dsp.peqBands)
            if ((int) band.type < 0 || (int) band.type > (int) PeqBandType::lowPass
                || !std::isfinite (band.frequencyHz) || band.frequencyHz <= 0.0
                || !std::isfinite (band.q) || band.q <= 0.0 || !std::isfinite (band.gainDb)) return false;
        return true;
    };
    for (auto& channel : state.inputChannels) if (!channelValid (channel)) return false;
    for (auto& channel : state.outputChannels)
        if (!channelValid (channel) || !validOutputResponseCalibration(channel.speakerCalibration)
            || !validOutputResponseCalibration(channel.trCalibration) || !isValidOutputSource (channel.source)
            || (int) channel.role < 0 || (int) channel.role > (int) OutputRole::custom
            || !validSceneEndpoint(channel.endpoint)) return false;
    for (auto& link : state.linkGroups)
    {
        int count = 0;
        switch (link.layer)
        {
            case ChannelLayer::inputSource: count = (int) state.inputChannels.size(); break;
            case ChannelLayer::hardwareOutput: count = (int) state.outputChannels.size(); break;
            default: return false;
        }
        if (link.hostChannel < 0 || link.hostChannel >= count || link.memberChannels.size() > 128) return false;
        std::set<int> members;
        for (auto member : link.memberChannels)
            if (member < 0 || member >= count || !members.insert (member).second) return false;
        if (!members.count (link.hostChannel)) return false;
    }
    return true;
}

bool readArchive (const juce::File& source, Assets& assets, juce::String& error)
{
    if (!source.existsAsFile()) return fail (error, "System preset does not exist.");
    juce::ZipFile zip (source);
    if (zip.getNumEntries() < 3 || zip.getNumEntries() > maxEntries) return fail (error, "Invalid system preset entry count.");
    juce::int64 total = 0;
    for (int i = 0; i < zip.getNumEntries(); ++i)
    {
        auto* entry = zip.getEntry (i);
        if (!entry || !safeName (entry->filename) || entry->isSymbolicLink
            || entry->uncompressedSize < 0 || entry->uncompressedSize > maxEntryBytes
            || total > maxTotalBytes - entry->uncompressedSize
            || assets.count (entry->filename)) return fail (error, "Unsafe or oversized system preset entry.");
        total += entry->uncompressedSize;
        std::unique_ptr<juce::InputStream> stream (zip.createStreamForEntry (i));
        if (!stream) return fail (error, "Could not read system preset entry.");
        auto& block = assets[entry->filename];
        stream->readIntoMemoryBlock (block, entry->uncompressedSize);
        if ((juce::int64) block.getSize() != entry->uncompressedSize) return fail (error, "Truncated system preset entry.");
    }
    if (!assets.count ("manifest.json") || !assets.count ("system.json") || !assets.count ("room.sparcproj"))
        return fail (error, "System preset is missing required assets.");
    auto manifest = parse (assets.at ("manifest.json"));
    int version{};
    auto listed = get (manifest, "entries");
    if (get (manifest, "schema").toString() != "sparc-dsp-system-preset"
        || !integer (get (manifest, "version"), version, 1, 3) || !listed.isArray())
        return fail (error, "Unsupported system preset schema.");
    std::set<juce::String> checked;
    for (auto& v : *listed.getArray())
    {
        const auto name = get (v, "path").toString();
        double size{};
        if (!get (v, "path").isString() || !safeName (name) || name == "manifest.json"
            || !number (get (v, "size"), size) || size < 0 || size > maxEntryBytes || std::floor (size) != size
            || !get (v, "sha256").isString() || !checked.insert (name).second || !assets.count (name))
            return fail (error, "Malformed system preset manifest.");
        const auto& data = assets.at (name);
        if (size != (double) data.getSize() || get (v, "sha256").toString() != juce::SHA256 (data.getData(), data.getSize()).toHexString())
            return fail (error, "System preset asset checksum mismatch.");
    }
    return checked.size() == assets.size() - 1 || fail (error, "System preset manifest omits assets.");
}
}

SystemPresetAssetLease::~SystemPresetAssetLease()
{
    if (!retained.load() && juce::File::isAbsolutePath (directory.getFullPathName())
        && directory.getParentDirectory() == assetRoot && directory.getFileName().startsWith ("system-"))
        directory.deleteRecursively();
}

bool SystemPresetSerializer::save (const juce::File& target, const SystemPresetSnapshot& snapshot,
                                   juce::String& error, bool allowOverwrite)
{
    error.clear();
    if (target == juce::File() || target.isDirectory()) return fail (error, "Choose a regular project file target.");
    const bool replacing = target.existsAsFile();
    if (replacing && !allowOverwrite)
        return fail (error, "Project already exists. Choose another file or confirm replacement: " + target.getFullPathName());
    if (!snapshot.xtc.settings.isObject() || !validSavedGeneratorSelections (snapshot.xtc.settings)
        || !snapshot.xtc.provenance.isObject() || !snapshot.metadata.isObject()
        || !validJson (snapshot.xtc.settings) || !validJson (snapshot.xtc.provenance) || !validJson (snapshot.metadata)
        || !std::isfinite (snapshot.xtc.runtimeGainDb) || snapshot.xtc.mode.isEmpty()
        || snapshot.xtc.artifacts.size() > maxArtifacts || (snapshot.xtc.enabled && snapshot.xtc.artifacts.empty())
        || !validRouting (snapshot.routing))
        return fail (error, "Invalid system preset snapshot.");
    auto spatialState = snapshot.spatial;
    auto spatialDraft = snapshot.spatialDraft;
    if((spatialDraft&&!spatialState)||(snapshot.resumeSpatialPreparation&&!spatialDraft))
        return fail(error,"A Renderer draft/resume record requires its last playback configuration.");
    if(spatialDraft)
    {
        spatial::SpatialConfiguration validated;
        if(!canonicalSpatial(spatial::serialise(*spatialDraft),validated,error))
            return fail(error,"Invalid Renderer draft: "+error);
    }
    if (spatialState)
    {
        spatial::SpatialConfiguration validated;
        if (!canonicalSpatial (spatial::serialise (*spatialState), validated, error))
            return fail (error, "Invalid or noncanonical spatial configuration: " + error);
    }
    if (snapshot.spatialGraphArchive.getSize() != 0 && !spatialState)
        return fail (error, "An exact spatial graph requires its spatial configuration.");
    DirectoryGuard staging { target.getParentDirectory().getChildFile (".sparc-system-" + juce::Uuid().toString()) };
    if (staging.directory.createDirectory().failed()) return fail (error, "Could not create system preset staging directory.");
    const auto roomFile = staging.directory.getChildFile ("room.sparcproj");
    if (!SparcProjectSerializer::saveRoomCorrectionWorkspace (roomFile, snapshot.roomCorrection, error)) return false;
    Assets assets;
    if (!roomFile.loadFileAsData (assets["room.sparcproj"])) return fail (error, "Could not stage room correction assets.");
    if (!budget (assets)) return fail (error, "Room correction assets exceed system preset limits.");
    for (const auto& item : { std::make_pair ("applied-room.sparcproj", &snapshot.appliedRoomCorrection),
                              std::make_pair ("verification-room.sparcproj", &snapshot.verificationRoomCorrection) })
    {
        if (!item.second->has_value()) continue;
        auto file = staging.directory.getChildFile (item.first);
        if (!SparcProjectSerializer::saveRoomCorrectionWorkspace (file, item.second->value(), error)
            || !file.loadFileAsData (assets[item.first]) || !budget (assets)) return fail (error, "Could not preserve applied or verification measurements: " + error);
    }
    auto routing = snapshot.routing;
    int assetIndex = 0;
    juce::String current; // the file being stored, for the error text
    if (!forConvolutions (routing, [&] (InputConvolutionConfig& convolution)
    {
        if (convolution.filePath.isEmpty()) return convolution.mode == InputConvolutionMode::off;
        current = convolution.filePath;
        const juce::File source (convolution.filePath);
        if (!source.existsAsFile() || source.getSize() <= 0 || source.getSize() > maxEntryBytes) return false;
        auto suffix = source.getFileExtension().toLowerCase();
        auto name = "routing-" + juce::String (assetIndex++) + suffix;
        if (!safeName (name)) return false;
        if (!source.loadFileAsData (assets[name])) return false;
        convolution.filePath = name;
        return budget (assets);
    })) return fail (error, cannotStore ("출력 FIR", current));
    auto root = object();
    set (root, "name", snapshot.name);
    set (root, "expectedOutputTopologyIdentifier", snapshot.expectedOutputTopologyIdentifier);
    set (root, "hasAppliedRoomCorrection", snapshot.appliedRoomCorrection.has_value());
    set (root, "hasVerificationRoomCorrection", snapshot.verificationRoomCorrection.has_value());
    set (root, "routing", juce::JSON::parse (serialiseRoutingState (routing)));
    set (root, "metadata", snapshot.metadata);
    if(snapshot.playbackOutputs)
    {
        auto playback=*snapshot.playbackOutputs;
        // A layout contains identities only. Its calibration belongs to a bank.
        for(auto& input:playback.layout.inputChannels)input={};
        for(auto& output:playback.layout.outputChannels){output.dsp={};output.convolution={};output.speakerCalibration={};output.trCalibration={};}
        for(int i=0;i<2;++i)
        {
            auto& bank=playback.banks[(size_t)i];
            if(!validRouting(bank.routing))return fail(error,"Invalid playback output routing.");
            if(!forConvolutions(bank.routing,[&](InputConvolutionConfig& convolution)
            {
                if(convolution.filePath.isEmpty())return convolution.mode==InputConvolutionMode::off;
                current=convolution.filePath;
                const juce::File source(convolution.filePath);const auto name="routing-playback-"+juce::String(assetIndex++)+source.getFileExtension().toLowerCase();
                if(!safeName(name)||!source.existsAsFile()||!canAddAsset(assets,source.getSize())||!source.loadFileAsData(assets[name]))return false;
                convolution.filePath=name;return budget(assets);
            }))return fail(error,cannotStore("출력 FIR",current));
            for(auto& route:bank.customRoutes)if(route.impulseFile.isNotEmpty())
            {
                const juce::File source(route.impulseFile);const auto name="routing-playback-"+juce::String(assetIndex++)+source.getFileExtension().toLowerCase();
                if(!safeName(name)||!source.existsAsFile()||!canAddAsset(assets,source.getSize())||!source.loadFileAsData(assets[name])||!budget(assets))return fail(error,cannotStore("출력 연결 FIR",route.impulseFile));
                route.impulseFile=name;
            }
            if(bank.mimoFile.isNotEmpty())
            {
                const juce::File source(bank.mimoFile);const auto name="routing-playback-mimo-"+juce::String(i)+".sparcmimo";
                juce::MemoryBlock bytes;
                if(!juce::File::isAbsolutePath(bank.mimoFile)||!source.existsAsFile()||!canAddAsset(assets,source.getSize())
                    ||!readSourceAsset(source,source.getSize(),bytes)
                    ||juce::SHA256(bytes.getData(),bytes.getSize()).toHexString()!=bank.mimoSha256)
                    return fail(error,juce::String::fromUTF8("MIMO 필터 파일 \"")+source.getFileName()+juce::String::fromUTF8("\"이 없거나 바뀌었거나 너무 큽니다. MIMO 룸 보정에서 'MIMO 연결 해제'를 누른 뒤 다시 저장하세요."));
                assets.emplace(name,std::move(bytes));bank.mimoFile=name;
                if(!budget(assets))return fail(error,juce::String::fromUTF8("MIMO 필터를 더하면 프로젝트 크기 한도를 넘습니다."));
            }
            mimo::forgetMissingDesign(bank.mimoRecipe);
            if(!mimo::visitRecipeFiles(bank.mimoRecipe,[&](juce::String& path)
            {current=path;const juce::File source(path);const auto name="routing-playback-recipe-"+juce::String(assetIndex++)+source.getFileExtension().toLowerCase();
             if(!juce::File::isAbsolutePath(path)||!safeName(name)||!source.existsAsFile()||!canAddAsset(assets,source.getSize())||!readSourceAsset(source,source.getSize(),assets[name]))return false;
             path=name;return budget(assets);}))return fail(error,cannotStore("MIMO 설계 측정",current));
            const auto prefix="playback-"+juce::String(i);
            const auto stageRoom=[&](const juce::String& name,const measurements::RoomCorrectionWorkspace::Snapshot& room)
            {
                const auto file=staging.directory.getChildFile(name);
                return SparcProjectSerializer::saveRoomCorrectionWorkspace(file,room,error)&&file.loadFileAsData(assets[name])&&budget(assets);
            };
            if(!stageRoom(prefix+".sparcproj",bank.room)
                ||(bank.applied&&!stageRoom(prefix+"-applied.sparcproj",*bank.applied))
                ||(bank.verification&&!stageRoom(prefix+"-verification.sparcproj",*bank.verification)))return false;
        }
        auto value=serialisePlaybackOutputs(playback);PlaybackOutputState checked;
        if(!deserialisePlaybackOutputs(value,checked))return fail(error,"Invalid playback output settings.");
        set(root,"playbackOutputs",value);
    }
    SpatialAssetStaging spatialAssets;
    if (spatialState)
    {
        if (!stageSpatialFiles (*spatialState, assets,spatialAssets))
            return fail (error, cannotStore ("공간 재생", spatialAssets.current));
        set (root, "spatial", spatial::serialise (*spatialState));
    }
    if(spatialDraft)
    {
        if(!stageSpatialFiles(*spatialDraft,assets,spatialAssets))
            return fail(error,cannotStore("공간 재생 초안",spatialAssets.current));
        set(root,"spatialDraft",spatial::serialise(*spatialDraft));
        set(root,"resumeSpatialPreparation",snapshot.resumeSpatialPreparation);
    }
    if (snapshot.spatialGraphArchive.getSize() != 0)
    {
        if (!canAddAsset (assets, (juce::int64) snapshot.spatialGraphArchive.getSize()))
            return fail (error, "The exact spatial graph exceeds project limits.");
        assets["spatial-graph.bin"] = snapshot.spatialGraphArchive;
        set (root, "spatialGraphPath", "spatial-graph.bin");
    }
    if (snapshot.xtcMeasurementFile != juce::File())
    {
        const auto size = snapshot.xtcMeasurementFile.getSize();
        if (!snapshot.xtcMeasurementFile.existsAsFile() || !canAddAsset (assets, size)
            || !readSourceAsset (snapshot.xtcMeasurementFile, size, assets["xtc-measurement.wav"]))
            return fail (error, "The XTC source measurement is missing or exceeds project limits.");
        set (root, "xtcMeasurementPath", "xtc-measurement.wav");
    }
    if (snapshot.xtcTrackingMeasurementFile != juce::File())
    {
        const auto size = snapshot.xtcTrackingMeasurementFile.getSize();
        if (!snapshot.xtcTrackingMeasurementFile.existsAsFile() || !canAddAsset (assets, size)
            || !readSourceAsset (snapshot.xtcTrackingMeasurementFile, size, assets["xtc-tracking.sparcbrir"]))
            return fail (error, "The XTC tracking source measurement is missing or exceeds project limits.");
        set (root, "xtcTrackingMeasurementPath", "xtc-tracking.sparcbrir");
    }
    auto xtc = object();
    set (xtc, "mode", snapshot.xtc.mode); set (xtc, "enabled", snapshot.xtc.enabled);
    set (xtc, "runtimeGainDb", snapshot.xtc.runtimeGainDb);
    set (xtc, "settings", snapshot.xtc.settings); set (xtc, "provenance", snapshot.xtc.provenance);
    juce::Array<juce::var> artifacts;
    std::set<juce::String> ids;
    for (const auto& artifact : snapshot.xtc.artifacts)
    {
        if (artifact.id.isEmpty() || !ids.insert (artifact.id).second || !std::isfinite (artifact.coordinate))
            return fail (error, "Invalid XTC artifact identity.");
        auto entry = object();
        auto metadata = object();
        const auto name = "xtc-" + juce::String (artifacts.size()) + ".bin";
        if (!encodeFilter (artifact.filters, metadata, assets[name]) || !budget (assets))
            return fail (error, "Invalid or oversized installed XTC filter.");
        set (entry, "id", artifact.id); set (entry, "coordinate", artifact.coordinate);
        set (entry, "path", name); set (entry, "filter", metadata); artifacts.add (entry);
    }
    set (xtc, "artifacts", artifacts); set (root, "xtc", xtc);
    if (!validJson (root)) return fail (error, "Non-finite system preset data.");
    assets["system.json"] = jsonBytes (root);
    if (assets["system.json"].getSize() > maxJsonBytes) return fail (error, "System preset metadata is too large.");
    auto manifest = object();
    set (manifest, "schema", "sparc-dsp-system-preset"); set (manifest, "version", snapshot.playbackOutputs?3:spatialDraft?2:1);
    juce::Array<juce::var> entries;
    for (const auto& [name, data] : assets)
    {
        auto entry = object(); set (entry, "path", name); set (entry, "size", (juce::int64) data.getSize());
        set (entry, "sha256", juce::SHA256 (data.getData(), data.getSize()).toHexString()); entries.add (entry);
    }
    set (manifest, "entries", entries); assets["manifest.json"] = jsonBytes (manifest);
    if (!budget (assets)) return fail (error, "System preset archive exceeds safety limits.");
    const auto archive = staging.directory.getChildFile ("verified-system.tmp");
    auto stream = archive.createOutputStream();
    if (!stream) return fail (error, "Could not write system preset archive.");
    juce::ZipFile::Builder builder;
    for (auto& [name, data] : assets)
        builder.addEntry (new juce::MemoryInputStream (data, false), 0, name, juce::Time::getCurrentTime());
    const bool written = builder.writeToStream (*stream, nullptr);
    stream->flush();
    const bool streamOk = stream->getStatus().wasOk();
    stream.reset();
    if (!written || !streamOk) return fail (error, "Could not finish system preset archive.");
    assets.clear();
    SystemPresetSnapshot verified;
    if (!load (archive, staging.directory.getChildFile ("verify"), verified, error)) return false;
#if JUCE_WINDOWS
    const auto backup = staging.directory.getChildFile ("previous-system-" + juce::Uuid().toString() + ".backup");
    project_file_publication::NativeOps ops;
    const auto publication = project_file_publication::publish (archive, target, backup, replacing, staging.keep, ops);
    if (publication.published)
    {
        // Publication already succeeded. Cleanup cannot reverse its result or
        // trigger a second publication; report only our owned leftovers.
        if (!project_file_publication::cleanupAfterSuccess (staging.directory, publication, staging.keep))
            juce::Logger::writeToLog ("Project saved; staging cleanup incomplete: " + staging.directory.getFullPathName());
        return true;
    }
    juce::String publicationError ("Could not atomically publish system preset. Windows error: ");
    publicationError += juce::String (publication.primaryError)
        + " (0x" + juce::String::toHexString (publication.primaryError) + "). Branch: "
        + juce::String (replacing ? "ReplaceFileW" : "MoveFileW") + "; target: " + target.getFullPathName();
    if (publication.restored) publicationError += "; previous file restored; save remains failed";
    else if (publication.recoveryAttempted)
        publicationError += "; recovery Windows error: " + juce::String (publication.recoveryError);
    publicationError += "; recovery staging retained: " + staging.directory.getFullPathName()
        + "; candidate path (requires revalidation after failure): " + archive.getFullPathName()
        + "; previous-file backup path: " + backup.getFullPathName();
    return fail (error, publicationError);
#else
    const bool published = replacing ? archive.replaceFileIn (target) : project_file_publication::moveNew (archive, target);
    if (published) return true;
    staging.keep = true;
    return fail (error, "Could not atomically publish system preset. Branch: "
        + juce::String (replacing ? "replaceFileIn" : "exclusive create") + "; target: " + target.getFullPathName()
        + "; verified archive retained: " + archive.getFullPathName());
#endif
}

bool SystemPresetSerializer::load (const juce::File& source, const juce::File& assetDirectory,
                                    SystemPresetSnapshot& snapshot, juce::String& error, AssetLifetime lifetime)
{
    error.clear();
    Assets assets;
    if (!readArchive (source, assets, error)) return false;
    auto root = parse (assets.at ("system.json"));
    auto xtc = get (root, "xtc");
    auto routingJson = get (root, "routing");
    auto artifacts = get (xtc, "artifacts");
    SystemPresetSnapshot candidate;
    if (!root.isObject() || !validJson (root) || !get (root, "name").isString() || !routingJson.isObject()
        || !get (root, "expectedOutputTopologyIdentifier").isString()
        || !get (root, "hasAppliedRoomCorrection").isBool() || !get (root, "hasVerificationRoomCorrection").isBool()
        || !get (root, "metadata").isObject() || !get (xtc, "mode").isString() || get (xtc, "mode").toString().isEmpty()
        || !get (xtc, "enabled").isBool() || !number (get (xtc, "runtimeGainDb"), candidate.xtc.runtimeGainDb)
        || !get (xtc, "settings").isObject() || !validSavedGeneratorSelections (get (xtc, "settings"))
        || !get (xtc, "provenance").isObject()
        || !artifacts.isArray() || artifacts.getArray()->size() > maxArtifacts)
        return fail (error, "Malformed system preset metadata.");
    candidate.expectedOutputTopologyIdentifier = get (root, "expectedOutputTopologyIdentifier").toString();
    candidate.name = get (root, "name").toString(); candidate.metadata = get (root, "metadata");
    candidate.xtc.mode = get (xtc, "mode").toString(); candidate.xtc.enabled = (bool) get (xtc, "enabled");
    candidate.xtc.settings = get (xtc, "settings"); candidate.xtc.provenance = get (xtc, "provenance");
    if (candidate.xtc.enabled && artifacts.getArray()->isEmpty()) return fail (error, "Enabled XTC has no installed artifacts.");
    // The routing parser normally sanitises old settings. A new system preset
    // must round-trip identically so malformed values cannot silently change sound.
    const auto routingText = juce::JSON::toString (routingJson);
    if (!deserialiseCanonicalRoutingState (routingText, candidate.routing)
        || !validRouting (candidate.routing))
        return fail (error, "Invalid or noncanonical routing state.");
    std::set<juce::String> referenced { "manifest.json", "system.json", "room.sparcproj" };
    for (const auto& item : { std::make_pair ("hasAppliedRoomCorrection", "applied-room.sparcproj"),
                              std::make_pair ("hasVerificationRoomCorrection", "verification-room.sparcproj") })
    {
        const bool present = (bool) get (root, item.first);
        if (present != (assets.count (item.second) != 0)) return fail (error, "Missing applied or verification workspace.");
        if (present) referenced.insert (item.second);
    }
    std::set<juce::String> ids;
    for (auto& entry : *artifacts.getArray())
    {
        SystemPresetXtcArtifact artifact;
        const auto path = get (entry, "path").toString();
        artifact.id = get (entry, "id").toString();
        if (!get (entry, "id").isString() || artifact.id.isEmpty() || !ids.insert (artifact.id).second
            || !number (get (entry, "coordinate"), artifact.coordinate)
            || !get (entry, "path").isString() || !path.startsWith ("xtc-") || !path.endsWith (".bin")
            || !assets.count (path) || !referenced.insert (path).second
            || !decodeFilter (get (entry, "filter"), assets.at (path), artifact.filters))
            return fail (error, "Invalid installed XTC artifact.");
        candidate.xtc.artifacts.push_back (std::move (artifact));
    }
    if (!forConvolutions (candidate.routing, [&] (InputConvolutionConfig& convolution)
    {
        if (convolution.filePath.isEmpty()) return convolution.mode == InputConvolutionMode::off;
        if (!safeName (convolution.filePath) || !convolution.filePath.startsWith ("routing-")
            || !assets.count (convolution.filePath) || assets.at (convolution.filePath).getSize() == 0) return false;
        referenced.insert (convolution.filePath);
        return true;
    })) return fail (error, "Missing portable routing convolution.");
    if (root.hasProperty ("spatial"))
    {
        candidate.spatial.emplace();
        if (!canonicalSpatial (get (root, "spatial"), *candidate.spatial, error))
            return fail (error, "Invalid spatial configuration: " + error);
        if (!referenceSpatialFiles (*candidate.spatial, assets, referenced))
            return fail (error, "Invalid portable spatial assets: missing, empty, unsafe or duplicate file references.");
    }
    const int schemaVersion=(int)get(parse(assets.at("manifest.json")),"version");
    if(schemaVersion==2||(schemaVersion==3&&root.hasProperty("spatialDraft")))
    {
        if(!candidate.spatial||!root.hasProperty("spatialDraft")||!get(root,"resumeSpatialPreparation").isBool())
            return fail(error,"Incomplete Renderer draft/resume record.");
        candidate.spatialDraft.emplace();
        if(!canonicalSpatial(get(root,"spatialDraft"),*candidate.spatialDraft,error)
            ||!referenceSpatialFiles(*candidate.spatialDraft,assets,referenced))
            return fail(error,"Invalid portable Renderer draft: "+error);
        candidate.resumeSpatialPreparation=(bool)get(root,"resumeSpatialPreparation");
    }
    else if(root.hasProperty("spatialDraft")||root.hasProperty("resumeSpatialPreparation"))
        return fail(error,"Renderer drafts require project schema version 2.");
    const auto optionalAsset = [&] (const char* property, const char* path, bool allowed)
    {
        if (!root.hasProperty (property)) return assets.count (path) == 0;
        if (!allowed || !get (root, property).isString() || get (root, property).toString() != path
            || !assets.count (path) || assets.at (path).getSize() == 0) return false;
        referenced.insert (path);
        return true;
    };
    if (!optionalAsset ("spatialGraphPath", "spatial-graph.bin", candidate.spatial.has_value())
        || !optionalAsset ("xtcMeasurementPath", "xtc-measurement.wav", true)
        || !optionalAsset ("xtcTrackingMeasurementPath", "xtc-tracking.sparcbrir", true))
        return fail (error, "Invalid exact spatial graph or XTC source measurement reference.");
    if(schemaVersion==3)
    {
        candidate.playbackOutputs.emplace();
        if(!deserialisePlaybackOutputs(get(root,"playbackOutputs"),*candidate.playbackOutputs))return fail(error,"Invalid playback output settings.");
        for(int i=0;i<2;++i)
        {
            auto& bank=candidate.playbackOutputs->banks[(size_t)i];
            if(!validRouting(bank.routing))return fail(error,"Invalid playback correction routing.");
            if(!forConvolutions(bank.routing,[&](InputConvolutionConfig& c)
            {if(c.filePath.isEmpty())return c.mode==InputConvolutionMode::off;
                if(!safeName(c.filePath)||!c.filePath.startsWith("routing-playback-")||!assets.count(c.filePath)||assets.at(c.filePath).getSize()==0)return false;
                referenced.insert(c.filePath);return true;}))return fail(error,"Missing playback correction asset.");
            for(const auto& route:bank.customRoutes)if(route.impulseFile.isNotEmpty())
            {if(!safeName(route.impulseFile)||!route.impulseFile.startsWith("routing-playback-")||!assets.count(route.impulseFile)||assets.at(route.impulseFile).getSize()==0)return fail(error,"Missing playback custom route FIR.");referenced.insert(route.impulseFile);}
            if(bank.mimoFile.isNotEmpty())
            {
                if(bank.mimoFile!="routing-playback-mimo-"+juce::String(i)+".sparcmimo"||!assets.count(bank.mimoFile))return fail(error,"Missing matrix correction asset.");
                const auto& bytes=assets.at(bank.mimoFile);
                if(bytes.getSize()==0||juce::SHA256(bytes.getData(),bytes.getSize()).toHexString()!=bank.mimoSha256)return fail(error,"Matrix correction asset hash mismatch.");
                referenced.insert(bank.mimoFile);
            }
            if(!mimo::visitRecipeFiles(bank.mimoRecipe,[&](juce::String& path)
            {if(!safeName(path)||!path.startsWith("routing-playback-recipe-")||!assets.count(path)||assets.at(path).getSize()==0)return false;referenced.insert(path);return true;}))return fail(error,"Missing MIMO authoring asset.");
            const auto prefix="playback-"+juce::String(i);
            for(const auto& name:{prefix+".sparcproj",bank.applied?prefix+"-applied.sparcproj":juce::String(),bank.verification?prefix+"-verification.sparcproj":juce::String()})
                if(name.isNotEmpty()){if(!assets.count(name))return fail(error,"Missing playback measurements.");referenced.insert(name);}
        }
    }
    else if(root.hasProperty("playbackOutputs"))return fail(error,"Playback outputs require project schema version 3.");
    if (referenced.size() != assets.size()) return fail (error, "System preset contains unreferenced assets.");
    const auto child = assetDirectory.getChildFile ("system-" + juce::Uuid().toString());
    if (!juce::File::isAbsolutePath (child.getFullPathName()) || child.getParentDirectory() != assetDirectory || child.exists())
        return fail (error, "Could not reserve a new system preset asset child.");
    DirectoryGuard extraction { child };
    if (extraction.directory.createDirectory().failed()) return fail (error, "Could not create system preset asset directory.");
    for (const auto& [name, data] : assets)
        if (name.endsWith (".sparcproj") || name.startsWith ("routing-") || name.startsWith ("spatial-")
            || name == "xtc-measurement.wav" || name == "xtc-tracking.sparcbrir")
            if (!extraction.directory.getChildFile (name).replaceWithData (data.getData(), data.getSize()))
                return fail (error, "Could not materialise system preset assets.");
    if (!SparcProjectSerializer::loadRoomCorrectionWorkspace (extraction.directory.getChildFile ("room.sparcproj"), candidate.roomCorrection, error)) return false;
    for (auto item : { std::make_pair ("applied-room.sparcproj", &candidate.appliedRoomCorrection),
                       std::make_pair ("verification-room.sparcproj", &candidate.verificationRoomCorrection) })
    {
        if (!assets.count (item.first)) continue;
        item.second->emplace();
        if (!SparcProjectSerializer::loadRoomCorrectionWorkspace (extraction.directory.getChildFile (item.first), item.second->value(), error)) return false;
    }
    forConvolutions (candidate.routing, [&] (InputConvolutionConfig& convolution)
    {
        if (convolution.filePath.isNotEmpty()) convolution.filePath = extraction.directory.getChildFile (convolution.filePath).getFullPathName();
        return true;
    });
    if(candidate.playbackOutputs)
        for(int i=0;i<2;++i)
        {
            auto& bank=candidate.playbackOutputs->banks[(size_t)i];const auto prefix="playback-"+juce::String(i);
            if(!SparcProjectSerializer::loadRoomCorrectionWorkspace(extraction.directory.getChildFile(prefix+".sparcproj"),bank.room,error))return false;
            if(bank.applied&&!SparcProjectSerializer::loadRoomCorrectionWorkspace(extraction.directory.getChildFile(prefix+"-applied.sparcproj"),*bank.applied,error))return false;
            if(bank.verification&&!SparcProjectSerializer::loadRoomCorrectionWorkspace(extraction.directory.getChildFile(prefix+"-verification.sparcproj"),*bank.verification,error))return false;
            forConvolutions(bank.routing,[&](InputConvolutionConfig& c){if(c.filePath.isNotEmpty())c.filePath=extraction.directory.getChildFile(c.filePath).getFullPathName();return true;});
            for(auto& route:bank.customRoutes)if(route.impulseFile.isNotEmpty())route.impulseFile=extraction.directory.getChildFile(route.impulseFile).getFullPathName();
            if(bank.mimoFile.isNotEmpty())bank.mimoFile=extraction.directory.getChildFile(bank.mimoFile).getFullPathName();
            if(!mimo::visitRecipeFiles(bank.mimoRecipe,[&](juce::String& path){path=extraction.directory.getChildFile(path).getFullPathName();return true;}))return fail(error,"Cannot restore MIMO authoring assets.");
        }
    if (candidate.spatial)
        forSpatialFiles (*candidate.spatial, [&] (juce::String& path)
        {
            if (path.isNotEmpty()) path = extraction.directory.getChildFile (path).getFullPathName();
            return true;
        });
    if(candidate.spatialDraft)
        forSpatialFiles(*candidate.spatialDraft,[&](juce::String& path)
        {
            if(path.isNotEmpty())path=extraction.directory.getChildFile(path).getFullPathName();
            return true;
        });
    if (assets.count ("spatial-graph.bin"))
    {
        candidate.spatialGraphArchive = assets.at ("spatial-graph.bin");
        candidate.spatialGraphFile = extraction.directory.getChildFile ("spatial-graph.bin");
    }
    if (assets.count ("xtc-measurement.wav"))
        candidate.xtcMeasurementFile = extraction.directory.getChildFile ("xtc-measurement.wav");
    if (assets.count ("xtc-tracking.sparcbrir"))
        candidate.xtcTrackingMeasurementFile = extraction.directory.getChildFile ("xtc-tracking.sparcbrir");
    if (lifetime == AssetLifetime::staged)
        candidate.extractedAssets = std::shared_ptr<SystemPresetAssetLease> (new SystemPresetAssetLease (assetDirectory, extraction.directory));
    snapshot = std::move (candidate);
    extraction.keep = true;
    return true;
}
}
