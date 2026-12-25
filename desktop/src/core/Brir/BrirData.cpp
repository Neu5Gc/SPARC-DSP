#include "BrirData.h"
#include "Spatialization/SweepResponseManifest.h"
#include <juce_cryptography/juce_cryptography.h>
#if JUCE_WINDOWS
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#undef near
#undef far
#endif

#include <algorithm>
#include <cmath>
#include <cstring>
#include <cstdint>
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

bool hasSafeBrirImportLayout (juce::int64 frames, unsigned int sourceChannels) noexcept
{
    return sourceChannels >= 4
        && sourceChannels <= maximumBrirImportSourceChannels
        && frames > 0 && frames <= maximumBrirImportFrames;
}

bool channelsHaveConsistentSampleCount (std::span<const std::vector<float>> channels, int expectedSampleCount)
{
    if (expectedSampleCount <= 0)
        return false;

    for (const auto& channel : channels)
        if ((int) channel.size() != expectedSampleCount)
            return false;

    return true;
}

bool channelsContainOnlyFiniteSamples (std::span<const std::vector<float>> channels)
{
    for (const auto& channel : channels)
        for (const auto sample : channel)
            if (! std::isfinite (sample))
                return false;

    return true;
}

} // namespace

bool hasCompleteMeasurementPayload (const juce::File& file)
{
    juce::FileInputStream input (file);
    char id[4];
    if (! input.openedOk() || input.read (id, 4) != 4)
        return false;
    if (std::memcmp (id, "RIFF", 4) != 0)
        return true; // Other containers are validated by their own readers.
    const auto length = input.getTotalLength();
    // Judge the samples by the real file length. Some recorders leave the outer size wrong.
    input.readInt();
    if (input.read (id, 4) != 4 || std::memcmp (id, "WAVE", 4) != 0)
        return false;
    while (input.getPosition() + 8 <= length && input.read (id, 4) == 4)
    {
        const auto bytes = (juce::int64) (std::uint32_t) input.readInt();
        if (bytes > length - input.getPosition())
            return false;
        if (std::memcmp (id, "data", 4) == 0)
            return bytes > 0;
        if (! input.setPosition (input.getPosition() + bytes + (bytes & 1)))
            return false;
    }
    return false;
}

BrirLoadResult BrirData::loadFromFile (const juce::File& file, juce::AudioFormatManager& formatManager)
{
    BrirLoadResult result;

    if (! file.existsAsFile())
    {
        result.error = juce::String::fromUTF8 ("측정 파일을 찾을 수 없습니다.");
        return result;
    }

    if (! hasCompleteMeasurementPayload (file))
    {
        result.error = juce::String::fromUTF8 ("WAV 데이터가 불완전합니다. 원본 파일을 다시 복사하세요.");
        return result;
    }

    std::unique_ptr<juce::AudioFormatReader> reader (formatManager.createReaderFor (file));

    if (reader == nullptr)
    {
        result.error = juce::String::fromUTF8 ("측정 파일을 열 수 없습니다. 지원하는 오디오 파일인지 확인하세요.");
        return result;
    }

    if (! std::isfinite (reader->sampleRate) || reader->sampleRate <= 0.0)
    {
        result.error = juce::String::fromUTF8 ("측정 파일의 샘플레이트가 올바르지 않습니다.");
        return result;
    }

    if (reader->numChannels < 4)
    {
        result.error = juce::String::fromUTF8 ("채널이 4개 이상인 측정 파일이 필요합니다.");
        return result;
    }

    if (! hasSafeBrirImportLayout (reader->lengthInSamples,
                                   reader->numChannels))
    {
        result.error = juce::String::fromUTF8 ("측정 파일의 길이나 채널 수를 지원하지 않습니다.");
        return result;
    }
    std::array<int, 4> sourceChannels { 0, 1, 2, 3 };
    spatial::SweepResponseMap mapping;
    const auto sidecarFile = file.getSiblingFile ("layout-response.json");
    if (sidecarFile.existsAsFile() && sidecarFile.getSize() > 1024 * 1024)
    { result.error = juce::String::fromUTF8 ("같은 폴더의 layout-response.json이 너무 커서 확인할 수 없습니다."); return result; }
    const auto manifest = sidecarFile.existsAsFile() && sidecarFile.getSize() <= 1024 * 1024
        ? juce::JSON::parse (sidecarFile) : juce::var();
    if (sidecarFile.existsAsFile() && ! manifest.isObject())
    { result.error = juce::String::fromUTF8 ("같은 폴더의 layout-response.json을 읽을 수 없습니다. 측정 WAV와 함께 다시 복사하세요."); return result; }
    // A neighboring manifest for a different WAV is not this recording's map.
    const bool declaredMap = manifest["wavFile"].toString() == file.getFileName();
    if (! declaredMap && reader->metadataValues.getValue (juce::WavAudioFormat::riffInfoComment, {})
                              .startsWith ("SPARC DSP layout responses;"))
    {
        result.error = juce::String::fromUTF8 ("채널 순서를 확인할 수 없습니다. 원래 이름의 WAV와 layout-response.json을 같은 폴더에 두세요.");
        return result;
    }
    if (declaredMap)
    {
        if (! spatial::readSweepResponseMap (file, true, mapping, result.error)) return result;
        const auto find = [&] (const char* id)
        { return std::find_if (mapping.directions.begin(), mapping.directions.end(),
                              [id] (const auto& d) { return d.id == id; }); };
        const auto left = find ("FL"), right = find ("FR");
        if (left == mapping.directions.end() || right == mapping.directions.end())
        { result.error = juce::String::fromUTF8 ("측정 파일에 FL과 FR의 양 귀 응답이 모두 있어야 합니다."); return result; }
        sourceChannels = { left->left, left->right, right->left, right->right };
    }

    auto measurement = std::make_shared<BrirData>();
    measurement->sourceFile = file;
    measurement->sourceName = file.getFileName();
    measurement->sampleRate = reader->sampleRate;
    for (auto& channel : measurement->channels) channel.resize ((size_t) reader->lengthInSamples);
    // Bounded scratch regardless of recording length; unused source channels
    // never acquire full-length buffers. Declared exports are limited to 64ch.
    juce::AudioBuffer<float> block (declaredMap ? (int) reader->numChannels : 4, 4096);
    float peak = 0.0f;
    for (int offset = 0; offset < (int) reader->lengthInSamples; offset += 4096)
    {
        const auto count = std::min (4096, (int) reader->lengthInSamples - offset);
        if (! reader->read (&block, 0, count, offset, true, true))
        { result.error = juce::String::fromUTF8 ("측정 파일을 끝까지 읽지 못했습니다. 원본 파일을 다시 복사하세요."); return result; }
        for (int channel = 0; channel < 4; ++channel)
        {
            const auto* input = block.getReadPointer (sourceChannels[(size_t) channel]);
            auto& destination = measurement->channels[(size_t) channel];
            for (int sample = 0; sample < count; ++sample)
            {
                const auto value = input[sample];
                if (! std::isfinite (value))
                { result.error = juce::String::fromUTF8 ("측정 파일에 잘못된 샘플 값이 있습니다. 다시 측정하거나 다른 파일을 고르세요."); return result; }
                peak = std::max (peak, std::abs (value));
                destination[(size_t) (offset + sample)] = value;
            }
        }
    }
    if (peak <= 1.0e-12f)
    { result.error = juce::String::fromUTF8 ("측정 파일에 소리가 없습니다. 다른 파일을 고르세요."); return result; }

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

    return saveMeasurementWav (file, sampleRate, channels, error);
}

bool saveMeasurementWav (const juce::File& file, double sampleRate,
                         std::span<const std::vector<float>> channels, juce::String& error)
{
    if ((channels.size() != 2 && channels.size() != 4)
        || ! std::isfinite (sampleRate) || sampleRate <= 0.0
        || sampleRate > std::numeric_limits<int>::max() / (sizeof (float) * channels.size())
        || std::floor (sampleRate) != sampleRate
        || channels.front().size() > (size_t) maximumBrirImportFrames
        || ! channelsHaveConsistentSampleCount (channels, (int) channels.front().size())
        || ! channelsContainOnlyFiniteSamples (channels))
    {
        error = juce::String::fromUTF8 ("저장할 수 없는 측정값입니다. 채널 길이와 샘플레이트를 확인하세요.");
        return false;
    }
    const auto sampleCount = (int) channels.front().size();
    const auto channelCount = (int) channels.size();

    auto targetFile = file;
    if (! targetFile.hasFileExtension (".wav"))
        targetFile = targetFile.getSiblingFile (targetFile.getFileNameWithoutExtension() + ".wav");

    if (! targetFile.getParentDirectory().exists() && ! targetFile.getParentDirectory().createDirectory())
    {
        error = juce::String::fromUTF8 ("저장할 폴더를 만들 수 없습니다. 다른 위치에 저장하세요.");
        return false;
    }

    if (targetFile.exists() && ! targetFile.existsAsFile())
    {
        error = juce::String::fromUTF8 ("같은 이름의 폴더가 있습니다. 다른 이름으로 저장하세요.");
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
                                                     .withNumChannels (channelCount)
                                                     .withBitsPerSample (32)
                                                     .withSampleFormat (juce::AudioFormatWriterOptions::SampleFormat::floatingPoint));

        if (writer == nullptr || ! writer->isFloatingPoint())
        {
            error = juce::String::fromUTF8 ("이 형식의 WAV를 만들 수 없습니다.");
            return false;
        }

        juce::AudioBuffer<float> buffer (channelCount, sampleCount);

        for (int channel = 0; channel < channelCount; ++channel)
            buffer.copyFrom (channel, 0, channels[(size_t) channel].data(), sampleCount);

        if (! writer->writeFromAudioSampleBuffer (buffer, 0, buffer.getNumSamples())
            || ! writer->flush())
        {
            error = juce::String::fromUTF8 ("WAV를 쓰지 못했습니다. 디스크의 남은 공간을 확인하세요.");
            return false;
        }
        streamStatus->flush();
        if (streamStatus->getStatus().failed())
        {
            error = juce::String::fromUTF8 ("WAV를 쓰지 못했습니다. 디스크의 남은 공간을 확인하세요.");
            return false;
        }
        writer.reset();

        // Reopen after the writer has finalized its header and closed the file.
        // Use WAV directly so callers need not register a reader in their manager.
        auto inputStream = temporary.getFile().createInputStream();
        std::unique_ptr<juce::AudioFormatReader> reader;
        if (inputStream != nullptr)
            reader.reset (wavFormat.createReaderFor (inputStream.release(), true));
        if (reader == nullptr || reader->numChannels != (unsigned) channelCount || ! reader->usesFloatingPointData
            || reader->lengthInSamples != sampleCount || reader->bitsPerSample != 32
            || std::abs (reader->sampleRate - sampleRate) >= 0.5)
        {
            error = juce::String::fromUTF8 ("저장한 WAV를 확인하지 못했습니다. 기존 파일은 그대로입니다.");
            return false;
        }
        constexpr int verificationBlockSize = 4096;
        juce::AudioBuffer<float> verification (channelCount, juce::jmin (verificationBlockSize, sampleCount));
        for (int offset = 0; offset < sampleCount;)
        {
            const auto count = juce::jmin (verification.getNumSamples(), sampleCount - offset);
            if (! reader->read (&verification, 0, count, offset, true, true))
            {
                error = juce::String::fromUTF8 ("저장한 WAV를 끝까지 읽지 못했습니다. 기존 파일은 그대로입니다.");
                return false;
            }
            for (int channel = 0; channel < channelCount; ++channel)
                if (std::memcmp (verification.getReadPointer (channel),
                                 channels[(size_t) channel].data() + offset,
                                 (size_t) count * sizeof (float)) != 0)
                {
                    error = juce::String::fromUTF8 ("저장한 WAV가 원본과 다릅니다. 다른 위치에 다시 저장하세요.");
                    return false;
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
            error = juce::String::fromUTF8 ("WAV 파일 이름을 바꾸지 못했습니다. (Windows ") + juce::String (int (code)) + ").";
            return false;
        }
#else
        if (! temporary.getFile().replaceFileIn (targetFile))
        {
            error = juce::String::fromUTF8 ("기존 WAV를 새 파일로 바꾸지 못했습니다. 기존 파일은 그대로입니다.");
            return false;
        }
#endif

        error.clear();
        return true;
    }

    error = juce::String::fromUTF8 ("파일을 만들 수 없습니다. 저장 위치의 쓰기 권한을 확인하세요.");
    return false;
}
} // namespace xtc
