#include "MeasurementSweepPolicy.h"

#include <cmath>
#include <limits>

namespace xtc::measurements
{
namespace
{
constexpr double nyquistSafetyRatio = 0.45;
constexpr double sweepLowerExtensionRatio = 0.5;
constexpr double sweepUpperExtensionRatio = 2.0;
constexpr double omnidirectionalPreDirectSeconds = 0.250;
constexpr double omnidirectionalMinimumPostDirectSeconds = 1.700;
constexpr double omnidirectionalLowFrequencyCycles = 10.0;

bool isFinitePositive (double value) noexcept
{
    return std::isfinite (value) && value > 0.0;
}

int secondsToSamples (double seconds, double sampleRate) noexcept
{
    const auto samples = seconds * sampleRate;
    if (! std::isfinite (samples) || samples < 0.0
        || samples > (double) std::numeric_limits<int>::max())
        return -1;
    return (int) std::ceil (samples);
}
} // namespace

bool shouldIncludeOperatorSettleForPass (int passIndex) noexcept
{
    return passIndex == 0;
}

int resolveMeasurementArmSilenceSamples (double sampleRate,
                                         int deviceBlockSize,
                                         bool includeOperatorSettle) noexcept
{
    const auto technicalArm = std::max (minimumMeasurementArmSamples,
                                        std::max (0, deviceBlockSize));
    if (! includeOperatorSettle || ! isFinitePositive (sampleRate))
        return technicalArm;

    const auto settleSamples = measurementStartSilenceSeconds * sampleRate;
    if (! std::isfinite (settleSamples)
        || settleSamples > (double) std::numeric_limits<int>::max())
        return technicalArm;

    return std::max (technicalArm, (int) std::round (settleSamples));
}

double minimumMeasurementStartHz (MeasurementDomain domain) noexcept
{
    return domain == MeasurementDomain::omnidirectional ? 5.0 : 10.0;
}

double maximumMeasurementEndHz (double sampleRate) noexcept
{
    if (! isFinitePositive (sampleRate))
        return 0.0;
    return std::min (20000.0, sampleRate * nyquistSafetyRatio);
}

ResolvedMeasurementSweep resolveMeasurementSweep (
    MeasurementDomain domain,
    MeasurementSweepRange requested,
    double sampleRate,
    double durationSeconds,
    int preRollSamples,
    int tailSamples)
{
    ResolvedMeasurementSweep result;
    result.requestedRange = requested;

    if (! isFinitePositive (sampleRate) || ! isFinitePositive (durationSeconds)
        || preRollSamples < 0 || tailSamples < 0)
    {
        result.error = juce::String::fromUTF8 ("스윕 길이나 샘플레이트가 올바르지 않습니다.");
        return result;
    }

    const auto minimumStart = minimumMeasurementStartHz (domain);
    const auto maximumEnd = maximumMeasurementEndHz (sampleRate);
    if (! std::isfinite (requested.startHz) || ! std::isfinite (requested.endHz)
        || requested.startHz < minimumStart || requested.endHz > 20000.0
        || requested.endHz <= requested.startHz)
    {
        result.error = juce::String::fromUTF8 ("스윕 대역은 ")
                     + juce::String (minimumStart, 0)
                     + juce::String::fromUTF8 ("~20000 Hz에서 끝 주파수가 시작보다 높게 설정하세요.");
        return result;
    }
    result.requestedRange.endHz = std::min (requested.endHz, maximumEnd);
    if (result.requestedRange.endHz <= result.requestedRange.startHz)
    {
        result.error = juce::String::fromUTF8 ("이 샘플레이트에서는 이 스윕 대역을 쓸 수 없습니다.");
        return result;
    }

    result.definition.sampleRate = sampleRate;
    result.definition.durationSeconds = durationSeconds;
    result.definition.startHz = std::max (1.0, requested.startHz * sweepLowerExtensionRatio);
    result.definition.endHz = std::min (
        sampleRate * nyquistSafetyRatio,
        requested.endHz * sweepUpperExtensionRatio);
    result.definition.fadeSeconds = 0.010;
    result.definition.preRollSamples = preRollSamples;
    result.definition.tailSamples = tailSamples;

    if (result.definition.endHz <= result.definition.startHz)
    {
        result.error = juce::String::fromUTF8 ("이 샘플레이트에서는 이 스윕 대역을 쓸 수 없습니다.");
        return result;
    }

    result.valid = true;
    return result;
}

BrirMeasurementProcessor::ProcessingOptions makeOmnidirectionalProcessingOptions (
    double sampleRate,
    double requestedStartHz,
    int directPeakHintSample)
{
    BrirMeasurementProcessor::ProcessingOptions options;
    if (! isFinitePositive (sampleRate) || ! isFinitePositive (requestedStartHz))
    {
        options.outputLength = 0;
        return options;
    }

    const auto postDirectSeconds = std::max (
        omnidirectionalMinimumPostDirectSeconds,
        omnidirectionalLowFrequencyCycles / requestedStartHz);
    const auto preRollSamples = secondsToSamples (omnidirectionalPreDirectSeconds, sampleRate);
    const auto outputLength = secondsToSamples (
        omnidirectionalPreDirectSeconds + postDirectSeconds, sampleRate);
    if (preRollSamples < 0 || outputLength <= 0)
    {
        options.outputLength = 0;
        return options;
    }

    options.outputLength = outputLength;
    options.preRollSamples = preRollSamples;
    options.directPeakHintSample = directPeakHintSample;
    options.fdwEnabled = false;
    return options;
}
} // namespace xtc::measurements
