#pragma once

#include "JuceIncludes.h"

#include <array>
#include <memory>
#include <span>
#include <vector>

namespace xtc
{
enum class ResponseChannel
{
    leftSpeakerToLeftEar = 0,
    leftSpeakerToRightEar,
    rightSpeakerToLeftEar,
    rightSpeakerToRightEar
};

struct BrirLoadResult
{
    std::shared_ptr<class BrirData> data;
    juce::String error;

    explicit operator bool() const noexcept
    {
        return data != nullptr;
    }
};

class BrirData
{
public:
    static BrirLoadResult loadFromFile (const juce::File&, juce::AudioFormatManager&);
    static std::shared_ptr<BrirData> createFromChannels (juce::String sourceName,
                                                                double sampleRate,
                                                                std::array<std::vector<float>, 4> channels);

    double getSampleRate() const noexcept;
    int getNumSamples() const noexcept;
    const juce::File& getSourceFile() const noexcept;
    const std::vector<float>& getChannel (ResponseChannel) const noexcept;
    // Validated acquisition reference only; never inferred from a response peak.
    // -1 means no timing provenance; zero explicitly retains the original origin.
    // Raw channel samples stay intact.
    int getValidatedDesignAdvanceSamples() const noexcept;
    juce::String describe() const;
    bool saveToWavFile (const juce::File&, juce::AudioFormatManager&, juce::String& error) const;

private:
    juce::File sourceFile;
    juce::String sourceName;
    double sampleRate = 0.0;
    std::array<std::vector<float>, 4> channels;
    int validatedDesignAdvanceSamples = -1;
};

// JUCE can zero-fill short reads even when the advertised WAV frame count is intact.
bool hasCompleteMeasurementPayload (const juce::File&);

// Shared BRIR and microphone export. Publish only after exact float32 readback.
bool saveMeasurementWav (const juce::File&, double sampleRate,
                         std::span<const std::vector<float>> channels, juce::String& error);

// Bounded provenance for exact float32 Project staging; contains per-path hashes
// and is revalidated on import. Empty when no acquisition reference was accepted.
juce::String brirDesignTimingMetadata (const BrirData&);
} // namespace xtc
