#include "BrirItdAlignment.h"

#include "Brir/BrirConditioning.h"
#include "Dsp/FractionalDelay.h"

#include <cmath>

namespace xtc
{
namespace
{
constexpr double minimumPlausibleCrossItdUs = -250.0;
constexpr double maximumPlausibleCrossItdUs = 1400.0;
constexpr double weakCrossWarningDb = -55.0;
constexpr double minimumExpectedDirectWindowRelativeDb = -40.0;
constexpr double earliestCrossCandidateRelativeDb = -30.0;
constexpr double suspiciousExpectedDirectWindowRelativeDb = -6.0;

struct PeakInfo
{
    int sample = 0;
    float absValue = 0.0f;
    bool valid = false;
};

PeakInfo findPeakInRange (const std::vector<float>& samples, int startSample, int endSample)
{
    PeakInfo result;
    if (samples.empty())
        return result;

    const auto start = juce::jmax (0, startSample);
    const auto end = juce::jmin ((int) samples.size() - 1, endSample);
    if (end < start)
        return result;

    for (int index = start; index <= end; ++index)
    {
        const auto sample = samples[(size_t) index];
        if (! std::isfinite (sample))
            continue;

        const auto magnitude = std::abs (sample);
        if (magnitude > result.absValue)
        {
            result.absValue = magnitude;
            result.sample = index;
            result.valid = true;
        }
    }

    return result;
}

PeakInfo findPeak (const std::vector<float>& samples)
{
    return findPeakInRange (samples, 0, (int) samples.size() - 1);
}

PeakInfo findEarliestLocalPeakInRangeAbove (const std::vector<float>& samples,
                                            int startSample,
                                            int endSample,
                                            float minimumAbs)
{
    PeakInfo result;
    if (samples.empty() || minimumAbs <= 0.0f)
        return result;

    const auto start = juce::jlimit (0, (int) samples.size() - 1, startSample);
    const auto end = juce::jlimit (0, (int) samples.size() - 1, endSample);
    if (end < start)
        return result;

    for (int index = start; index <= end; ++index)
    {
        const auto sample = samples[(size_t) index];
        if (! std::isfinite (sample))
            continue;

        const auto magnitude = std::abs (sample);
        if (magnitude < minimumAbs)
            continue;

        const auto previousMagnitude = index > 0 && std::isfinite (samples[(size_t) (index - 1)])
            ? std::abs (samples[(size_t) (index - 1)])
            : 0.0f;
        const auto nextMagnitude = index + 1 < (int) samples.size() && std::isfinite (samples[(size_t) (index + 1)])
            ? std::abs (samples[(size_t) (index + 1)])
            : 0.0f;

        if (magnitude >= previousMagnitude && magnitude >= nextMagnitude)
        {
            result.sample = index;
            result.absValue = magnitude;
            result.valid = true;
            return result;
        }
    }

    return result;
}

PeakInfo findDirectPeak (const std::vector<float>& samples,
                         const BrirItdAnalysisOptions& options,
                         bool& usedExpectedWindow)
{
    usedExpectedWindow = false;

    if (options.expectedDirectPeakSample >= 0)
    {
        const auto radius = juce::jmax (0, options.directPeakSearchRadiusSamples);
        const auto globalPeak = findPeak (samples);
        const auto centre = options.expectedDirectPeakSample;
        const auto last = (int) samples.size() - 1;
        auto windowPeak = findPeakInRange (samples,
                                           centre - radius,
                                           centre + juce::jmin (radius, last - centre));
        const auto minimumUsablePeak = globalPeak.valid
            ? globalPeak.absValue * (float) std::pow (10.0, minimumExpectedDirectWindowRelativeDb / 20.0)
            : 0.0f;
        // User-facing ITD analysis receives a narrow expected direct window,
        // so use the strongest direct-channel peak inside that window.
        if (windowPeak.valid && windowPeak.absValue >= minimumUsablePeak)
        {
            usedExpectedWindow = true;
            return windowPeak;
        }

        return globalPeak;
    }

    return findPeak (samples);
}

double samplesToUs (double samples, double sampleRate)
{
    return std::isfinite (sampleRate) && sampleRate > 0.0 ? 1000000.0 * samples / sampleRate : 0.0;
}

bool channelsLookUsable (const std::array<std::vector<float>, 4>& channels, double sampleRate)
{
    if (! std::isfinite (sampleRate) || sampleRate <= 0.0)
        return false;

    const auto expectedSize = channels[0].size();
    if (expectedSize == 0)
        return false;

    for (const auto& channel : channels)
    {
        auto peakAbs = 0.0f;
        for (const auto sample : channel)
        {
            if (! std::isfinite (sample))
                return false;

            peakAbs = std::max (peakAbs, std::abs (sample));
        }

        if (channel.size() != expectedSize || peakAbs <= 0.0f)
            return false;
    }

    return true;
}

int usToSamplesRounded (double microseconds, double sampleRate)
{
    return (int) std::round (microseconds * sampleRate / 1000000.0);
}

double relativeDb (float numerator, float denominator)
{
    if (numerator <= 0.0f || denominator <= 0.0f)
        return -180.0;

    return juce::Decibels::gainToDecibels (numerator / denominator, -180.0f);
}

void appendWarning (juce::String& warning, const juce::String& message)
{
    if (message.isEmpty())
        return;

    if (warning.isEmpty())
        warning = message;
    else
        warning += " " + message;
}

PeakInfo findCrossPeakNearDirect (const std::vector<float>& crossChannel,
                                  float directPeakAbs,
                                  int directPeakSample,
                                  double sampleRate,
                                  bool& usedWindowedPeak)
{
    const auto start = directPeakSample + usToSamplesRounded (minimumPlausibleCrossItdUs, sampleRate);
    const auto end = directPeakSample + usToSamplesRounded (maximumPlausibleCrossItdUs, sampleRate);
    const auto windowPeak = findPeakInRange (crossChannel, start, end);
    const auto globalPeak = findPeak (crossChannel);

    usedWindowedPeak = windowPeak.valid;
    if (windowPeak.valid)
    {
        const auto minimumUsablePeak = directPeakAbs > 0.0f
            ? directPeakAbs * (float) std::pow (10.0, weakCrossWarningDb / 20.0)
            : 0.0f;
        const auto earliestThreshold = juce::jmax (minimumUsablePeak,
                                                   windowPeak.absValue * (float) std::pow (10.0, earliestCrossCandidateRelativeDb / 20.0));
        const auto earliestPeak = findEarliestLocalPeakInRangeAbove (crossChannel,
                                                                     start,
                                                                     end,
                                                                     earliestThreshold);
        return earliestPeak.valid ? earliestPeak : windowPeak;
    }

    usedWindowedPeak = false;
    return globalPeak;
}
} // namespace

BrirItdInfo analyseBrirItd (const std::array<std::vector<float>, 4>& channels, double sampleRate)
{
    return analyseBrirItd (channels, sampleRate, {});
}

BrirItdInfo analyseBrirItd (const std::array<std::vector<float>, 4>& channels,
                            double sampleRate,
                            const BrirItdAnalysisOptions& options)
{
    BrirItdInfo info;
    if (! channelsLookUsable (channels, sampleRate))
    {
        info.warning = "BRIR ITD analysis requires four non-empty channels with a valid sample rate.";
        return info;
    }

    const auto fllIndex = (size_t) ResponseChannel::leftSpeakerToLeftEar;
    const auto flrIndex = (size_t) ResponseChannel::leftSpeakerToRightEar;
    const auto frlIndex = (size_t) ResponseChannel::rightSpeakerToLeftEar;
    const auto frrIndex = (size_t) ResponseChannel::rightSpeakerToRightEar;

    bool leftDirectWindowed = false;
    bool rightDirectWindowed = false;
    const auto fllPeak = findDirectPeak (channels[fllIndex], options, leftDirectWindowed);
    const auto frrPeak = findDirectPeak (channels[frrIndex], options, rightDirectWindowed);
    if (! fllPeak.valid || ! frrPeak.valid)
    {
        info.warning = "BRIR ITD analysis could not find usable direct-channel peaks.";
        return info;
    }
    const auto fllGlobalPeak = findPeak (channels[fllIndex]);
    const auto frrGlobalPeak = findPeak (channels[frrIndex]);

    bool leftWindowed = false;
    bool rightWindowed = false;
    const auto flrPeak = findCrossPeakNearDirect (channels[flrIndex], fllPeak.absValue, fllPeak.sample, sampleRate, leftWindowed);
    const auto frlPeak = findCrossPeakNearDirect (channels[frlIndex], frrPeak.absValue, frrPeak.sample, sampleRate, rightWindowed);
    if (! flrPeak.valid || ! frlPeak.valid)
    {
        info.warning = "BRIR ITD analysis could not find usable cross-channel peaks near the direct arrivals.";
        return info;
    }

    info.fllPeakSample = fllPeak.sample;
    info.flrPeakSample = flrPeak.sample;
    info.frlPeakSample = frlPeak.sample;
    info.frrPeakSample = frrPeak.sample;
    info.leftDirectPeakWindowed = leftDirectWindowed;
    info.rightDirectPeakWindowed = rightDirectWindowed;
    info.leftCrossPeakWindowed = leftWindowed;
    info.rightCrossPeakWindowed = rightWindowed;
    info.leftDirectPeakRelativeDb = relativeDb (fllPeak.absValue, fllGlobalPeak.absValue);
    info.rightDirectPeakRelativeDb = relativeDb (frrPeak.absValue, frrGlobalPeak.absValue);
    info.leftCrossPeakRelativeDb = relativeDb (flrPeak.absValue, fllPeak.absValue);
    info.rightCrossPeakRelativeDb = relativeDb (frlPeak.absValue, frrPeak.absValue);

    info.leftItdSamples = (double) info.flrPeakSample - (double) info.fllPeakSample;
    info.rightItdSamples = (double) info.frlPeakSample - (double) info.frrPeakSample;
    info.averageItdSamples = 0.5 * (info.leftItdSamples + info.rightItdSamples);
    info.deltaSamples = info.leftItdSamples - info.rightItdSamples;

    info.leftItdUs = samplesToUs (info.leftItdSamples, sampleRate);
    info.rightItdUs = samplesToUs (info.rightItdSamples, sampleRate);
    info.averageItdUs = samplesToUs (info.averageItdSamples, sampleRate);
    info.deltaUs = samplesToUs (info.deltaSamples, sampleRate);
    if (info.leftCrossPeakRelativeDb < weakCrossWarningDb || info.rightCrossPeakRelativeDb < weakCrossWarningDb)
        appendWarning (info.warning, "Cross-channel peak is weak; ITD readout may be unreliable.");

    if (options.expectedDirectPeakSample >= 0 && (! info.leftDirectPeakWindowed || ! info.rightDirectPeakWindowed))
        appendWarning (info.warning, "Direct-channel peak was outside the expected capture window; ITD readout may be unreliable.");

    if (options.expectedDirectPeakSample >= 0
        && (info.leftDirectPeakWindowed || info.rightDirectPeakWindowed)
        && (info.leftDirectPeakRelativeDb < suspiciousExpectedDirectWindowRelativeDb
            || info.rightDirectPeakRelativeDb < suspiciousExpectedDirectWindowRelativeDb))
    {
        appendWarning (info.warning, "Expected-window direct peak is much lower than a stronger direct-channel peak elsewhere; ITD readout may be affected by late reflections or capture alignment issues.");
    }

    if (! info.leftCrossPeakWindowed || ! info.rightCrossPeakWindowed)
        appendWarning (info.warning, "Cross-channel peak was outside the plausible direct-arrival ITD window; ITD readout may be unreliable.");

    info.valid = true;
    return info;
}

BrirItdInfo analyseBrirItd (const BrirData& brir)
{
    std::array<std::vector<float>, 4> channels;
    for (int channel = 0; channel < 4; ++channel)
        channels[(size_t) channel] = brir.getChannel ((ResponseChannel) channel);

    return analyseBrirItd (channels, brir.getSampleRate());
}

std::shared_ptr<BrirData> createDesignBrirWithAveragedLeftRightItd (const BrirData& source,
                                                                    juce::String sourceName,
                                                                    BrirItdInfo* appliedInfo,
                                                                    BrirItdAnalysisOptions options)
{
    std::array<std::vector<float>, 4> channels;
    for (int channel = 0; channel < 4; ++channel)
        channels[(size_t) channel] = source.getChannel ((ResponseChannel) channel);

    auto info = analyseBrirItd (channels, source.getSampleRate(), options);
    if (appliedInfo != nullptr)
        *appliedInfo = info;

    if (! info.valid || info.warning.isNotEmpty())
        return BrirData::createFromChannels (sourceName + " (L/R ITD Averaging Skipped)",
                                             source.getSampleRate(),
                                             std::move (channels));

    const auto flrIndex = (size_t) ResponseChannel::leftSpeakerToRightEar;
    const auto frlIndex = (size_t) ResponseChannel::rightSpeakerToLeftEar;
    channels[flrIndex] = dsp::applyFractionalDelaySamples (channels[flrIndex],
                                                           info.averageItdSamples - info.leftItdSamples);
    channels[frlIndex] = dsp::applyFractionalDelaySamples (channels[frlIndex],
                                                           info.averageItdSamples - info.rightItdSamples);

    info.averagingApplied = true;
    if (appliedInfo != nullptr)
        *appliedInfo = info;

    return BrirData::createFromChannels (sourceName + " (L/R ITD Averaged)",
                                         source.getSampleRate(),
                                         std::move (channels));
}
} // namespace xtc
