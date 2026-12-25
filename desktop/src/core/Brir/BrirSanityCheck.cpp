#include "BrirSanityCheck.h"

#include <cmath>

namespace xtc
{
namespace
{
constexpr double epsilon = 1.0e-20;

const char* channelName (int index) noexcept
{
    static constexpr const char* names[] { "FLL", "FLR", "FRL", "FRR" };
    return names[(size_t) juce::jlimit (0, 3, index)];
}

double gainToDb (double gain)
{
    return gain > 0.0 ? juce::Decibels::gainToDecibels ((float) gain, -180.0f) : -180.0;
}

double ratioToDb (double numerator, double denominator)
{
    return gainToDb (numerator / juce::jmax (denominator, epsilon));
}

void raiseSeverity (BrirSanityReport& report, BrirSanitySeverity severity)
{
    if ((int) severity > (int) report.severity)
        report.severity = severity;
}

void addMessage (BrirSanityReport& report, BrirSanitySeverity severity, juce::String message)
{
    raiseSeverity (report, severity);
    report.messages.add ((severity == BrirSanitySeverity::failure ? "[fail] " : "[warn] ") + message);
}

double energyInRange (const std::vector<float>& samples, int startSample, int endSample)
{
    if (samples.empty())
        return 0.0;

    const auto start = juce::jlimit (0, (int) samples.size(), startSample);
    const auto end = juce::jlimit (start, (int) samples.size(), endSample);
    auto energy = 0.0;

    for (int index = start; index < end; ++index)
    {
        const auto sample = samples[(size_t) index];
        if (std::isfinite (sample))
            energy += (double) sample * (double) sample;
    }

    return energy;
}

BrirSanityChannelMetrics analyseChannel (const std::vector<float>& samples)
{
    BrirSanityChannelMetrics metrics;
    metrics.sampleCount = (int) samples.size();

    auto sumSquares = 0.0;
    auto finiteCount = 0;

    for (int index = 0; index < (int) samples.size(); ++index)
    {
        const auto sample = samples[(size_t) index];
        if (! std::isfinite (sample))
        {
            ++metrics.nonFiniteSamples;
            continue;
        }

        const auto magnitude = std::abs (sample);
        if (magnitude > metrics.peakAbs)
        {
            metrics.peakAbs = magnitude;
            metrics.peakSample = index;
            metrics.peakPolarity = sample > 0.0f ? 1 : sample < 0.0f ? -1 : 0;
        }

        sumSquares += (double) sample * (double) sample;
        ++finiteCount;
    }

    metrics.rmsLinear = finiteCount > 0 ? std::sqrt (sumSquares / (double) finiteCount) : 0.0;
    metrics.crestDb = ratioToDb (metrics.peakAbs, metrics.rmsLinear);

    const auto directEnergy = energyInRange (samples, metrics.peakSample - 32, metrics.peakSample + 129);
    const auto preEnergy = energyInRange (samples, 0, metrics.peakSample - 32);
    const auto lateEnergy = energyInRange (samples, metrics.peakSample + 512, (int) samples.size());
    metrics.preToDirectEnergyDb = 10.0 * std::log10 ((preEnergy + epsilon) / (directEnergy + epsilon));
    metrics.lateToDirectEnergyDb = 10.0 * std::log10 ((lateEnergy + epsilon) / (directEnergy + epsilon));
    return metrics;
}

double groupRms (const std::array<BrirSanityChannelMetrics, 4>& channels, int first, int second)
{
    return std::sqrt (0.5 * (channels[(size_t) first].rmsLinear * channels[(size_t) first].rmsLinear
                           + channels[(size_t) second].rmsLinear * channels[(size_t) second].rmsLinear));
}

void appendChannelLine (juce::String& text, int index, const BrirSanityChannelMetrics& metrics)
{
    text << "\n  " << channelName (index)
         << " peak " << juce::String (gainToDb (metrics.peakAbs), 1) << " dBFS"
         << " | rms " << juce::String (gainToDb (metrics.rmsLinear), 1) << " dBFS"
         << " | peak sample " << juce::String (metrics.peakSample)
         << " | polarity " << juce::String (metrics.peakPolarity)
         << " | crest " << juce::String (metrics.crestDb, 1) << " dB"
         << " | pre/direct " << juce::String (metrics.preToDirectEnergyDb, 1) << " dB"
         << " | late/direct " << juce::String (metrics.lateToDirectEnergyDb, 1) << " dB";
}
} // namespace

juce::String BrirSanityReport::severityName() const
{
    switch (severity)
    {
        case BrirSanitySeverity::failure: return "unreliable";
        case BrirSanitySeverity::warning: return "warning";
        case BrirSanitySeverity::ok:
        default:                          return "ok";
    }
}

juce::String BrirSanityReport::oneLineSummary() const
{
    juce::String summary = "Measurement sanity: " + severityName();
    if (! messages.isEmpty())
        summary << " | " << messages[0];
    return summary;
}

juce::String BrirSanityReport::toLogString() const
{
    juce::String text = oneLineSummary();

    for (int channel = 0; channel < 4; ++channel)
        appendChannelLine (text, channel, channels[(size_t) channel]);

    if (itd.valid)
        text << "\n  ITD L " << juce::String (itd.leftItdUs, 1) << " us"
             << " | R " << juce::String (itd.rightItdUs, 1) << " us"
             << " | delta " << juce::String (itd.deltaUs, 1) << " us"
             << " | cross peak rel " << juce::String (itd.leftCrossPeakRelativeDb, 1)
             << "/" << juce::String (itd.rightCrossPeakRelativeDb, 1) << " dB";

    for (const auto& message : messages)
        text << "\n  " << message;

    return text;
}

bool shouldMirrorMeasurementToProcessorCache (const BrirSanityReport& report) noexcept
{
    // Export remains allowed for inspection, but automatic processor-cache
    // handoff should only happen for measurements with no sanity warnings.
    // Warning-level issues such as a shifted direct peak can look harmless in
    // magnitude plots while producing unstable XTC filters.
    return report.severity == BrirSanitySeverity::ok;
}

juce::String measurementHandoffIssue (const BrirSanityReport& report, const juce::StringArray& leftWarnings,
                                      const juce::StringArray& rightWarnings)
{
    if (! leftWarnings.isEmpty())
        return juce::String::fromUTF8 ("왼쪽 스피커 측정 경고 • ") + leftWarnings[0];
    if (! rightWarnings.isEmpty())
        return juce::String::fromUTF8 ("오른쪽 스피커 측정 경고 • ") + rightWarnings[0];
    if (! shouldMirrorMeasurementToProcessorCache (report))
        return juce::String::fromUTF8 ("BRIR 신뢰도 검사에서 문제가 발견됐습니다. 측정 결과를 확인하세요.");
    return {};
}

BrirSanityReport analyseBrirSanity (const std::array<std::vector<float>, 4>& channels,
                                    double sampleRate,
                                    const BrirSanityOptions& options)
{
    BrirSanityReport report;

    if (! std::isfinite (sampleRate) || sampleRate <= 0.0)
        addMessage (report, BrirSanitySeverity::failure, "sample rate is invalid");

    const auto expectedSize = ! channels[0].empty() ? (int) channels[0].size() : options.expectedSamples;
    if (expectedSize <= 0)
        addMessage (report, BrirSanitySeverity::failure, "BRIR channels are empty");

    if (std::isfinite (sampleRate)
        && std::isfinite (options.expectedSampleRate)
        && options.expectedSampleRate > 0.0
        && std::abs (sampleRate - options.expectedSampleRate) > 1.0)
        addMessage (report, BrirSanitySeverity::warning,
                    "sample rate differs from expected " + juce::String (options.expectedSampleRate, 1) + " Hz");

    for (int channel = 0; channel < 4; ++channel)
    {
        report.channels[(size_t) channel] = analyseChannel (channels[(size_t) channel]);
        const auto& metrics = report.channels[(size_t) channel];

        if (metrics.sampleCount != expectedSize)
            addMessage (report, BrirSanitySeverity::failure,
                        juce::String (channelName (channel)) + " length differs from the other channels");

        if (options.expectedSamples > 0 && metrics.sampleCount != options.expectedSamples)
            addMessage (report, BrirSanitySeverity::warning,
                        juce::String (channelName (channel)) + " length differs from expected "
                        + juce::String (options.expectedSamples) + " samples");

        if (metrics.nonFiniteSamples > 0)
            addMessage (report, BrirSanitySeverity::failure,
                        juce::String (channelName (channel)) + " contains "
                        + juce::String (metrics.nonFiniteSamples) + " non-finite samples");

        if (metrics.peakAbs < options.nearZeroPeakAbs || metrics.rmsLinear < options.nearZeroRms)
            addMessage (report, BrirSanitySeverity::failure,
                        juce::String (channelName (channel)) + " is near zero");

        if (metrics.crestDb > options.excessiveCrestDb)
            addMessage (report, BrirSanitySeverity::warning,
                        juce::String (channelName (channel)) + " has unusually high crest factor");

        if (metrics.preToDirectEnergyDb > options.strongPreEnergyRelativeDb)
            addMessage (report, BrirSanitySeverity::warning,
                        juce::String (channelName (channel)) + " has strong energy before the direct peak");
    }

    if (expectedSize > 0 && std::isfinite (sampleRate) && sampleRate > 0.0)
    {
        BrirItdAnalysisOptions itdOptions;
        itdOptions.expectedDirectPeakSample = options.expectedDirectPeakSample;
        itdOptions.speakerDirectSamples = options.speakerDirectSamples;
        itdOptions.directPeakSearchRadiusSamples = options.directPeakToleranceSamples;
        for (const auto channel : { 0, 3 })
        {
            const auto expected = itdOptions.expectedForSpeaker (channel == 0 ? 0 : 1);
            if (expected < 0)
                continue;
            const auto delta = std::abs (report.channels[(size_t) channel].peakSample - expected);
            if (delta > options.directPeakToleranceSamples)
                addMessage (report, BrirSanitySeverity::warning,
                            juce::String (channelName (channel)) + " direct peak is "
                            + juce::String (delta) + " samples away from the expected crop anchor");
        }

        if (channels[0] == channels[1] && channels[2] == channels[3])
            addMessage (report, BrirSanitySeverity::warning,
                        juce::String::fromUTF8 ("양쪽 마이크 신호가 동일합니다. 좌우 입력 연결을 확인하세요."));

        const auto firstPassRms = groupRms (report.channels, 0, 1);
        const auto secondPassRms = groupRms (report.channels, 2, 3);
        const auto groupImbalanceDb = std::abs (ratioToDb (firstPassRms, secondPassRms));
        if (groupImbalanceDb > options.failingGroupImbalanceDb)
            addMessage (report, BrirSanitySeverity::failure,
                        "left-speaker pass and right-speaker pass RMS differ by "
                        + juce::String (groupImbalanceDb, 1) + " dB");
        else if (groupImbalanceDb > options.suspiciousGroupImbalanceDb)
            addMessage (report, BrirSanitySeverity::warning,
                        "left-speaker pass and right-speaker pass RMS differ by "
                        + juce::String (groupImbalanceDb, 1) + " dB");

        report.itd = analyseBrirItd (channels, sampleRate, itdOptions);
        if (report.itd.valid)
        {
            if (std::abs (report.itd.deltaUs) > options.suspiciousItdDeltaUs)
                addMessage (report, BrirSanitySeverity::warning,
                            "left/right ITD estimates differ by "
                            + juce::String (std::abs (report.itd.deltaUs), 1) + " us");

            if (report.itd.warning.isNotEmpty())
                addMessage (report, BrirSanitySeverity::warning, report.itd.warning);
        }
        else if (report.itd.warning.isNotEmpty())
        {
            addMessage (report, BrirSanitySeverity::warning, report.itd.warning);
        }
    }

    return report;
}

BrirSanityReport analyseBrirSanity (const BrirData& brir, const BrirSanityOptions& options)
{
    std::array<std::vector<float>, 4> channels;
    for (int channel = 0; channel < 4; ++channel)
        channels[(size_t) channel] = brir.getChannel ((ResponseChannel) channel);

    return analyseBrirSanity (channels, brir.getSampleRate(), options);
}
} // namespace xtc
