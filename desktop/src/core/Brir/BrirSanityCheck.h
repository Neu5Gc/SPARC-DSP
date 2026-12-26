#pragma once

#include "Brir/BrirData.h"
#include "Brir/BrirItdAlignment.h"
#include "JuceIncludes.h"

#include <array>
#include <vector>

namespace xtc
{
enum class BrirSanitySeverity
{
    ok = 0,
    warning,
    failure
};

struct BrirSanityOptions
{
    int expectedSamples = 0;
    double expectedSampleRate = 0.0;
    int expectedDirectPeakSample = -1;
    int directPeakToleranceSamples = 256;
    float nearZeroPeakAbs = 1.0e-7f;
    double nearZeroRms = 1.0e-10;
    double suspiciousGroupImbalanceDb = 12.0;
    double failingGroupImbalanceDb = 24.0;
    double suspiciousItdDeltaUs = 300.0;
    double strongPreEnergyRelativeDb = -3.0;
    double excessiveCrestDb = 55.0;
    std::array<int, 2> speakerDirectSamples { -1, -1 };
};

struct BrirSanityChannelMetrics
{
    int sampleCount = 0;
    int nonFiniteSamples = 0;
    int peakSample = 0;
    int peakPolarity = 0;
    float peakAbs = 0.0f;
    double rmsLinear = 0.0;
    double crestDb = -180.0;
    double preToDirectEnergyDb = -180.0;
    double lateToDirectEnergyDb = -180.0;
};

struct BrirSanityReport
{
    BrirSanitySeverity severity = BrirSanitySeverity::ok;
    std::array<BrirSanityChannelMetrics, 4> channels;
    BrirItdInfo itd;
    juce::StringArray messages;

    bool isReliable() const noexcept { return severity == BrirSanitySeverity::ok; }
    bool hasWarningsOrFailures() const noexcept { return severity != BrirSanitySeverity::ok; }
    juce::String severityName() const;
    juce::String oneLineSummary() const;
    juce::String toLogString() const;
};

bool shouldMirrorMeasurementToProcessorCache (const BrirSanityReport& report) noexcept;

juce::String measurementHandoffIssue (const BrirSanityReport&, const juce::StringArray& leftWarnings,
                                      const juce::StringArray& rightWarnings);

BrirSanityReport analyseBrirSanity (const std::array<std::vector<float>, 4>& channels,
                                    double sampleRate,
                                    const BrirSanityOptions& options = {});

BrirSanityReport analyseBrirSanity (const BrirData& brir,
                                    const BrirSanityOptions& options = {});
} // namespace xtc
