#include "BrirProjectWav.h"

#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>

namespace xtc
{
namespace
{
constexpr std::array<ResponseChannel, 4> sourcePaths {
    ResponseChannel::leftSpeakerToLeftEar,
    ResponseChannel::leftSpeakerToRightEar,
    ResponseChannel::rightSpeakerToLeftEar,
    ResponseChannel::rightSpeakerToRightEar
};
constexpr int blockSize = 4096;
constexpr auto bytesPerFrame = std::uint32_t { 4 * sizeof (float) };

bool validSource (const BrirData& source)
{
    const auto rate = source.getSampleRate();
    // JUCE writes nAvgBytesPerSec by converting a double to int, so reject
    // rates that would overflow that conversion even though WAV uses uint32.
    constexpr auto maximumRate = static_cast<std::uint32_t> (std::numeric_limits<int>::max()) / bytesPerFrame;
    if (! std::isfinite (rate) || rate <= 0.0 || std::floor (rate) != rate
        || rate > static_cast<double> (maximumRate))
        return false;

    const auto frames = source.getChannel (sourcePaths[0]).size();
    // A standard RIFF header has 32-bit sizes. Reserve more than the small
    // WAV/INFO header, and validate before narrowing to JUCE's int block APIs.
    constexpr auto maximumFrames = (std::numeric_limits<std::uint32_t>::max() - 65536u) / bytesPerFrame;
    if (frames == 0 || frames > maximumFrames
        || frames > static_cast<size_t> (std::numeric_limits<int>::max()))
        return false;
    for (const auto path : sourcePaths)
    {
        const auto& samples = source.getChannel (path);
        if (samples.size() != frames)
            return false;
        for (const auto value : samples)
            if (! std::isfinite (value))
                return false;
    }
    return true;
}

bool verifyTemporaryWav (const juce::File& file, const BrirData& source,
                          juce::WavAudioFormat& wav)
{
    auto input = file.createInputStream();
    std::unique_ptr<juce::AudioFormatReader> reader;
    if (input != nullptr)
        reader.reset (wav.createReaderFor (input.release(), true));
    const auto frames = source.getNumSamples();
    if (reader == nullptr || reader->numChannels != 4
        || reader->sampleRate != source.getSampleRate() || reader->bitsPerSample != 32
        || ! reader->usesFloatingPointData || reader->lengthInSamples != frames)
        return false;

    juce::AudioBuffer<float> block (4, juce::jmin (blockSize, frames));
    for (int offset = 0; offset < frames;)
    {
        const auto count = juce::jmin (block.getNumSamples(), frames - offset);
        if (! reader->read (block.getArrayOfWritePointers(), 4, offset, count))
            return false;
        for (size_t channel = 0; channel < sourcePaths.size(); ++channel)
            if (std::memcmp (block.getReadPointer (static_cast<int> (channel)),
                             source.getChannel (sourcePaths[channel]).data() + offset,
                             static_cast<size_t> (count) * sizeof (float)) != 0)
                return false;
        offset += count;
    }
    return true;
}
} // namespace

bool saveBrirProjectWav (const juce::File& target, const BrirData& source,
                         juce::String& error)
{
    error.clear();
    if (! validSource (source))
    {
        error = "Project BRIR storage needs four equal, nonempty, finite channels and a valid whole-Hz WAV sample rate and length.";
        return false;
    }
    if (target == juce::File() || target.isDirectory() || ! target.getParentDirectory().isDirectory())
    {
        error = "Choose a Project BRIR WAV file location in an existing directory.";
        return false;
    }

    const juce::TemporaryFile temporary (target);
    auto fileStream = temporary.getFile().createOutputStream();
    auto* streamStatus = fileStream.get();
    if (fileStream == nullptr || fileStream->failedToOpen())
    {
        error = "Could not create the temporary Project BRIR WAV; the previous target was preserved.";
        return false;
    }
    std::unique_ptr<juce::OutputStream> stream (std::move (fileStream));
    juce::WavAudioFormat wav;
    auto writer = wav.createWriterFor (stream, juce::AudioFormatWriterOptions{}
        .withSampleRate (source.getSampleRate())
        .withChannelLayout (juce::AudioChannelSet::discreteChannels (4))
        .withBitsPerSample (32)
        .withSampleFormat (juce::AudioFormatWriterOptions::SampleFormat::floatingPoint)
        .withMetadata (juce::WavAudioFormat::riffInfoComment,
            juce::String ("SPARC DSP Project BRIR; FLL, FLR, FRL, FRR; Speaker L -> Ear L, Speaker L -> Ear R, "
                         "Speaker R -> Ear L, Speaker R -> Ear R; exact in-memory source samples, no gain or trim applied.")
                + (source.isPreEq() ? " SPARC:pre-eq:v1" : "") + brirDesignTimingMetadata (source)));
    if (writer == nullptr || ! writer->isFloatingPoint())
    {
        error = "Could not create the float32 Project BRIR WAV writer; the previous target was preserved.";
        return false;
    }

    const auto frames = source.getNumSamples();
    for (int offset = 0; offset < frames;)
    {
        const auto count = juce::jmin (blockSize, frames - offset);
        std::array<const float*, 5> channels {};
        for (size_t channel = 0; channel < sourcePaths.size(); ++channel)
            channels[channel] = source.getChannel (sourcePaths[channel]).data() + offset;
        if (! writer->writeFromFloatArrays (channels.data(), 4, count))
        {
            error = "Writing the Project BRIR WAV failed; the previous target was preserved.";
            return false;
        }
        offset += count;
    }
    if (! writer->flush())
    {
        error = "Finalising the Project BRIR WAV failed; the previous target was preserved.";
        return false;
    }
    streamStatus->flush();
    if (streamStatus->getStatus().failed())
    {
        error = "Flushing the Project BRIR WAV failed; the previous target was preserved.";
        return false;
    }
    writer.reset();

    if (! verifyTemporaryWav (temporary.getFile(), source, wav))
    {
        error = "The completed Project BRIR WAV did not verify; the previous target was preserved.";
        return false;
    }
    if (! temporary.getFile().replaceFileIn (target))
    {
        error = "Could not replace the Project BRIR WAV. Close applications using that file and try again; the previous target was preserved.";
        return false;
    }
    return true;
}
} // namespace xtc
