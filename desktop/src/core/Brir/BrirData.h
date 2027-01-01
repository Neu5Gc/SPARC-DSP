#pragma once

#include "JuceIncludes.h"

#include <array>
#include <memory>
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

    bool isPreEq() const noexcept { return preEq; }
    std::shared_ptr<BrirData> taggedPreEq(bool raw) const
    {
        auto copy = std::make_shared<BrirData>(*this);
        copy->preEq = raw;
        return copy;
    }
    std::shared_ptr<BrirData> withOutputEq(std::array<std::vector<float>,4> paths) const
    {
        auto result=createFromChannels("BRIR + digital EQ",sampleRate,std::move(paths));
        // The chain is causal. Keep the acquisition reference, never
        // independently align ear peaks after filtering.
        result->validatedDesignAdvanceSamples=validatedDesignAdvanceSamples;
        return result;
    }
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
    bool preEq = false;
    int validatedDesignAdvanceSamples = -1;
};

// Bounded provenance for exact float32 Project staging; contains per-path hashes
// and is revalidated on import. Empty when no acquisition reference was accepted.
juce::String brirDesignTimingMetadata (const BrirData&);
} // namespace xtc
