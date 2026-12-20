#include "XtcFilterWavExport.h"
#include "Xtc/Processing/FdrpCentreDesign.h"

#include <cstring>
#include <limits>

namespace xtc
{
namespace
{
constexpr std::array<FilterPath, 4> wavPaths {
    FilterPath::speakerLeftFromLeft,
    FilterPath::speakerRightFromLeft,
    FilterPath::speakerLeftFromRight,
    FilterPath::speakerRightFromRight
};
constexpr int blockSize = 4096;

bool validExport (const DesignedFilterSet& filters)
{
    // Keep a standard RIFF WAV within its 32-bit size limit, including the
    // small metadata/header overhead. isValid checks all four lengths/taps.
    constexpr auto maximumTaps = (std::numeric_limits<std::uint32_t>::max() - 65536u) / 16u;
    return filters.isValid() && filters.sampleRate == 48000.0
        && static_cast<std::uint32_t> (filters.filterLength) <= maximumTaps
        && filters.fftSize >= 0 && filters.matrixFilterLength >= 0
        && filters.designDelaySamples >= 0 && filters.matrixLatencySamples >= 0
        && (! filters.hasRecommendedXtcInputGain || std::isfinite (filters.recommendedXtcInputGainDb))
        && (filters.staticVariant == StaticFilterVariant::none
            || filters.staticVariant == StaticFilterVariant::publicStatic);
}

bool verifyTemporaryWav (const juce::File& file, const DesignedFilterSet& filters,
                          juce::WavAudioFormat& wav)
{
    auto input = file.createInputStream();
    std::unique_ptr<juce::AudioFormatReader> reader;
    if (input != nullptr)
        reader.reset (wav.createReaderFor (input.release(), true));
    if (reader == nullptr || reader->numChannels != 4 || reader->sampleRate != 48000.0
        || reader->bitsPerSample != 32 || ! reader->usesFloatingPointData
        || reader->lengthInSamples != filters.filterLength)
        return false;

    juce::AudioBuffer<float> block (4, juce::jmin (blockSize, filters.filterLength));
    for (int offset = 0; offset < filters.filterLength;)
    {
        const auto count = juce::jmin (block.getNumSamples(), filters.filterLength - offset);
        if (! reader->read (block.getArrayOfWritePointers(), 4, offset, count))
            return false;
        for (size_t channel = 0; channel < wavPaths.size(); ++channel)
        {
            const auto* expected = filters.impulseResponses[static_cast<size_t> (wavPaths[channel])].data() + offset;
            if (std::memcmp (block.getReadPointer (static_cast<int> (channel)), expected,
                             static_cast<size_t> (count) * sizeof (float)) != 0)
                return false;
        }
        offset += count;
    }
    return true;
}
} // namespace

bool exportXtcFilterWav (const juce::File& target, const DesignedFilterSet& filters,
                         juce::String& error)
{
    error.clear();
    if(filters.generatorSettings.monoCorrection!=generation::MonoCorrectionMode::off)
    {error="Nonlinear mono correction is not a four-channel FIR. Save the Project, or generate with mono correction Off before WAV export.";return false;}
    if(!isFdrpCentrePlaybackSupported(filters))
    {error="Unapproved centre artifact cannot be exported.";return false;}
    if (! validExport (filters))
    {
        error = "The XTC export needs four equal, nonempty, finite FIRs at 48000 Hz with valid filter metadata.";
        return false;
    }
    if (target == juce::File() || target.isDirectory() || ! target.getParentDirectory().isDirectory())
    {
        error = "Choose a writable XTC WAV file location in an existing directory.";
        return false;
    }

    const juce::TemporaryFile temporary (target);
    auto fileStream = temporary.getFile().createOutputStream();
    auto* streamStatus = fileStream.get();
    if (fileStream == nullptr || fileStream->failedToOpen())
    {
        error = "Could not create the temporary XTC WAV; the previous export was preserved.";
        return false;
    }
    std::unique_ptr<juce::OutputStream> stream (std::move (fileStream));
    juce::WavAudioFormat wav;
    auto writer = wav.createWriterFor (stream, juce::AudioFormatWriterOptions{}
        .withSampleRate (48000.0)
        .withChannelLayout (juce::AudioChannelSet::discreteChannels (4))
        .withBitsPerSample (32)
        .withSampleFormat (juce::AudioFormatWriterOptions::SampleFormat::floatingPoint)
        .withMetadata (juce::WavAudioFormat::riffInfoComment,
            "SPARC DSP XTC FIR; FLL, FLR, FRL, FRR; Input L -> Speaker L, Input L -> Speaker R, "
            "Input R -> Speaker L, Input R -> Speaker R; exact coefficients, no gain or trim applied."));
    if (writer == nullptr || ! writer->isFloatingPoint())
    {
        error = "Could not create the float32 XTC WAV writer; the previous export was preserved.";
        return false;
    }

    for (int offset = 0; offset < filters.filterLength;)
    {
        const auto count = juce::jmin (blockSize, filters.filterLength - offset);
        std::array<const float*, 5> channels {};
        for (size_t channel = 0; channel < wavPaths.size(); ++channel)
            channels[channel] = filters.impulseResponses[static_cast<size_t> (wavPaths[channel])].data() + offset;
        if (! writer->writeFromFloatArrays (channels.data(), 4, count))
        {
            error = "Writing the XTC WAV failed; the previous export was preserved.";
            return false;
        }
        offset += count;
    }
    if (! writer->flush())
    {
        error = "Finalising the XTC WAV failed; the previous export was preserved.";
        return false;
    }
    streamStatus->flush();
    if (streamStatus->getStatus().failed())
    {
        error = "Flushing the XTC WAV failed; the previous export was preserved.";
        return false;
    }
    writer.reset();

    if (! verifyTemporaryWav (temporary.getFile(), filters, wav))
    {
        error = "The completed XTC WAV did not verify; the previous export was preserved.";
        return false;
    }
    if (! temporary.getFile().replaceFileIn (target))
    {
        error = "Could not replace the XTC WAV. Close applications using that file and try again; the previous export was preserved.";
        return false;
    }
    return true;
}
} // namespace xtc
