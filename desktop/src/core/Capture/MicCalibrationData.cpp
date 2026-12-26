#include "MicCalibrationData.h"

#include <cmath>

namespace xtc
{
namespace
{
constexpr float maxGainDb = 12.0f;
constexpr int calibrationWindowRadiusSamples = 128;
constexpr double maximumCorrectionSeconds = 5.0;

bool hasIsolatedPeak (const std::vector<float>& samples, int peak)
{
    // The calibration signal is an impulse. Estimate the floor outside the direct burst.
    const auto radius = juce::jmin (calibrationWindowRadiusSamples, (int) samples.size() / 8);
    double energy = 0.0;
    int count = 0;
    for (int i = 0; i < (int) samples.size(); ++i)
        if (std::abs (i - peak) > radius)
        {
            const auto x = (double) samples[(size_t) i];
            energy += x * x;
            ++count;
        }
    const auto value = (double) samples[(size_t) peak];
    return value != 0.0 && count > 0 && value * value >= 100.0 * energy / count;
}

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
        result.error = juce::String::fromUTF8 ("마이크 L/R 보정 파일을 찾을 수 없습니다.");
        return result;
    }

    if (! hasCompleteMeasurementPayload (file))
    {
        result.error = juce::String::fromUTF8 ("보정 파일이 불완전합니다. 원본을 다시 복사하세요.");
        return result;
    }
    std::unique_ptr<juce::AudioFormatReader> reader (formatManager.createReaderFor (file));

    if (reader == nullptr)
    {
        result.error = juce::String::fromUTF8 ("마이크 L/R 보정 파일을 열 수 없습니다. 지원하는 오디오 파일인지 확인하세요.");
        return result;
    }

    if (! std::isfinite (reader->sampleRate) || reader->sampleRate <= 0.0)
    {
        result.error = juce::String::fromUTF8 ("마이크 L/R 보정 파일의 샘플레이트가 올바르지 않습니다.");
        return result;
    }

    if (reader->lengthInSamples <= 0 || reader->lengthInSamples > 1920000
        || reader->lengthInSamples > maximumCorrectionSeconds * reader->sampleRate)
    {
        result.error = juce::String::fromUTF8 ("5초 이내의 마이크 L/R 보정 응답 파일을 선택하세요.");
        return result;
    }

    if (reader->numChannels != 2)
    {
        result.error = juce::String::fromUTF8 ("마이크 L/R 보정용 2채널 WAV를 선택하세요.");
        return result;
    }

    juce::AudioBuffer<float> buffer ((int) reader->numChannels, (int) reader->lengthInSamples);
    if (! reader->read (&buffer, 0, buffer.getNumSamples(), 0, true, true))
    {
        result.error = juce::String::fromUTF8 ("마이크 L/R 보정 파일을 끝까지 읽지 못했습니다. 원본을 다시 복사하세요.");
        return result;
    }

    if (! bufferFirstChannelsContainOnlyFiniteSamples (buffer, 2))
    {
        result.error = juce::String::fromUTF8 ("마이크 L/R 보정 파일에 잘못된 샘플 값이 있습니다.");
        return result;
    }

    if (bufferFirstChannelsPeakAbs (buffer, 2) <= 1.0e-12f)
    {
        result.error = juce::String::fromUTF8 ("마이크 L/R 보정 파일에 소리가 없습니다.");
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

    const auto correction = deriveMicCalibrationCompensation (*calibration);
    if (! correction.valid)
    {
        result.error = correction.error;
        return result;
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

    return saveMeasurementWav (file, sampleRate, channels, error);
}

MicCalibrationCompensation deriveMicCalibrationCompensation (const MicCalibrationData& calibration)
{
    MicCalibrationCompensation compensation;
    compensation.sampleRate = calibration.getSampleRate();
    compensation.error = juce::String::fromUTF8 ("마이크 보정 응답을 확인하고 다시 측정하세요.");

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

    for (const auto ear : { 0, 1 })
    {
        if (! hasIsolatedPeak (calibration.getChannel (ear), ear == 0 ? peakLeft : peakRight))
        {
            compensation.error = juce::String::fromUTF8 (ear == 0
                ? "왼쪽 마이크의 직접음이 약합니다. 연결과 입력 레벨을 확인하세요."
                : "오른쪽 마이크의 직접음이 약합니다. 연결과 입력 레벨을 확인하세요.");
            return compensation;
        }
    }
    if (rmsLeft <= 0.0f || rmsRight <= 0.0f)
        return compensation;
    const auto leftGainDb = 10.0 * std::log10 ((double) rmsRight / rmsLeft);
    if (std::abs (leftGainDb) >= maxGainDb)
    {
        compensation.error = juce::String::fromUTF8 (leftGainDb > 0.0
            ? "왼쪽 마이크 레벨이 너무 낮습니다. 양쪽 게인을 맞추고 다시 측정하세요."
            : "오른쪽 마이크 레벨이 너무 낮습니다. 양쪽 게인을 맞추고 다시 측정하세요.");
        return compensation;
    }
    if (std::abs (peakLeft - peakRight) > 0.001 * compensation.sampleRate)
    {
        compensation.error = juce::String::fromUTF8 ("마이크 간 도착 시간 차이가 큽니다. 두 마이크를 나란히 두고 다시 측정하세요.");
        return compensation;
    }
    const auto rightGainDb = -leftGainDb;
    compensation.error.clear();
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
