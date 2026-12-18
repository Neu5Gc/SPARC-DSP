#pragma once

#include "JuceIncludes.h"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <vector>

namespace xtc::measurements
{
/** An immutable export snapshot. Alignment delay is routing metadata, and is
    deliberately not added to or otherwise baked into the FIR samples. */
struct CorrectionFilterExport
{
    std::vector<float> impulse;
    double sampleRate = 0.0;
    double alignmentDelayMs = 0.0;
    juce::String sourceLabel;
};

/** Float32 mono FIR WAV with a standard INFO comment describing its independent
    alignment delay. Finish and flush a sibling temporary file before replacing
    the destination, so validation or write failure preserves existing exports. */
inline bool exportCorrectionFilter (const CorrectionFilterExport& snapshot,
                                    const juce::File& target, juce::String& error)
{
    error.clear();
    if (snapshot.impulse.empty()
        || snapshot.impulse.size() > (std::numeric_limits<std::uint32_t>::max() - 131072u) / 4u
        || ! std::isfinite (snapshot.sampleRate) || snapshot.sampleRate < 1.0
        || snapshot.sampleRate > 1000000.0 || std::floor (snapshot.sampleRate) != snapshot.sampleRate
        || ! std::isfinite (snapshot.alignmentDelayMs) || snapshot.alignmentDelayMs < 0.0
        || ! std::all_of (snapshot.impulse.begin(), snapshot.impulse.end(),
                         [] (float sample) { return std::isfinite (sample); }))
    {
        error = "The correction FIR or sample rate is invalid.";
        return false;
    }
    if (target.isDirectory() || ! target.getParentDirectory().isDirectory())
    {
        error = "Choose a writable FIR WAV file location.";
        return false;
    }
    const auto comment = "SPARC DSP correction FIR; alignment delay "
                       + juce::String (snapshot.alignmentDelayMs, 9)
                       + " ms (not included in FIR samples); source: "
                       + snapshot.sourceLabel.substring (0, 4096);
    const auto text = comment.toUTF8();
    const auto textBytes = (std::uint32_t) text.sizeInBytes();
    const auto padding = textBytes & 1u;
    const auto listBytes = 4u + 8u + textBytes + padding;
    const auto dataBytes = (std::uint32_t) snapshot.impulse.size() * 4u;
    juce::TemporaryFile temporary (target);
    auto stream = temporary.getFile().createOutputStream();
    if (stream == nullptr || stream->failedToOpen())
    {
        error = "Could not create the temporary FIR export.";
        return false;
    }
    const auto uint32 = [&] (std::uint32_t value) { return stream->writeInt ((int) value); };
    auto written = stream->write ("RIFF", 4) && uint32 (4u + 24u + 12u + 8u + listBytes + 8u + dataBytes)
                && stream->write ("WAVEfmt ", 8) && uint32 (16u)
                && stream->writeShort (3) && stream->writeShort (1)
                && uint32 ((std::uint32_t) snapshot.sampleRate)
                && uint32 ((std::uint32_t) snapshot.sampleRate * 4u)
                && stream->writeShort (4) && stream->writeShort (32)
                && stream->write ("fact", 4) && uint32 (4u) && uint32 ((std::uint32_t) snapshot.impulse.size())
                && stream->write ("LIST", 4) && uint32 (listBytes) && stream->write ("INFOICMT", 8)
                && uint32 (textBytes) && stream->write (text.getAddress(), textBytes);
    if (padding != 0) written = written && stream->writeByte (0);
    written = written && stream->write ("data", 4) && uint32 (dataBytes);
    for (const auto sample : snapshot.impulse)
        written = written && stream->writeFloat (sample);
    stream->flush();
    written = written && stream->getStatus().wasOk();
    stream.reset();
    if (! written)
    {
        error = "Could not finish the FIR export; the previous file was preserved.";
        return false;
    }
    if (! temporary.getFile().replaceFileIn (target))
    {
        error = "Could not replace the FIR WAV. Close any application using that file and try again.";
        return false;
    }
    return true;
}
} // namespace xtc::measurements
