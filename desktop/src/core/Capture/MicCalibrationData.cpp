#include "MicCalibrationData.h"

#include <cmath>
#include <limits>

namespace xtc
{
namespace
{
constexpr float minGainDb = -12.0f;
constexpr float maxGainDb = 12.0f;
constexpr int calibrationWindowRadiusSamples = 128;
constexpr double epsilon = 1.0e-9;

float computeWindowRms (const std::vector<float>& samples, int centerSample, int radiusSamples)
{
    if (samples.empty())
        return 0.0f;

    const auto startSample = juce::jmax (0, centerSample - radiusSamples);
    const auto endSample = juce::jmin ((int) samples.size(), centerSample + radiusSamples + 1);
    double sumSquares = 0.0;
    int count = 0;

    for (int sample = startSample; sample < endSample; ++sample)
    {
        const auto value = samples[(size_t) sample];

        if (! std::isfinite (value))
            continue;

        sumSquares += (double) value * (double) value;
        ++count;
    }

    return count > 0 ? (float) std::sqrt (sumSquares / (double) count) : 0.0f;
}

std::vector<float> applyShift (const std::vector<float>& input, int shiftSamples)
{
    if (shiftSamples == 0 || input.empty())
        return input;

    std::vector<float> output (input.size(), 0.0f);

    for (int sample = 0; sample < (int) input.size(); ++sample)
    {
        const auto targetSample = sample + shiftSamples;

        if (juce::isPositiveAndBelow (targetSample, (int) output.size()))
            output[(size_t) targetSample] = input[(size_t) sample];
    }

    return output;
}

bool channelsHaveConsistentSampleCount (const std::array<std::vector<float>, 2>& channels, int expectedSampleCount)
{
    if (expectedSampleCount <= 0)
        return false;

    for (const auto& channel : channels)
        if ((int) channel.size() != expectedSampleCount)
            return false;

    return true;
}

bool channelsContainOnlyFiniteSamples (const std::array<std::vector<float>, 2>& channels)
{
    for (const auto& channel : channels)
        for (const auto sample : channel)
            if (! std::isfinite (sample))
                return false;

    return true;
}

bool bufferFirstChannelsContainOnlyFiniteSamples (const juce::AudioBuffer<float>& buffer, int channelCount)
{
    for (int channel = 0; channel < channelCount; ++channel)
    {
        const auto* samples = buffer.getReadPointer (channel);
        for (int sample = 0; sample < buffer.getNumSamples(); ++sample)
            if (! std::isfinite (samples[sample]))
                return false;
    }

    return true;
}

float bufferFirstChannelsPeakAbs (const juce::AudioBuffer<float>& buffer, int channelCount)
{
    auto peak = 0.0f;

    for (int channel = 0; channel < channelCount; ++channel)
    {
        const auto* samples = buffer.getReadPointer (channel);
        for (int sample = 0; sample < buffer.getNumSamples(); ++sample)
            peak = juce::jmax (peak, std::abs (samples[sample]));
    }

    return peak;
}

bool compensationLooksUsable (const MicCalibrationCompensation& compensation, int sampleCount)
{
    if (! compensation.valid || ! std::isfinite (compensation.sampleRate) || compensation.sampleRate <= 0.0)
        return false;

    for (int channel = 0; channel < 2; ++channel)
    {
        const auto gain = compensation.gainLinear[(size_t) channel];
        const auto shift = compensation.sampleShift[(size_t) channel];

        if (! std::isfinite (gain) || gain <= 0.0f)
            return false;

        if (sampleCount > 0 && std::abs (shift) >= sampleCount)
            return false;
    }

    return true;
}
}

MicCalibrationLoadResult MicCalibrationData::loadFromFile (const juce::File& file,
                                                           juce::AudioFormatManager& formatManager)
{
    MicCalibrationLoadResult result;

    if (! file.existsAsFile())
    {
        result.error = "Mic calibration file does not exist.";
        return result;
    }

    std::unique_ptr<juce::AudioFormatReader> reader (formatManager.createReaderFor (file));

    if (reader == nullptr)
    {
        result.error = "JUCE could not open the mic calibration file.";
        return result;
    }

    if (! std::isfinite (reader->sampleRate) || reader->sampleRate <= 0.0)
    {
        result.error = "The mic calibration file has an invalid sample rate.";
        return result;
    }

    if (reader->lengthInSamples <= 0 || reader->lengthInSamples > (juce::int64) std::numeric_limits<int>::max())
    {
        result.error = "The mic calibration file has an invalid or unsupported sample count.";
        return result;
    }

    if (reader->numChannels < 2)
    {
        result.error = "The mic calibration file must contain at least 2 channels.";
        return result;
    }

    juce::AudioBuffer<float> buffer ((int) reader->numChannels, (int) reader->lengthInSamples);
    if (! reader->read (&buffer, 0, buffer.getNumSamples(), 0, true, true))
    {
        result.error = "JUCE could not read the mic calibration samples.";
        return result;
    }

    if (! bufferFirstChannelsContainOnlyFiniteSamples (buffer, 2))
    {
        result.error = "The mic calibration file contains non-finite samples.";
        return result;
    }

    if (bufferFirstChannelsPeakAbs (buffer, 2) <= 1.0e-12f)
    {
        result.error = "The mic calibration file contains no usable impulse energy.";
        return result;
    }

    auto calibration = std::make_shared<MicCalibrationData>();
    calibration->sourceFile = file;
    calibration->sourceName = file.getFileName();
    calibration->sampleRate = reader->sampleRate;

    for (int channel = 0; channel < 2; ++channel)
    {
        auto& destination = calibration->channels[(size_t) channel];
        destination.resize ((size_t) buffer.getNumSamples());
        std::copy_n (buffer.getReadPointer (channel), buffer.getNumSamples(), destination.begin());
    }

    result.data = calibration;
    return result;
}

std::shared_ptr<MicCalibrationData> MicCalibrationData::createFromChannels (juce::String name,
                                                                            double rate,
                                                                            std::array<std::vector<float>, 2> channelData)
{
    auto calibration = std::make_shared<MicCalibrationData>();
    calibration->sourceName = std::move (name);
    calibration->sampleRate = rate;
    calibration->channels = std::move (channelData);
    return calibration;
}

double MicCalibrationData::getSampleRate() const noexcept
{
    return sampleRate;
}

int MicCalibrationData::getNumSamples() const noexcept
{
    return static_cast<int> (channels[0].size());
}

const juce::File& MicCalibrationData::getSourceFile() const noexcept
{
    return sourceFile;
}

const std::vector<float>& MicCalibrationData::getChannel (int channelIndex) const noexcept
{
    return channels[(size_t) juce::jlimit (0, 1, channelIndex)];
}

juce::String MicCalibrationData::describe() const
{
    if (! std::isfinite (sampleRate) || sampleRate <= 0.0)
        return "No mic calibration loaded.";

    const auto displayName = sourceName.isNotEmpty() ? sourceName : sourceFile.getFileName();
    return "Loaded mic calibration: " + displayName
         + " | " + juce::String (sampleRate, 1) + " Hz"
         + " | " + juce::String (getNumSamples()) + " samples"
         + " | channel order: Mic L, Mic R";
}

bool MicCalibrationData::saveToWavFile (const juce::File& file,
                                        juce::AudioFormatManager& formatManager,
                                        juce::String& error) const
{
    juce::ignoreUnused (formatManager);

    const auto sampleCount = getNumSamples();
    if (! std::isfinite (sampleRate) || sampleRate <= 0.0 || sampleCount <= 0)
    {
        error = "There is no mic calibration data to export.";
        return false;
    }

    if (! channelsHaveConsistentSampleCount (channels, sampleCount))
    {
        error = "Mic calibration channel lengths do not match; export was stopped to avoid writing a corrupt calibration.";
        return false;
    }

    if (! channelsContainOnlyFiniteSamples (channels))
    {
        error = "Mic calibration contains non-finite samples; export was stopped to avoid writing a corrupt calibration.";
        return false;
    }

    auto targetFile = file;
    if (! targetFile.hasFileExtension (".wav"))
        targetFile = targetFile.getSiblingFile (targetFile.getFileNameWithoutExtension() + ".wav");

    if (! targetFile.getParentDirectory().exists() && ! targetFile.getParentDirectory().createDirectory())
    {
        error = "The mic calibration output directory could not be created.";
        return false;
    }

    if (targetFile.existsAsFile() && ! targetFile.deleteFile())
    {
        error = "The existing mic calibration output file could not be replaced.";
        return false;
    }

    std::unique_ptr<juce::OutputStream> outputStream (targetFile.createOutputStream().release());
    if (outputStream != nullptr)
    {
        juce::WavAudioFormat wavFormat;
        auto writer = wavFormat.createWriterFor (outputStream,
                                                 juce::AudioFormatWriterOptions{}
                                                     .withSampleRate (sampleRate)
                                                     .withNumChannels (2)
                                                     .withBitsPerSample (24));

        if (writer == nullptr)
        {
            error = "JUCE could not create the WAV writer.";
            return false;
        }

        juce::AudioBuffer<float> buffer (2, sampleCount);

        for (int channel = 0; channel < 2; ++channel)
            buffer.copyFrom (channel, 0, channels[(size_t) channel].data(), sampleCount);

        if (! writer->writeFromAudioSampleBuffer (buffer, 0, buffer.getNumSamples()))
        {
            error = "Writing the mic calibration WAV file failed.";
            return false;
        }

        return true;
    }

    error = "The mic calibration output file could not be created.";
    return false;
}

MicCalibrationCompensation deriveMicCalibrationCompensation (const MicCalibrationData& calibration)
{
    MicCalibrationCompensation compensation;
    compensation.sampleRate = calibration.getSampleRate();

    if (! std::isfinite (calibration.getSampleRate()) || calibration.getSampleRate() <= 0.0 || calibration.getNumSamples() <= 0)
        return compensation;

    const auto& left = calibration.getChannel (0);
    const auto& right = calibration.getChannel (1);

    if ((int) right.size() != calibration.getNumSamples())
        return compensation;

    if (! channelsContainOnlyFiniteSamples ({ left, right }))
        return compensation;

    const auto peakLeft = findPeakIndex (left);
    const auto peakRight = findPeakIndex (right);
    const auto targetPeak = (int) std::round ((double) (peakLeft + peakRight) * 0.5);
    const auto rmsLeft = computeWindowRms (left, peakLeft, calibrationWindowRadiusSamples);
    const auto rmsRight = computeWindowRms (right, peakRight, calibrationWindowRadiusSamples);

    if (rmsLeft <= 0.0f || rmsRight <= 0.0f)
        return compensation;

    const auto targetRms = std::sqrt ((double) rmsLeft * (double) rmsRight);
    const auto leftGainDb = juce::jlimit ((double) minGainDb,
                                          (double) maxGainDb,
                                          (double) juce::Decibels::gainToDecibels ((float) (targetRms / juce::jmax ((double) rmsLeft, epsilon))));
    const auto rightGainDb = juce::jlimit ((double) minGainDb,
                                           (double) maxGainDb,
                                           (double) juce::Decibels::gainToDecibels ((float) (targetRms / juce::jmax ((double) rmsRight, epsilon))));

    compensation.valid = true;
    compensation.gainLinear[0] = juce::Decibels::decibelsToGain ((float) leftGainDb);
    compensation.gainLinear[1] = juce::Decibels::decibelsToGain ((float) rightGainDb);
    compensation.sampleShift[0] = targetPeak - peakLeft;
    compensation.sampleShift[1] = targetPeak - peakRight;
    return compensation;
}

bool applyMicCalibrationCompensation (std::array<std::vector<float>, 2>& channels,
                                      const MicCalibrationCompensation& compensation)
{
    const auto sampleCount = (int) channels[0].size();

    if (! channelsHaveConsistentSampleCount (channels, sampleCount)
        || ! channelsContainOnlyFiniteSamples (channels)
        || ! compensationLooksUsable (compensation, sampleCount))
    {
        return false;
    }

    auto correctedChannels = channels;

    for (int channel = 0; channel < 2; ++channel)
    {
        auto corrected = applyShift (correctedChannels[(size_t) channel], compensation.sampleShift[(size_t) channel]);
        auto& destination = correctedChannels[(size_t) channel];
        destination = std::move (corrected);

        const auto gain = compensation.gainLinear[(size_t) channel];
        for (auto& sample : destination)
            sample *= gain;
    }

    if (! channelsHaveConsistentSampleCount (correctedChannels, sampleCount)
        || ! channelsContainOnlyFiniteSamples (correctedChannels))
    {
        return false;
    }

    channels = std::move (correctedChannels);
    return true;
}
} // namespace xtc
