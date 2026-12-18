#include "HeadTrackedBrirBundle.h"

#include <juce_cryptography/juce_cryptography.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <map>
#include <set>

namespace xtc
{
namespace
{
constexpr auto schemaName = "sparc-dsp-head-tracked-brir";
constexpr int minimumAnchorCount = 3;
constexpr int maximumAnchorCount = 33;
constexpr int channelsPerAnchor = 4;
constexpr int maximumAssetCount = maximumAnchorCount * channelsPerAnchor;
constexpr int maximumArchiveEntryCount = maximumAssetCount + 1;
constexpr juce::int64 maximumEntryBytes = 64ll * 1024ll * 1024ll;
constexpr juce::int64 maximumTotalBytes = 512ll * 1024ll * 1024ll;
constexpr int maximumSamples = 8 * 1024 * 1024;
constexpr juce::int64 monoFloatWavHeaderBytes = 44;
constexpr double minimumOpenTrackSpanCentimetres = 2.0;
constexpr double maximumOpenTrackSpanCentimetres = 200.0;
constexpr double minimumNormalisedImageSpan = 0.02;
constexpr double maximumNormalisedImageSpan = 1.0;
constexpr double maxExactJsonInteger = 9007199254740991.0;

struct ArchiveBudget
{
    bool tryAdd (juce::int64 bytes) noexcept
    {
        if (bytes < 0 || bytes > maximumEntryBytes || entries >= maximumArchiveEntryCount
            || totalBytes > maximumTotalBytes - bytes)
            return false;
        ++entries;
        totalBytes += bytes;
        return true;
    }
    int entries = 0;
    juce::int64 totalBytes = 0;
};

struct AssetManifestEntry
{
    juce::int64 size = 0;
    juce::String sha256;
};

using AssetManifest = std::map<juce::String, AssetManifestEntry>;

bool validateArchiveBudget (const HeadTrackedBrirBundle&, juce::String&);

bool finite (double value) noexcept { return std::isfinite (value); }

bool validCoordinateSpace (head_tracking::LateralCoordinateSpace space) noexcept
{
    switch (space)
    {
        case head_tracking::LateralCoordinateSpace::openTrackXCentimetres:
        case head_tracking::LateralCoordinateSpace::openSeeFaceNormalizedImageX:
            return true;
    }
    return false;
}

juce::String coordinateSpaceId (head_tracking::LateralCoordinateSpace space)
{
    switch (space)
    {
        case head_tracking::LateralCoordinateSpace::openTrackXCentimetres:
            return "opentrack-x-centimetres";
        case head_tracking::LateralCoordinateSpace::openSeeFaceNormalizedImageX:
            return "openseeface-normalized-image-x";
    }
    return {};
}

std::optional<head_tracking::LateralCoordinateSpace> coordinateSpaceFromId (
    const juce::String& id)
{
    if (id == "opentrack-x-centimetres")
        return head_tracking::LateralCoordinateSpace::openTrackXCentimetres;
    if (id == "openseeface-normalized-image-x")
        return head_tracking::LateralCoordinateSpace::openSeeFaceNormalizedImageX;
    return std::nullopt;
}

bool validRawSpan (head_tracking::LateralCoordinateSpace space, double span) noexcept
{
    if (! finite (span))
        return false;
    switch (space)
    {
        case head_tracking::LateralCoordinateSpace::openTrackXCentimetres:
            return span >= minimumOpenTrackSpanCentimetres
                && span <= maximumOpenTrackSpanCentimetres;
        case head_tracking::LateralCoordinateSpace::openSeeFaceNormalizedImageX:
            return span >= minimumNormalisedImageSpan
                && span <= maximumNormalisedImageSpan;
    }
    return false;
}

bool safeArchivePath (const juce::String& name)
{
    if (name.isEmpty() || name.length() > 160 || name != name.trim()
        || name.startsWithChar ('/') || name.endsWithChar ('/')
        || name.containsChar ('\\') || name.containsChar (':')
        || juce::File::isAbsolutePath (name))
        return false;

    juce::StringArray segments;
    segments.addTokens (name, "/", {});
    return ! segments.isEmpty() && ! name.contains ("//")
        && std::all_of (segments.begin(), segments.end(), [] (const auto& segment)
        {
            return segment.isNotEmpty() && segment != "." && segment != "..";
        });
}

bool sha256Text (const juce::String& value)
{
    return value.length() == 64 && std::all_of (value.begin(), value.end(), [] (juce::juce_wchar c)
    {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
    });
}

juce::var object() { return juce::var (new juce::DynamicObject()); }
juce::DynamicObject* asObject (const juce::var& value) { return value.getDynamicObject(); }

bool requiredObject (const juce::var& value, juce::DynamicObject*& result)
{
    return (result = asObject (value)) != nullptr;
}

bool requiredString (juce::DynamicObject& object, const char* name, juce::String& out)
{
    if (! object.hasProperty (name) || ! object.getProperty (name).isString())
        return false;
    out = object.getProperty (name).toString();
    return out.isNotEmpty();
}

bool requiredNumber (juce::DynamicObject& object, const char* name, double& out)
{
    if (! object.hasProperty (name))
        return false;
    const auto value = object.getProperty (name);
    if (! value.isInt() && ! value.isInt64() && ! value.isDouble())
        return false;
    out = (double) value;
    return finite (out);
}

bool optionalNumber (juce::DynamicObject& object,
                     const char* name,
                     std::optional<double>& out)
{
    out.reset();
    if (! object.hasProperty (name))
        return true;
    double value = 0.0;
    if (! requiredNumber (object, name, value))
        return false;
    out = value;
    return true;
}

bool requiredInt (juce::DynamicObject& object, const char* name, int& out)
{
    double value = 0.0;
    if (! requiredNumber (object, name, value)
        || value < (double) std::numeric_limits<int>::min()
        || value > (double) std::numeric_limits<int>::max()
        || std::floor (value) != value)
        return false;
    out = (int) value;
    return true;
}

bool requiredUint64 (juce::DynamicObject& object, const char* name, std::uint64_t& out)
{
    double value = 0.0;
    if (! requiredNumber (object, name, value) || value < 0.0 || value > maxExactJsonInteger
        || std::floor (value) != value)
        return false;
    out = (std::uint64_t) value;
    return true;
}

double peakAbs (const std::vector<float>& samples)
{
    auto peak = 0.0;
    for (const auto sample : samples)
    {
        if (! std::isfinite (sample))
            return std::numeric_limits<double>::quiet_NaN();
        peak = juce::jmax (peak, std::abs ((double) sample));
    }
    return peak;
}

bool validAnchorId (const juce::String& id)
{
    return id.isNotEmpty() && id.length() <= 48
        && std::all_of (id.begin(), id.end(), [] (juce::juce_wchar character)
        {
            return (character >= 'a' && character <= 'z')
                || (character >= 'A' && character <= 'Z')
                || (character >= '0' && character <= '9')
                || character == '-' || character == '_';
        });
}

juce::String roleId (HeadTrackedBrirAnchorRole role)
{
    switch (role)
    {
        case HeadTrackedBrirAnchorRole::production: return "production";
        case HeadTrackedBrirAnchorRole::validation: return "validation";
    }
    return {};
}

std::optional<HeadTrackedBrirAnchorRole> roleFromId (const juce::String& id)
{
    if (id == "production") return HeadTrackedBrirAnchorRole::production;
    if (id == "validation") return HeadTrackedBrirAnchorRole::validation;
    return std::nullopt;
}

juce::String assetPath (const juce::String& anchorId, int channel)
{
    return "brir/" + anchorId
         + "/" + juce::String (HeadTrackedBrirBundle::channelIds[(size_t) channel]) + ".wav";
}

std::set<juce::String> expectedPaths (const std::vector<HeadTrackedBrirAnchor>& anchors)
{
    std::set<juce::String> paths { "bundle.json" };
    for (const auto& anchor : anchors)
        for (int channel = 0; channel < 4; ++channel)
            paths.insert (assetPath (anchor.id, channel));
    return paths;
}

bool writeMonoFloatWav (const juce::File& file,
                        double sampleRate,
                        const std::vector<float>& samples,
                        juce::String& error)
{
    if (! finite (sampleRate) || sampleRate < 8000.0 || sampleRate > 384000.0
        || std::floor (sampleRate) != sampleRate || samples.empty()
        || samples.size() > (size_t) maximumSamples)
    {
        error = "Invalid head-tracked BRIR WAV parameters.";
        return false;
    }

    for (const auto sample : samples)
        if (! std::isfinite (sample))
        {
            error = "Head-tracked BRIR contains a non-finite sample.";
            return false;
        }

    const auto dataBytes = (std::uint64_t) samples.size() * 4u;
    if (dataBytes > (std::uint64_t) std::numeric_limits<std::uint32_t>::max() - 36u)
    {
        error = "Head-tracked BRIR WAV is too large.";
        return false;
    }

    auto output = file.createOutputStream();
    if (! output)
    {
        error = "Could not stage a head-tracked BRIR WAV.";
        return false;
    }
    auto u16 = [&] (std::uint16_t x)
    { return output->writeByte ((char) x) && output->writeByte ((char) (x >> 8)); };
    auto u32 = [&] (std::uint32_t x)
    {
        for (int i = 0; i < 4; ++i)
            if (! output->writeByte ((char) (x >> (i * 8))))
                return false;
        return true;
    };
    bool ok = output->write ("RIFF", 4) && u32 ((std::uint32_t) (36u + dataBytes))
           && output->write ("WAVEfmt ", 8) && u32 (16u) && u16 (3u) && u16 (1u)
           && u32 ((std::uint32_t) sampleRate) && u32 ((std::uint32_t) sampleRate * 4u)
           && u16 (4u) && u16 (32u) && output->write ("data", 4)
           && u32 ((std::uint32_t) dataBytes);
    for (const auto sample : samples)
    {
        std::uint32_t bits = 0;
        std::memcpy (&bits, &sample, sizeof (bits));
        ok = u32 (bits) && ok;
    }
    output->flush();
    if (! ok || output->getStatus().failed())
    {
        error = "Could not write a head-tracked BRIR WAV.";
        return false;
    }
    return true;
}

bool readMonoFloatWav (const juce::MemoryBlock& data,
                       double& sampleRate,
                       std::vector<float>& samples,
                       juce::String& error)
{
    const auto* bytes = static_cast<const std::uint8_t*> (data.getData());
    const auto size = data.getSize();
    auto u16 = [&] (size_t offset)
    { return (std::uint16_t) (bytes[offset] | (bytes[offset + 1] << 8)); };
    auto u32 = [&] (size_t offset)
    {
        return (std::uint32_t) bytes[offset] | ((std::uint32_t) bytes[offset + 1] << 8)
             | ((std::uint32_t) bytes[offset + 2] << 16) | ((std::uint32_t) bytes[offset + 3] << 24);
    };
    if (size < 44 || std::memcmp (bytes, "RIFF", 4) != 0
        || u32 (4) != (std::uint32_t) (size - 8u)
        || std::memcmp (bytes + 8, "WAVE", 4) != 0
        || std::memcmp (bytes + 12, "fmt ", 4) != 0 || u32 (16) != 16u || u16 (20) != 3u
        || u16 (22) != 1u || u16 (32) != 4u || u16 (34) != 32u
        || std::memcmp (bytes + 36, "data", 4) != 0)
    {
        error = "Malformed head-tracked BRIR WAV.";
        return false;
    }
    const auto dataBytes = u32 (40);
    if (dataBytes == 0 || dataBytes % 4u != 0u || dataBytes / 4u > (std::uint32_t) maximumSamples
        || size != 44u + dataBytes)
    {
        error = "Head-tracked BRIR WAV has an unsupported sample count.";
        return false;
    }
    sampleRate = (double) u32 (24);
    if (sampleRate < 8000.0 || sampleRate > 384000.0 || u32 (28) != (std::uint32_t) sampleRate * 4u)
    {
        error = "Head-tracked BRIR WAV has an invalid sample rate.";
        return false;
    }
    samples.resize (dataBytes / 4u);
    for (size_t index = 0; index < samples.size(); ++index)
    {
        const auto bits = u32 (44u + index * 4u);
        std::memcpy (&samples[index], &bits, sizeof (bits));
        if (! std::isfinite (samples[index]))
        {
            error = "Head-tracked BRIR WAV contains a non-finite sample.";
            return false;
        }
    }
    return true;
}

bool validateAnchor (const HeadTrackedBrirAnchor& anchor,
                     head_tracking::LateralCoordinateSpace expectedCoordinateSpace,
                     double expectedRate,
                     int expectedSamples,
                     juce::String& error)
{
    if (! validAnchorId (anchor.id) || roleId (anchor.role).isEmpty()
        || ! finite (anchor.canonicalLateralPosition)
        || ! finite (anchor.rawLateralCoordinate)
        || anchor.lateralCoordinateSpace != expectedCoordinateSpace
        || ! head_tracking::isFinite (anchor.rawPose)
        || ! finite (anchor.capturedAtSeconds) || anchor.capturedAtSeconds < 0.0
        || anchor.poseSequence > (std::uint64_t) maxExactJsonInteger
        || (anchor.rawLandmarkScore.has_value()
            && ! finite (*anchor.rawLandmarkScore))
        || (anchor.fitError.has_value()
            && (! finite (*anchor.fitError) || *anchor.fitError < 0.0))
        || anchor.trackingSource.isEmpty() || anchor.trackingSource.length() > 128
        || anchor.trackingSource != anchor.trackingSource.trim()
        || anchor.brir == nullptr)
    {
        error = "Invalid head-tracked BRIR anchor metadata.";
        return false;
    }
    if (anchor.brir->getSampleRate() != expectedRate || anchor.brir->getNumSamples() != expectedSamples)
    {
        error = "Head-tracked BRIR anchors must share a sample rate and length.";
        return false;
    }
    for (int channel = 0; channel < 4; ++channel)
    {
        const auto& samples = anchor.brir->getChannel ((ResponseChannel) channel);
        const auto peak = peakAbs (samples);
        if ((int) samples.size() != expectedSamples || ! std::isfinite (peak) || peak <= 1.0e-12)
        {
            error = "Head-tracked BRIR contains a silent, malformed, or non-finite channel.";
            return false;
        }
    }
    return true;
}

bool validateBundle (const HeadTrackedBrirBundle& bundle, juce::String& error)
{
    if (! finite (bundle.sampleRate) || bundle.sampleRate < 8000.0 || bundle.sampleRate > 384000.0
        || std::floor (bundle.sampleRate) != bundle.sampleRate || bundle.numSamples <= 0
        || bundle.numSamples > maximumSamples
        || ! validCoordinateSpace (bundle.lateralCoordinateSpace)
        || ! validRawSpan (bundle.lateralCoordinateSpace, bundle.rawLateralSpan)
        || ! finite (bundle.centerRawLateralCoordinate) || ! finite (bundle.leftRawLateralDelta)
        || ! finite (bundle.observedRightRawLateralDelta)
        || ! finite (bundle.observedRightResidualNormalized)
        || (bundle.leftDirectionSign != -1 && bundle.leftDirectionSign != 1)
        || bundle.anchors.size() < minimumAnchorCount || bundle.anchors.size() > maximumAnchorCount)
    {
        error = "Invalid head-tracked BRIR bundle metadata.";
        return false;
    }
    std::set<juce::String> ids;
    int productionCount = 0;
    const HeadTrackedBrirAnchor* center = nullptr;
    const HeadTrackedBrirAnchor* left = nullptr;
    const HeadTrackedBrirAnchor* right = nullptr;
    for (size_t index = 0; index < bundle.anchors.size(); ++index)
    {
        const auto& anchor = bundle.anchors[index];
        if (! validateAnchor (anchor, bundle.lateralCoordinateSpace,
                              bundle.sampleRate, bundle.numSamples, error))
            return false;
        if (anchor.canonicalLateralPosition < -1.0
            || anchor.canonicalLateralPosition > 1.0)
        {
            error = "Head-tracked BRIR anchors must stay within the canonical lateral range [-1, +1].";
            return false;
        }
        if (! ids.insert (anchor.id).second
            || (index > 0 && anchor.canonicalLateralPosition
                              <= bundle.anchors[index - 1].canonicalLateralPosition))
        {
            error = "Head-tracked BRIR anchors must have unique IDs and strictly increasing lateral positions.";
            return false;
        }
        if (anchor.role == HeadTrackedBrirAnchorRole::production)
        {
            ++productionCount;
            if (std::abs (anchor.canonicalLateralPosition) <= 1.0e-9) center = &anchor;
            if (std::abs (anchor.canonicalLateralPosition + 1.0) <= 1.0e-9) left = &anchor;
            if (std::abs (anchor.canonicalLateralPosition - 1.0) <= 1.0e-9) right = &anchor;
        }
    }
    if (productionCount < minimumAnchorCount || center == nullptr || left == nullptr || right == nullptr)
    {
        error = "Head-tracked BRIR bundle requires production anchors at -1, 0, and +1.";
        return false;
    }

    const auto actualCenter = center->rawLateralCoordinate;
    const auto actualLeftDelta = left->rawLateralCoordinate - actualCenter;
    const auto actualRightDelta = right->rawLateralCoordinate - actualCenter;
    const auto rawTolerance = juce::jmax (1.0e-9, bundle.rawLateralSpan * 1.0e-9);
    if (std::abs (bundle.centerRawLateralCoordinate - actualCenter) > rawTolerance
        || std::abs (bundle.leftRawLateralDelta - actualLeftDelta) > rawTolerance
        || std::abs (std::abs (bundle.leftRawLateralDelta) - bundle.rawLateralSpan) > rawTolerance
        || (bundle.leftRawLateralDelta > 0.0 ? 1 : -1) != bundle.leftDirectionSign
        || std::abs (bundle.observedRightRawLateralDelta - actualRightDelta) > rawTolerance)
    {
        error = "Head-tracked BRIR lateral mapping does not match the captured coordinates.";
        return false;
    }
    const auto expectedResidual = actualRightDelta * (double) -bundle.leftDirectionSign
                                / bundle.rawLateralSpan - 1.0;
    if (std::abs (bundle.observedRightResidualNormalized - expectedResidual) > 1.0e-9)
    {
        error = "Head-tracked BRIR right-anchor residual is inconsistent.";
        return false;
    }
    if (std::abs (expectedResidual) > 0.15)
    {
        error = "Head-tracked BRIR right anchor is not symmetric with the measured left span.";
        return false;
    }

    std::vector<const HeadTrackedBrirAnchor*> captureOrder;
    captureOrder.reserve (bundle.anchors.size());
    for (size_t anchorIndex = 0; anchorIndex < bundle.anchors.size(); ++anchorIndex)
    {
        const auto& anchor = bundle.anchors[anchorIndex];
        if (anchor.trackingSource != center->trackingSource)
        {
            error = "Head-tracked BRIR anchors must use one tracker.";
            return false;
        }
        const auto expectedCanonical = (anchor.rawLateralCoordinate - actualCenter)
                                     * (double) -bundle.leftDirectionSign / bundle.rawLateralSpan;
        const auto leftSpacing = anchorIndex == 0 ? std::numeric_limits<double>::infinity()
            : anchor.canonicalLateralPosition - bundle.anchors[anchorIndex - 1].canonicalLateralPosition;
        const auto rightSpacing = anchorIndex + 1 == bundle.anchors.size() ? std::numeric_limits<double>::infinity()
            : bundle.anchors[anchorIndex + 1].canonicalLateralPosition - anchor.canonicalLateralPosition;
        const auto localSpacing = juce::jmin (leftSpacing, rightSpacing);
        const auto canonicalTolerance = juce::jmax (0.015, std::isfinite (localSpacing) ? localSpacing * 0.15 : 0.15);
        if (std::abs (anchor.canonicalLateralPosition - expectedCanonical) > canonicalTolerance)
        {
            error = "Head-tracked BRIR anchor raw coordinate does not match its canonical lateral position.";
            return false;
        }
        captureOrder.push_back (&anchor);
    }
    std::sort (captureOrder.begin(), captureOrder.end(), [] (const auto* a, const auto* b)
    { return a->poseSequence < b->poseSequence; });
    for (size_t index = 1; index < captureOrder.size(); ++index)
        if (captureOrder[index]->poseSequence == captureOrder[index - 1]->poseSequence
            || captureOrder[index]->capturedAtSeconds < captureOrder[index - 1]->capturedAtSeconds)
        {
            error = "Head-tracked BRIR anchors must have unique pose sequences and monotonic capture times.";
            return false;
        }
    return validateArchiveBudget (bundle, error);
}

juce::var poseToJson (const head_tracking::Pose6D& pose)
{
    auto value = object();
    auto& out = *asObject (value);
    out.setProperty ("xCentimetres", pose.xCentimetres);
    out.setProperty ("yCentimetres", pose.yCentimetres);
    out.setProperty ("zCentimetres", pose.zCentimetres);
    out.setProperty ("yawDegrees", pose.yawDegrees);
    out.setProperty ("pitchDegrees", pose.pitchDegrees);
    out.setProperty ("rollDegrees", pose.rollDegrees);
    return value;
}

bool poseFromJson (const juce::var& value, head_tracking::Pose6D& pose)
{
    juce::DynamicObject* objectValue = nullptr;
    return requiredObject (value, objectValue)
        && requiredNumber (*objectValue, "xCentimetres", pose.xCentimetres)
        && requiredNumber (*objectValue, "yCentimetres", pose.yCentimetres)
        && requiredNumber (*objectValue, "zCentimetres", pose.zCentimetres)
        && requiredNumber (*objectValue, "yawDegrees", pose.yawDegrees)
        && requiredNumber (*objectValue, "pitchDegrees", pose.pitchDegrees)
        && requiredNumber (*objectValue, "rollDegrees", pose.rollDegrees)
        && head_tracking::isFinite (pose);
}

juce::String buildBundleJson (const HeadTrackedBrirBundle& bundle,
                              const AssetManifest& assets)
{
    auto root = object();
    auto& out = *asObject (root);
    out.setProperty ("schema", schemaName);
    out.setProperty ("version", HeadTrackedBrirBundle::schemaVersion);
    out.setProperty ("sampleRate", bundle.sampleRate);
    out.setProperty ("numSamples", bundle.numSamples);
    juce::Array<juce::var> channelOrder;
    for (const auto channel : HeadTrackedBrirBundle::channelIds)
        channelOrder.add (channel);
    out.setProperty ("channelOrder", channelOrder);
    auto mapping = object();
    auto& mappingOut = *asObject (mapping);
    mappingOut.setProperty ("coordinateSpace", coordinateSpaceId (bundle.lateralCoordinateSpace));
    mappingOut.setProperty ("rawSpan", bundle.rawLateralSpan);
    mappingOut.setProperty ("centerRawCoordinate", bundle.centerRawLateralCoordinate);
    mappingOut.setProperty ("leftRawDelta", bundle.leftRawLateralDelta);
    mappingOut.setProperty ("leftDirectionSign", bundle.leftDirectionSign);
    mappingOut.setProperty ("observedRightRawDelta", bundle.observedRightRawLateralDelta);
    mappingOut.setProperty ("observedRightResidualNormalized", bundle.observedRightResidualNormalized);
    out.setProperty ("lateralMapping", mapping);
    juce::Array<juce::var> positions;
    for (const auto& anchor : bundle.anchors)
    {
        auto position = object();
        auto& positionOut = *asObject (position);
        positionOut.setProperty ("id", anchor.id);
        positionOut.setProperty ("role", roleId (anchor.role));
        positionOut.setProperty ("canonicalLateralPosition", anchor.canonicalLateralPosition);
        positionOut.setProperty ("rawLateralCoordinate", anchor.rawLateralCoordinate);
        positionOut.setProperty ("lateralCoordinateSpace", coordinateSpaceId (anchor.lateralCoordinateSpace));
        positionOut.setProperty ("rawPose", poseToJson (anchor.rawPose));
        positionOut.setProperty ("capturedAtSeconds", anchor.capturedAtSeconds);
        positionOut.setProperty ("poseSequence", (juce::int64) anchor.poseSequence);
        if (anchor.rawLandmarkScore.has_value())
            positionOut.setProperty ("rawLandmarkScore", *anchor.rawLandmarkScore);
        if (anchor.fitError.has_value())
            positionOut.setProperty ("fitError", *anchor.fitError);
        positionOut.setProperty ("trackingSource", anchor.trackingSource);
        positions.add (position);
    }
    out.setProperty ("positions", positions);
    juce::Array<juce::var> listedAssets;
    for (const auto& [path, asset] : assets)
    {
        auto entry = object();
        auto& entryOut = *asObject (entry);
        entryOut.setProperty ("path", path);
        entryOut.setProperty ("size", asset.size);
        entryOut.setProperty ("sha256", asset.sha256);
        listedAssets.add (entry);
    }
    out.setProperty ("assets", listedAssets);
    return juce::JSON::toString (root, true);
}

bool validateArchiveBudget (const HeadTrackedBrirBundle& bundle,
                            juce::String& error)
{
    const auto samples = (juce::int64) bundle.numSamples;
    if (samples <= 0
        || samples > (maximumEntryBytes - monoFloatWavHeaderBytes) / (juce::int64) sizeof (float))
    {
        error = "Head-tracked BRIR asset exceeds the safe archive entry budget.";
        return false;
    }

    const auto wavBytes = monoFloatWavHeaderBytes + samples * (juce::int64) sizeof (float);
    ArchiveBudget budget;
    AssetManifest manifest;
    const auto placeholderHash = juce::String::repeatedString ("0", 64);
    for (const auto& anchor : bundle.anchors)
        for (int channel = 0; channel < channelsPerAnchor; ++channel)
        {
            const auto path = assetPath (anchor.id, channel);
            if (! budget.tryAdd (wavBytes)
                || ! manifest.emplace (path, AssetManifestEntry { wavBytes, placeholderHash }).second)
            {
                error = "Head-tracked BRIR bundle exceeds the safe uncompressed archive budget.";
                return false;
            }
        }

    // SHA-256 values are fixed-width lower-case ASCII, so placeholder hashes
    // produce the exact UTF-8 byte count of the metadata that save() emits.
    const auto metadata = buildBundleJson (bundle, manifest);
    if (! budget.tryAdd ((juce::int64) metadata.getNumBytesAsUTF8()))
    {
        error = "Head-tracked BRIR bundle exceeds the safe uncompressed archive budget.";
        return false;
    }
    return true;
}

bool parseBundleJson (const juce::MemoryBlock& block,
                      const std::map<juce::String, juce::MemoryBlock>& entries,
                      HeadTrackedBrirBundle& bundle,
                      juce::String& error)
{
    const auto root = juce::JSON::parse (juce::String::fromUTF8 (
        static_cast<const char*> (block.getData()), (int) block.getSize()));
    juce::DynamicObject* objectValue = nullptr;
    juce::String schema;
    int version = 0;
    if (! requiredObject (root, objectValue) || ! requiredString (*objectValue, "schema", schema)
        || schema != schemaName || ! requiredInt (*objectValue, "version", version)
        || (version != 2 && version != HeadTrackedBrirBundle::schemaVersion)
        || ! requiredNumber (*objectValue, "sampleRate", bundle.sampleRate)
        || ! requiredInt (*objectValue, "numSamples", bundle.numSamples))
    {
        error = "Unsupported head-tracked BRIR bundle schema.";
        return false;
    }
    const auto* order = objectValue->getProperty ("channelOrder").getArray();
    if (order == nullptr || order->size() != 4)
    {
        error = "Head-tracked BRIR bundle has an invalid channel order.";
        return false;
    }
    for (int index = 0; index < 4; ++index)
        if (! (*order)[index].isString() || (*order)[index].toString() != HeadTrackedBrirBundle::channelIds[(size_t) index])
        {
            error = "Head-tracked BRIR bundle channel order must be FLL, FLR, FRL, FRR.";
            return false;
        }
    juce::DynamicObject* mapping = nullptr;
    juce::String coordinateSpace;
    if (! requiredObject (objectValue->getProperty ("lateralMapping"), mapping)
        || ! requiredString (*mapping, "coordinateSpace", coordinateSpace)
        || ! requiredNumber (*mapping, "rawSpan", bundle.rawLateralSpan)
        || ! requiredNumber (*mapping, "centerRawCoordinate", bundle.centerRawLateralCoordinate)
        || ! requiredNumber (*mapping, "leftRawDelta", bundle.leftRawLateralDelta)
        || ! requiredInt (*mapping, "leftDirectionSign", bundle.leftDirectionSign)
        || ! requiredNumber (*mapping, "observedRightRawDelta", bundle.observedRightRawLateralDelta)
        || ! requiredNumber (*mapping, "observedRightResidualNormalized", bundle.observedRightResidualNormalized))
    {
        error = "Head-tracked BRIR bundle has malformed lateral mapping metadata.";
        return false;
    }
    const auto parsedCoordinateSpace = coordinateSpaceFromId (coordinateSpace);
    if (! parsedCoordinateSpace.has_value())
    {
        error = "Head-tracked BRIR bundle uses an unsupported lateral coordinate space.";
        return false;
    }
    bundle.lateralCoordinateSpace = *parsedCoordinateSpace;
    const auto* positions = objectValue->getProperty ("positions").getArray();
    if (positions == nullptr
        || (version == 2 && positions->size() != 3)
        || (version == HeadTrackedBrirBundle::schemaVersion
            && (positions->size() < minimumAnchorCount || positions->size() > maximumAnchorCount)))
    {
        error = "Head-tracked BRIR bundle has an invalid anchor count.";
        return false;
    }
    bundle.anchors.clear();
    bundle.anchors.reserve ((size_t) positions->size());
    for (int index = 0; index < positions->size(); ++index)
    {
        juce::DynamicObject* position = nullptr;
        HeadTrackedBrirAnchor anchor;
        juce::String anchorCoordinateSpace;
        juce::String role;
        if (! requiredObject ((*positions)[index], position)
            || ! requiredString (*position, "id", anchor.id)
            || ! requiredNumber (*position, "canonicalLateralPosition", anchor.canonicalLateralPosition)
            || ! requiredNumber (*position, "rawLateralCoordinate", anchor.rawLateralCoordinate)
            || ! requiredString (*position, "lateralCoordinateSpace", anchorCoordinateSpace)
            || ! poseFromJson (position->getProperty ("rawPose"), anchor.rawPose)
            || ! requiredNumber (*position, "capturedAtSeconds", anchor.capturedAtSeconds)
            || ! requiredUint64 (*position, "poseSequence", anchor.poseSequence)
            || ! optionalNumber (*position, "rawLandmarkScore", anchor.rawLandmarkScore)
            || ! optionalNumber (*position, "fitError", anchor.fitError)
            || ! requiredString (*position, "trackingSource", anchor.trackingSource)
            || (version == HeadTrackedBrirBundle::schemaVersion
                && ! requiredString (*position, "role", role)))
        {
            error = "Head-tracked BRIR bundle has malformed anchor metadata.";
            return false;
        }
        const auto parsedAnchorCoordinateSpace = coordinateSpaceFromId (anchorCoordinateSpace);
        if (! parsedAnchorCoordinateSpace.has_value())
        {
            error = "Head-tracked BRIR anchor uses an unsupported lateral coordinate space.";
            return false;
        }
        anchor.lateralCoordinateSpace = *parsedAnchorCoordinateSpace;
        if (version == 2)
            anchor.role = HeadTrackedBrirAnchorRole::production;
        else if (const auto parsedRole = roleFromId (role); parsedRole.has_value())
            anchor.role = *parsedRole;
        else
        {
            error = "Head-tracked BRIR anchor uses an unsupported role.";
            return false;
        }
        bundle.anchors.push_back (std::move (anchor));
    }
    std::sort (bundle.anchors.begin(), bundle.anchors.end(), [] (const auto& a, const auto& b)
    { return a.canonicalLateralPosition < b.canonicalLateralPosition; });
    std::set<juce::String> anchorIds;
    for (const auto& anchor : bundle.anchors)
        if (! validAnchorId (anchor.id) || ! anchorIds.insert (anchor.id).second)
        {
            error = "Head-tracked BRIR bundle has malformed or duplicate anchor IDs.";
            return false;
        }
    const auto expectedAssetCount = (int) bundle.anchors.size() * channelsPerAnchor;
    const auto* assets = objectValue->getProperty ("assets").getArray();
    if (assets == nullptr || assets->size() != expectedAssetCount)
    {
        error = "Head-tracked BRIR bundle has an invalid BRIR asset count.";
        return false;
    }
    std::set<juce::String> listed;
    const auto expected = expectedPaths (bundle.anchors);
    if (entries.size() != expected.size())
    {
        error = "Head-tracked BRIR archive contains extra or missing entries.";
        return false;
    }
    for (const auto& value : *assets)
    {
        juce::DynamicObject* entry = nullptr;
        juce::String path, hash;
        double bytes = 0.0;
        if (! requiredObject (value, entry) || ! requiredString (*entry, "path", path)
            || ! safeArchivePath (path) || ! requiredNumber (*entry, "size", bytes)
            || bytes < 0.0 || bytes > (double) maximumEntryBytes
            || std::floor (bytes) != bytes
            || ! requiredString (*entry, "sha256", hash)
            || ! sha256Text (hash) || ! listed.insert (path).second || expected.count (path) != 1 || path == "bundle.json")
        {
            error = "Head-tracked BRIR bundle has a malformed asset manifest.";
            return false;
        }
        const auto found = entries.find (path);
        if (found == entries.end() || (juce::int64) bytes != (juce::int64) found->second.getSize()
            || juce::SHA256 (found->second.getData(), found->second.getSize()).toHexString() != hash)
        {
            error = "Head-tracked BRIR bundle asset checksum mismatch.";
            return false;
        }
    }
    if (listed.size() != expectedAssetCount)
    {
        error = "Head-tracked BRIR bundle asset manifest is incomplete.";
        return false;
    }
    for (auto& anchor : bundle.anchors)
    {
        std::array<std::vector<float>, 4> channels;
        for (int channel = 0; channel < 4; ++channel)
        {
            double sampleRate = 0.0;
            if (! readMonoFloatWav (entries.at (assetPath (anchor.id, channel)), sampleRate,
                                    channels[(size_t) channel], error)
                || sampleRate != bundle.sampleRate || (int) channels[(size_t) channel].size() != bundle.numSamples)
            {
                if (error.isEmpty())
                    error = "Head-tracked BRIR asset rate or length does not match bundle metadata.";
                return false;
            }
        }
        anchor.brir = BrirData::createFromChannels (
            "Head-tracked BRIR " + anchor.id,
            bundle.sampleRate, std::move (channels));
    }
    return validateBundle (bundle, error);
}
} // namespace

bool HeadTrackedBrirBundleSerializer::validate (const HeadTrackedBrirBundle& bundle, juce::String& error)
{
    return validateBundle (bundle, error);
}

bool HeadTrackedBrirBundleSerializer::save (const juce::File& requested,
                                             const HeadTrackedBrirBundle& bundle,
                                             juce::String& error)
{
    if (! validateBundle (bundle, error))
        return false;
    const auto target = requested.hasFileExtension (".sparcbrir") ? requested
                                                                     : requested.withFileExtension (".sparcbrir");
    if ((target.exists() && ! target.existsAsFile())
        || (! target.getParentDirectory().exists() && ! target.getParentDirectory().createDirectory()))
    {
        error = "Head-tracked BRIR target directory is unavailable.";
        return false;
    }
    const auto staging = target.getSiblingFile (target.getFileName() + ".brir-tmp").getNonexistentSibling (false);
    const auto archive = target.getSiblingFile (target.getFileName() + ".tmp").getNonexistentSibling (false);
    if (! staging.createDirectory())
    {
        error = "Could not create head-tracked BRIR staging directory.";
        return false;
    }
    auto cleanup = [&]
    {
        archive.deleteFile();
        staging.deleteRecursively();
    };
    std::map<juce::String, juce::File> assets;
    AssetManifest assetManifest;
    for (size_t position = 0; position < bundle.anchors.size(); ++position)
        for (int channel = 0; channel < 4; ++channel)
        {
            const auto path = assetPath (bundle.anchors[position].id, channel);
            const auto file = staging.getChildFile ("p" + juce::String ((int) position) + "c" + juce::String (channel) + ".wav");
            if (! writeMonoFloatWav (file, bundle.sampleRate,
                                     bundle.anchors[(size_t) position].brir->getChannel ((ResponseChannel) channel), error)
                || file.getSize() <= 0 || file.getSize() > maximumEntryBytes)
            {
                cleanup();
                if (error.isEmpty())
                    error = "Could not stage a head-tracked BRIR asset.";
                return false;
            }
            assets.emplace (path, file);
            assetManifest.emplace (path, AssetManifestEntry {
                file.getSize(), juce::SHA256 (file).toHexString() });
        }
    const auto bundleJson = buildBundleJson (bundle, assetManifest);
    const auto manifest = staging.getChildFile ("bundle.json");
    if (! manifest.replaceWithText (bundleJson) || manifest.getSize() != (juce::int64) bundleJson.getNumBytesAsUTF8())
    {
        cleanup();
        error = "Could not stage head-tracked BRIR metadata.";
        return false;
    }
    std::vector<std::pair<juce::String, juce::File>> entries;
    entries.reserve ((size_t) maximumArchiveEntryCount);
    entries.emplace_back ("bundle.json", manifest);
    for (const auto& asset : assets)
        entries.emplace_back (asset.first, asset.second);
    auto stream = archive.createOutputStream();
    if (! stream)
    {
        cleanup();
        error = "Could not create temporary head-tracked BRIR archive.";
        return false;
    }
    juce::ZipFile::Builder builder;
    for (const auto& entry : entries)
        builder.addFile (entry.second, 0, entry.first);
    const auto wrote = builder.writeToStream (*stream, nullptr);
    stream.reset();
    if (! wrote)
    {
        cleanup();
        error = "Could not write head-tracked BRIR archive.";
        return false;
    }
    const auto verified = load (archive);
    if (! verified)
    {
        cleanup();
        error = "Head-tracked BRIR verification failed: " + verified.error;
        return false;
    }
    const auto published = target.existsAsFile() ? archive.replaceFileIn (target)
                                                  : archive.moveFileTo (target);
    if (! published)
    {
        cleanup();
        error = "Could not publish verified head-tracked BRIR bundle.";
        return false;
    }
    staging.deleteRecursively();
    error.clear();
    return true;
}

HeadTrackedBrirBundleLoadResult HeadTrackedBrirBundleSerializer::load (const juce::File& source)
{
    HeadTrackedBrirBundleLoadResult result;
    if (! source.existsAsFile())
    {
        result.error = "Head-tracked BRIR bundle does not exist.";
        return result;
    }
    juce::ZipFile zip (source);
    if (zip.getNumEntries() < 1 + minimumAnchorCount * channelsPerAnchor
        || zip.getNumEntries() > maximumArchiveEntryCount)
    {
        result.error = "Head-tracked BRIR archive has an invalid entry count.";
        return result;
    }
    std::map<juce::String, juce::MemoryBlock> entries;
    ArchiveBudget budget;
    for (int index = 0; index < zip.getNumEntries(); ++index)
    {
        const auto* entry = zip.getEntry (index);
        if (entry == nullptr || ! safeArchivePath (entry->filename) || entry->isSymbolicLink
            || entry->uncompressedSize < 0 || ! budget.tryAdd (entry->uncompressedSize)
            || ! entries.emplace (entry->filename, juce::MemoryBlock()).second)
        {
            result.error = "Head-tracked BRIR archive contains unsafe, extra, or duplicate entries.";
            return result;
        }
        std::unique_ptr<juce::InputStream> input (zip.createStreamForEntry (index));
        if (! input)
        {
            result.error = "Could not extract head-tracked BRIR archive entry.";
            return result;
        }
        input->readIntoMemoryBlock (entries[entry->filename], entry->uncompressedSize);
        if ((juce::int64) entries[entry->filename].getSize() != entry->uncompressedSize)
        {
            result.error = "Could not extract head-tracked BRIR archive entry.";
            return result;
        }
    }
    if (entries.find ("bundle.json") == entries.end())
    {
        result.error = "Head-tracked BRIR archive is missing required entries.";
        return result;
    }
    auto candidate = std::make_shared<HeadTrackedBrirBundle>();
    if (! parseBundleJson (entries.at ("bundle.json"), entries, *candidate, result.error))
        return result;
    candidate->fingerprint = juce::SHA256 (entries.at ("bundle.json").getData(),
                                           entries.at ("bundle.json").getSize()).toHexString();
    result.bundle = std::move (candidate);
    return result;
}
} // namespace xtc
