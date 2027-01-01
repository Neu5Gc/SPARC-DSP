#include "BrirData.h"
#include "Spatialization/SweepResponseManifest.h"
#include <juce_cryptography/juce_cryptography.h>
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#undef near
#undef far

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <string>

namespace xtc
{
namespace
{
constexpr auto maximumBrirImportFrames = juce::int64 { 8 * 1024 * 1024 };
// JUCE's WAV decoder uses a 5760-byte temporary frame buffer. 1024
// channels at the WAV 32-bit maximum keep each accepted frame below it.
constexpr auto maximumBrirImportSourceChannels = 1024u;
constexpr auto timingMarker = "\nSPARC-design-timing:";

juce::Array<juce::var> pathHashes (const BrirData& data)
{
    juce::Array<juce::var> hashes;
    for (int path = 0; path < 4; ++path)
    {
        const auto& x = data.getChannel ((ResponseChannel) path);
        hashes.add (juce::SHA256 (x.data(), x.size() * sizeof (float)).toHexString());
    }
    return hashes;
}

// Conservative noise-only prefix test. A quiet first arrival, not a later
// dominant reflection, bounds any advance. Ambiguity retains the original origin.
int safeAcquisitionAdvance (const BrirData& data, int origin)
{
    const auto rate = data.getSampleRate();
    const auto length = data.getNumSamples();
    const auto guard = (int) std::ceil (rate * 0.002);
    if (origin <= guard || origin >= length)
        return 0;
    const auto noiseCount = std::min (origin / 8, std::max (1, (int) std::round (rate * 0.001)));
    if (noiseCount < 8) return 0;
    auto advance = origin - guard;
    for (int path = 0; path < 4; ++path)
    {
        const auto& x = data.getChannel ((ResponseChannel) path);
        double noise = 0.0, total = 0.0;
        for (int i = 0; i < length; ++i)
        {
            const auto energy = (double) x[(size_t) i] * x[(size_t) i];
            total += energy;
            if (i < noiseCount) noise += energy;
        }
        if (total <= 0.0 || ! std::isfinite (total)) return 0;
        const auto threshold = 8.0 * std::sqrt (noise / noiseCount);
        int first = noiseCount;
        while (first < length && std::abs ((double) x[(size_t) first]) <= threshold) ++first;
        if (first == length) return 0;
        advance = std::min (advance, first - guard);
        if (advance <= 0) return 0;
    }
    // Removed samples must remain consistent with the measured early noise floor.
    // Do not set a fixed fraction of the later direct/reflected signal energy:
    // ordinary -80 dB measurement noise is valid acquisition preroll.
    for (int path = 0; path < 4; ++path)
    {
        const auto& x = data.getChannel ((ResponseChannel) path);
        double before = 0.0, noise = 0.0;
        for (int i = 0; i < length; ++i)
        {
            const auto energy = (double) x[(size_t) i] * x[(size_t) i];
            if (i < noiseCount) noise += energy;
            if (i < advance) before += energy;
        }
        if (before / advance > 4.0 * noise / noiseCount) return 0;
    }
    return advance;
}

int projectTimingAdvance (const BrirData& data, const juce::String& comment)
{
    const auto marker = comment.indexOf (timingMarker);
    if (marker < 0) return -1;
    if (comment.length() > 8192) return 0;
    const auto json = juce::JSON::parse (comment.substring (marker + (int) std::strlen (timingMarker)));
    if (json["format"].toString() != "SPARC-BRIR-design-timing-v1"
        || ! json["advanceSamples"].isInt() || ! json["samples"].isInt()
        || (int) json["samples"] != data.getNumSamples()
        || (double) json["sampleRate"] != data.getSampleRate()) return 0;
    const auto* hashes = json["pathSha256"].getArray();
    if (hashes == nullptr || *hashes != pathHashes (data)) return 0;
    const auto advance = (int) json["advanceSamples"];
    if (advance == 0) return 0;
    if (advance < 0 || advance >= data.getNumSamples()) return 0;
    const auto origin = advance + (int) std::ceil (data.getSampleRate() * 0.002);
    return safeAcquisitionAdvance (data, origin) >= advance ? advance : 0;
}

// The WAV decoder zero-fills short reads. Check the declared RIFF and
// chunk bounds on the decoder's own stream before allocating sample buffers.
bool hasCompleteWaveChunks (juce::InputStream& stream, juce::int64 frameBytes)
{
    char header[12];
    if (! stream.setPosition (0) || stream.read (header, 12) != 12)
        return false;
    if (std::memcmp (header, "RF64", 4) == 0)
        return true; // ds64 sizes are handled separately by the RF64 decoder.
    if (std::memcmp (header, "RIFF", 4) != 0 || std::memcmp (header + 8, "WAVE", 4) != 0)
        return false;

    const auto end = juce::int64 { 8 } + juce::ByteOrder::littleEndianInt (header + 4);
    if (end > stream.getTotalLength() || frameBytes <= 0)
        return false;

    bool foundData = false;
    for (juce::int64 offset = 12; offset < end;)
    {
        if (end - offset < 8 || ! stream.setPosition (offset) || stream.read (header, 8) != 8)
            return false;
        const juce::int64 bytes = juce::ByteOrder::littleEndianInt (header + 4);
        offset += 8 + bytes + (bytes & 1); // odd-sized chunks have a pad byte
        if (offset > end)
            return false;
        if (std::memcmp (header, "data", 4) == 0)
        {
            if (bytes % frameBytes != 0)
                return false;
            foundData = true;
        }
    }
    return foundData;
}

bool hasSafeBrirImportLayout (juce::int64 frames, unsigned int sourceChannels) noexcept
{
    return sourceChannels >= 4
        && sourceChannels <= maximumBrirImportSourceChannels
        && frames > 0 && frames <= maximumBrirImportFrames;
}

bool channelsHaveConsistentSampleCount (const std::array<std::vector<float>, 4>& channels, int expectedSampleCount)
{
    if (expectedSampleCount <= 0)
        return false;

    for (const auto& channel : channels)
        if ((int) channel.size() != expectedSampleCount)
            return false;

    return true;
}

bool channelsContainOnlyFiniteSamples (const std::array<std::vector<float>, 4>& channels)
{
    for (const auto& channel : channels)
        for (const auto sample : channel)
            if (! std::isfinite (sample))
                return false;

    return true;
}

} // namespace

BrirLoadResult BrirData::loadFromFile (const juce::File& file, juce::AudioFormatManager& formatManager)
{
    BrirLoadResult result;

    if (! file.existsAsFile())
    {
        result.error = "Measurement file does not exist.";
        return result;
    }

    std::unique_ptr<juce::AudioFormatReader> reader (formatManager.createReaderFor (file));

    if (reader == nullptr)
    {
        result.error = "JUCE could not open the measurement file.";
        return result;
    }

    if (! std::isfinite (reader->sampleRate) || reader->sampleRate < 8000.0 || reader->sampleRate > 768000.0)
    {
        result.error = "Measurement sample rate must be between 8 and 768 kHz.";
        return result;
    }

    if (reader->numChannels < 4)
    {
        result.error = "The measurement file must contain at least 4 channels.";
        return result;
    }

    if (! hasSafeBrirImportLayout (reader->lengthInSamples,
                                   reader->numChannels))
    {
        result.error = "The measurement file has an invalid or unsupported layout.";
        return result;
    }
    if (reader->getFormatName() == juce::WavAudioFormat().getFormatName())
    {
        const auto frameBytes = (juce::int64) reader->numChannels * reader->bitsPerSample / 8;
        if (reader->input == nullptr || ! hasCompleteWaveChunks (*reader->input, frameBytes))
        {
            result.error = "The measurement WAV is truncated or has invalid chunk sizes.";
            return result;
        }
    }
    std::array<int, 4> sourceChannels { 0, 1, 2, 3 };
    spatial::SweepResponseMap mapping;
    const auto sidecarFile = file.getSiblingFile ("layout-response.json");
    if (sidecarFile.existsAsFile() && sidecarFile.getSize() > 1024 * 1024)
    { result.error = "The neighboring layout-response.json is too large to verify safely."; return result; }
    const auto manifest = sidecarFile.existsAsFile() && sidecarFile.getSize() <= 1024 * 1024
        ? juce::JSON::parse (sidecarFile) : juce::var();
    if (sidecarFile.existsAsFile() && ! manifest.isObject())
    { result.error = "The neighboring layout-response.json cannot be verified."; return result; }
    // A neighboring manifest for a different WAV is not this recording's map.
    const bool declaredMap = manifest["wavFile"].toString() == file.getFileName();
    if (declaredMap)
    {
        if (! spatial::readSweepResponseMap (file, true, mapping, result.error)) return result;
        const auto find = [&] (const char* id)
        { return std::find_if (mapping.directions.begin(), mapping.directions.end(),
                              [id] (const auto& d) { return d.id == id; }); };
        const auto left = find ("FL"), right = find ("FR");
        if (left == mapping.directions.end() || right == mapping.directions.end())
        { result.error = "Physical XTC requires declared FL and FR ear pairs."; return result; }
        sourceChannels = { left->left, left->right, right->left, right->right };
    }

    auto measurement = std::make_shared<BrirData>();
    measurement->sourceFile = file;
    measurement->sourceName = file.getFileName();
    measurement->sampleRate = reader->sampleRate;
    const auto comment = reader->metadataValues.getValue(juce::WavAudioFormat::riffInfoComment, {});
    measurement->preEq = comment == "SPARC:pre-eq:v1"
        || (comment.startsWith("SPARC DSP Project BRIR;") && comment.contains(" SPARC:pre-eq:v1"));
    for (auto& channel : measurement->channels) channel.resize ((size_t) reader->lengthInSamples);
    // Bounded scratch regardless of recording length; unused source channels
    // never acquire full-length buffers. Declared exports are limited to 64ch.
    juce::AudioBuffer<float> block (declaredMap ? (int) reader->numChannels : 4, 4096);
    float peak = 0.0f;
    for (int offset = 0; offset < (int) reader->lengthInSamples; offset += 4096)
    {
        const auto count = std::min (4096, (int) reader->lengthInSamples - offset);
        if (! reader->read (&block, 0, count, offset, true, true))
        { result.error = "JUCE could not read the measurement samples."; return result; }
        for (int channel = 0; channel < 4; ++channel)
        {
            const auto* input = block.getReadPointer (sourceChannels[(size_t) channel]);
            auto& destination = measurement->channels[(size_t) channel];
            for (int sample = 0; sample < count; ++sample)
            {
                const auto value = input[sample];
                if (! std::isfinite (value))
                { result.error = "The measurement file contains non-finite samples."; return result; }
                peak = std::max (peak, std::abs (value));
                destination[(size_t) (offset + sample)] = value;
            }
        }
    }
    if (peak <= 1.0e-12f)
    { result.error = "The measurement file contains no usable impulse energy."; return result; }

    if (declaredMap)
    {
        measurement->validatedDesignAdvanceSamples = 0;
        const auto origin = manifest["commonReferenceOriginSample"];
        const auto pre = manifest["responsePreSamples"];
        if (origin.isInt() && pre.isInt() && (int) origin == (int) pre
            && manifest["responseSamples"].isInt()
            && (int) manifest["responseSamples"] == measurement->getNumSamples())
        {
            // Recovery sets this acquisition origin for known and estimated clocks.
            // It is not a propagation estimate: cap at origin minus guard, and at
            // every earlier detectable arrival. Ear geometry was validated above.
            measurement->validatedDesignAdvanceSamples = safeAcquisitionAdvance (*measurement, (int) origin);
        }
    }
    else
        measurement->validatedDesignAdvanceSamples = projectTimingAdvance (
            *measurement, reader->metadataValues.getValue (juce::WavAudioFormat::riffInfoComment, {}));

    result.data = measurement;
    return result;
}

std::shared_ptr<BrirData> BrirData::createFromChannels (juce::String name,
                                                                      double rate,
                                                                      std::array<std::vector<float>, 4> channelData)
{
    auto measurement = std::make_shared<BrirData>();
    measurement->sourceName = std::move (name);
    measurement->sampleRate = rate;
    measurement->channels = std::move (channelData);
    return measurement;
}

double BrirData::getSampleRate() const noexcept
{
    return sampleRate;
}

int BrirData::getNumSamples() const noexcept
{
    return static_cast<int> (channels[0].size());
}

const juce::File& BrirData::getSourceFile() const noexcept
{
    return sourceFile;
}

const std::vector<float>& BrirData::getChannel (ResponseChannel channel) const noexcept
{
    return channels[(size_t) channel];
}

int BrirData::getValidatedDesignAdvanceSamples() const noexcept
{
    return validatedDesignAdvanceSamples;
}

juce::String brirDesignTimingMetadata (const BrirData& data)
{
    if (data.getValidatedDesignAdvanceSamples() < 0) return {};
    auto* object = new juce::DynamicObject();
    object->setProperty ("format", "SPARC-BRIR-design-timing-v1");
    object->setProperty ("advanceSamples", data.getValidatedDesignAdvanceSamples());
    object->setProperty ("sampleRate", data.getSampleRate());
    object->setProperty ("samples", data.getNumSamples());
    object->setProperty ("pathSha256", pathHashes (data));
    return juce::String (timingMarker) + juce::JSON::toString (juce::var (object), true);
}

juce::String BrirData::describe() const
{
    if (! std::isfinite (sampleRate) || sampleRate <= 0.0)
        return "No measurement loaded.";

    const auto displayName = sourceName.isNotEmpty() ? sourceName
                                                     : sourceFile.getFileName();

    return "Loaded: " + displayName
         + " | " + juce::String (sampleRate, 1) + " Hz"
         + " | " + juce::String (getNumSamples()) + " samples"
         + " | channel order: FLL, FLR, FRL, FRR";
}

bool BrirData::saveToWavFile (const juce::File& file,
                                     juce::AudioFormatManager& formatManager,
                                     juce::String& error) const
{
    juce::ignoreUnused (formatManager);

    const auto sampleCount = getNumSamples();
    if (! std::isfinite (sampleRate) || sampleRate <= 0.0 || sampleCount <= 0)
    {
        error = "There is no measurement data to export.";
        return false;
    }

    if (! channelsHaveConsistentSampleCount (channels, sampleCount))
    {
        error = "BRIR channel lengths do not match; export was stopped to avoid writing a corrupt measurement.";
        return false;
    }

    if (! channelsContainOnlyFiniteSamples (channels))
    {
        error = "BRIR contains non-finite samples; export was stopped to avoid writing a corrupt measurement.";
        return false;
    }

    auto targetFile = file;
    if (! targetFile.hasFileExtension (".wav"))
        targetFile = targetFile.getSiblingFile (targetFile.getFileNameWithoutExtension() + ".wav");

    if (! targetFile.getParentDirectory().exists() && ! targetFile.getParentDirectory().createDirectory())
    {
        error = "The output directory could not be created.";
        return false;
    }

    if (targetFile.exists() && ! targetFile.existsAsFile())
    {
        error = "The output path is not a regular file.";
        return false;
    }

    // Keep the old export intact until a closed, readable replacement has been
    // verified. A same-directory temporary also keeps publication on one volume.
    const juce::TemporaryFile temporary (targetFile);
    auto fileStream = temporary.getFile().createOutputStream();
    auto* streamStatus = fileStream.get();
    std::unique_ptr<juce::OutputStream> outputStream (std::move (fileStream));
    if (outputStream != nullptr)
    {
        juce::WavAudioFormat wavFormat;
        auto writer = wavFormat.createWriterFor (outputStream,
                                                 juce::AudioFormatWriterOptions{}
                                                     .withSampleRate (sampleRate)
                                                     .withNumChannels (4)
                                                     .withBitsPerSample (24)
                                                     .withMetadataValues (preEq
                                                         ? std::unordered_map<juce::String,juce::String>{{juce::WavAudioFormat::riffInfoComment,"SPARC:pre-eq:v1"}}
                                                         : std::unordered_map<juce::String,juce::String>{}));

        if (writer == nullptr)
        {
            error = "JUCE could not create the WAV writer.";
            return false;
        }

        juce::AudioBuffer<float> buffer (4, sampleCount);

        for (int channel = 0; channel < 4; ++channel)
            buffer.copyFrom (channel, 0, channels[(size_t) channel].data(), sampleCount);

        if (! writer->writeFromAudioSampleBuffer (buffer, 0, buffer.getNumSamples())
            || ! writer->flush())
        {
            error = "Writing the WAV file failed.";
            return false;
        }
        streamStatus->flush();
        if (streamStatus->getStatus().failed())
        {
            error = "Flushing the WAV file failed.";
            return false;
        }
        writer.reset();

        // Reopen after the writer has finalized its header and closed the file.
        // Use WAV directly so callers need not register a reader in their manager.
        auto inputStream = temporary.getFile().createInputStream();
        std::unique_ptr<juce::AudioFormatReader> reader;
        if (inputStream != nullptr)
            reader.reset (wavFormat.createReaderFor (inputStream.release(), true));
        if (reader == nullptr || reader->numChannels != 4
            || reader->lengthInSamples != sampleCount || reader->bitsPerSample != 24
            || std::abs (reader->sampleRate - sampleRate) >= 0.5)
        {
            error = "The temporary WAV could not be verified; the existing export was preserved.";
            return false;
        }
        constexpr int verificationBlockSize = 4096;
        constexpr float pcm24Tolerance = 2.0f / 8388608.0f;
        juce::AudioBuffer<float> verification (4, juce::jmin (verificationBlockSize, sampleCount));
        for (int offset = 0; offset < sampleCount;)
        {
            const auto count = juce::jmin (verification.getNumSamples(), sampleCount - offset);
            if (! reader->read (&verification, 0, count, offset, true, true))
            {
                error = "The temporary WAV could not be read completely; the existing export was preserved.";
                return false;
            }
            for (int channel = 0; channel < 4; ++channel)
                for (int sample = 0; sample < count; ++sample)
                {
                    const auto value = verification.getSample (channel, sample);
                    const auto expected = juce::jlimit (-1.0f, 1.0f,
                        channels[(size_t) channel][(size_t) (offset + sample)]);
                    if (! std::isfinite (value) || std::abs (value - expected) > pcm24Tolerance)
                    {
                        error = "The temporary WAV samples did not verify; the existing export was preserved.";
                        return false;
                    }
                }
            offset += count;
        }
        reader.reset();

#if JUCE_WINDOWS
        // Same-directory rename only. Never delete the old export before replacement.
        if (! ::MoveFileExW (temporary.getFile().getFullPathName().toWideCharPointer(),
                             targetFile.getFullPathName().toWideCharPointer(),
                             MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
        {
            const auto code = ::GetLastError();
            error = "WAV rename failed (Windows " + juce::String (int (code)) + ").";
            return false;
        }
#else
        if (! temporary.getFile().replaceFileIn (targetFile))
        {
            error = "The verified WAV could not replace the output file; the existing export was preserved.";
            return false;
        }
#endif

        error.clear();
        return true;
    }

    error = "The output file could not be created.";
    return false;
}
} // namespace xtc
