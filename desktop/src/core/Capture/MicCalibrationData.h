#pragma once

#include "Brir/BrirConditioning.h"
#include "JuceIncludes.h"

#include <array>
#include <memory>
#include <vector>

namespace xtc
{
struct MicCalibrationLoadResult
{
    std::shared_ptr<class MicCalibrationData> data;
    juce::String error;

    explicit operator bool() const noexcept
    {
        return data != nullptr;
    }
};

struct MicCalibrationCompensation
{
    bool valid = false;
    double sampleRate = 0.0;
    std::array<float, 2> gainLinear { 1.0f, 1.0f };
    juce::String error;
    std::array<int, 2> sampleShift { 0, 0 };
};

class MicCalibrationData
{
public:
    static MicCalibrationLoadResult loadFromFile (const juce::File&, juce::AudioFormatManager&);
    static std::shared_ptr<MicCalibrationData> createFromChannels (juce::String sourceName,
                                                                   double sampleRate,
                                                                   std::array<std::vector<float>, 2> channels);

    double getSampleRate() const noexcept;
    int getNumSamples() const noexcept;
    const juce::File& getSourceFile() const noexcept;
    const std::vector<float>& getChannel (int channelIndex) const noexcept;
    juce::String describe() const;
    bool saveToWavFile (const juce::File&, juce::AudioFormatManager&, juce::String& error) const;

private:
    juce::File sourceFile;
    juce::String sourceName;
    double sampleRate = 0.0;
    std::array<std::vector<float>, 2> channels;
};

MicCalibrationCompensation deriveMicCalibrationCompensation (const MicCalibrationData&);
bool applyMicCalibrationCompensation (std::array<std::vector<float>, 2>& channels,
                                      const MicCalibrationCompensation&);
} // namespace xtc
