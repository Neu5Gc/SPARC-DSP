#include "BrirPreviewPlotUtils.h"
#include "Spatialization/FftPlanCache.h"

#include <cmath>
#include <complex>
#include <algorithm>

namespace xtc
{
namespace
{
int nextPowerOfTwo (int value)
{
    auto result = 1;
    while (result < value)
        result <<= 1;
    return result;
}

double interpolateMagnitudeValue (const MagnitudePreviewSeries& source,
                                  const std::vector<double>& valuesDb,
                                  double frequencyHz)
{
    const auto count = std::min (source.frequenciesHz.size(), valuesDb.size());
    if (count == 0) return std::numeric_limits<double>::quiet_NaN();

    const auto first = source.frequenciesHz.begin();
    const auto last = first + (std::ptrdiff_t) count;
    const auto upper = std::lower_bound (first, last, frequencyHz);
    if (upper == first) return valuesDb.front();
    if (upper == last) return valuesDb[count - 1];

    const auto high = (size_t) std::distance (first, upper);
    const auto low = high - 1;
    const auto lowFrequency = source.frequenciesHz[low];
    const auto highFrequency = source.frequenciesHz[high];
    if (! std::isfinite (valuesDb[low]) || ! std::isfinite (valuesDb[high]) || highFrequency <= lowFrequency)
        return valuesDb[low];
    const auto fraction = juce::jlimit (0.0, 1.0, (frequencyHz - lowFrequency) / (highFrequency - lowFrequency));
    return valuesDb[low] + (valuesDb[high] - valuesDb[low]) * fraction;
}
}

WaveformPreviewSeries buildWaveformPreviewSeries (const std::vector<float>& samples, int pointCount)
{
    return buildWaveformPreviewSeriesForRange (
        samples, 0, (int) samples.size(), pointCount);
}

WaveformPreviewSeries buildWaveformPreviewSeriesForRange (
    const std::vector<float>& samples,
    int startSample,
    int endSampleExclusive,
    int pointCount)
{
    WaveformPreviewSeries result;
    if (samples.empty() || pointCount <= 0)
        return result;

    const auto start = juce::jlimit (0, (int) samples.size(), startSample);
    const auto end = juce::jlimit (start, (int) samples.size(), endSampleExclusive);
    const auto sampleCount = end - start;
    if (sampleCount <= 0)
        return result;

    const auto points = juce::jlimit (1, sampleCount, pointCount);
    result.minimumValues.resize ((size_t) points, 0.0f);
    result.maximumValues.resize ((size_t) points, 0.0f);
    result.rmsValues.resize ((size_t) points, 0.0f);

    for (int point = 0; point < points; ++point)
    {
        const auto bucketStart = start
            + (int) std::floor ((double) point * (double) sampleCount / (double) points);
        const auto bucketEnd = juce::jmax (
            bucketStart + 1,
            start + (int) std::floor (
                (double) (point + 1) * (double) sampleCount / (double) points));

        auto minimumSample = std::numeric_limits<float>::infinity();
        auto maximumSample = -std::numeric_limits<float>::infinity();
        auto sumSquares = 0.0;
        auto count = 0;

        for (int index = bucketStart; index < juce::jmin (bucketEnd, end); ++index)
        {
            const auto sample = samples[(size_t) index];
            if (! std::isfinite (sample))
                continue;

            minimumSample = std::min (minimumSample, sample);
            maximumSample = std::max (maximumSample, sample);
            sumSquares += (double) sample * (double) sample;
            result.peakAbs = juce::jmax (result.peakAbs, std::abs (sample));
            ++count;
        }

        if (count > 0)
        {
            result.minimumValues[(size_t) point] = minimumSample;
            result.maximumValues[(size_t) point] = maximumSample;
            result.rmsValues[(size_t) point] = (float) std::sqrt (sumSquares / (double) count);
        }
    }

    return result;
}

MagnitudePreviewSeries buildMagnitudePreviewSeries (const std::vector<float>& samples,
                                                    double sampleRate,
                                                    double gainLinear)
{
    MagnitudePreviewSeries result;

    if (samples.empty() || ! std::isfinite (sampleRate) || sampleRate <= 0.0)
        return result;

    const auto fftSize = nextPowerOfTwo (juce::jmax (4096, (int) samples.size()));
    const xtc::spatial::FftPlanCache::Lease fftPlan ((int) std::log2 ((double) fftSize));
    const auto& fft = fftPlan.fft();

    std::vector<std::complex<float>> timeDomain ((size_t) fftSize);
    std::vector<std::complex<float>> frequencyDomain ((size_t) fftSize);

    for (size_t index = 0; index < samples.size() && index < timeDomain.size(); ++index)
        timeDomain[index] = { std::isfinite (samples[index]) ? samples[index] : 0.0f, 0.0f };

    fft.perform (timeDomain.data(), frequencyDomain.data(), false);

    const auto finiteGain = std::isfinite (gainLinear) ? juce::jmax (0.0, gainLinear) : 1.0;

    result.frequenciesHz.reserve ((size_t) (fftSize / 2));
    result.rawValuesDb.reserve ((size_t) (fftSize / 2));

    for (int bin = 1; bin < fftSize / 2; ++bin)
    {
        const auto frequencyHz = (double) bin * sampleRate / (double) fftSize;
        const auto magnitude = std::abs (frequencyDomain[(size_t) bin]) * finiteGain;
        result.frequenciesHz.push_back (frequencyHz);
        result.rawValuesDb.push_back (juce::Decibels::gainToDecibels ((float) juce::jmax (1.0e-9, magnitude), -180.0f));
    }

    return result;
}

MagnitudePreviewSeries buildLogarithmicMagnitudeDisplaySeries (const MagnitudePreviewSeries& source,
                                                               const std::vector<double>& valuesDb,
                                                               double minimumFrequencyHz,
                                                               double maximumFrequencyHz,
                                                               int maximumPointCount)
{
    MagnitudePreviewSeries result;
    const auto count = std::min (source.frequenciesHz.size(), valuesDb.size());
    if (count == 0 || maximumPointCount < 2 || ! std::isfinite (minimumFrequencyHz)
        || ! std::isfinite (maximumFrequencyHz) || minimumFrequencyHz <= 0.0 || maximumFrequencyHz <= minimumFrequencyHz)
        return result;

    const auto firstFrequency = source.frequenciesHz.front();
    const auto lastFrequency = source.frequenciesHz[count - 1];
    const auto low = std::max (minimumFrequencyHz, firstFrequency);
    const auto high = std::min (maximumFrequencyHz, lastFrequency);
    if (! std::isfinite (low) || ! std::isfinite (high) || low <= 0.0 || high < low)
        return result;

    const auto points = std::min ((size_t) maximumPointCount, count);
    result.frequenciesHz.reserve (points);
    result.rawValuesDb.reserve (points);
    const auto logLow = std::log (low);
    const auto logHigh = std::log (high);
    for (size_t point = 0; point < points; ++point)
    {
        const auto fraction = points > 1 ? (double) point / (double) (points - 1) : 0.0;
        const auto frequency = point == 0 ? low : (point + 1 == points ? high : std::exp (logLow + (logHigh - logLow) * fraction));
        const auto value = interpolateMagnitudeValue (source, valuesDb, frequency);
        if (std::isfinite (value))
        {
            result.frequenciesHz.push_back (frequency);
            result.rawValuesDb.push_back (value);
        }
    }
    return result;
}

juce::Range<double> calculateImpulsePreviewFocusRange (const ImpulsePreviewFocusRequest& request) noexcept
{
    if (request.responseSampleCount <= 0 || ! std::isfinite (request.sampleRate) || request.sampleRate <= 0.0)
        return { 0.0, 1.0 };

    const auto responseEndMs = (double) request.responseSampleCount * 1000.0 / request.sampleRate;
    const auto sampleToMs = [&request] (int sample) { return (double) sample * 1000.0 / request.sampleRate; };
    if (request.explicitLeftBoundarySample && request.explicitRightBoundarySample
        && *request.explicitLeftBoundarySample >= 0
        && *request.explicitRightBoundarySample > *request.explicitLeftBoundarySample)
    {
        const auto start = juce::jlimit (0.0, responseEndMs, sampleToMs (*request.explicitLeftBoundarySample));
        const auto end = juce::jlimit (0.0, responseEndMs, sampleToMs (*request.explicitRightBoundarySample));
        if (end > start) return { start, end };
    }

    if (request.directPeakSample && *request.directPeakSample >= 0 && *request.directPeakSample < request.responseSampleCount)
    {
        const auto peakMs = sampleToMs (*request.directPeakSample);
        const auto start = std::max (0.0, peakMs - 5.0);
        const auto end = std::min (responseEndMs, peakMs + 50.0);
        if (end > start) return { start, end };
    }
    return { 0.0, responseEndMs };
}

ImpulsePreviewTimingAlignment resolveImpulsePreviewTimingAlignment (
    const std::vector<ImpulsePreviewTimingSeries>& series) noexcept
{
    ImpulsePreviewTimingAlignment result;
    std::vector<const ImpulsePreviewTimingSeries*> hardwareSeries;
    for (const auto& item : series)
    {
        if (item.visible && item.hardwareOutput)
            hardwareSeries.push_back (&item);
    }

    for (const auto* item : hardwareSeries)
    {
        const auto& response = *item;
        const auto& timing = response.acousticTiming;
        const auto referenceAligned = timing.status == measurements::AcousticTimingStatus::referenceAligned;
        const auto hasSampleOrigin = referenceAligned
            ? std::isfinite (timing.referenceOriginSample)
            : response.rewStyleIrStartSample >= 0
                && response.rewStyleIrStartSample < response.responseSampleCount;
        if (response.responseSampleCount <= 0 || ! hasSampleOrigin
            || ! measurements::isUsableAcousticTiming (timing))
        {
            result.warning = juce::String::fromUTF8 ("공통 시간 기준이 없어 저장된 시간으로 표시합니다.");
            result.useStoredSampleTimeline = hardwareSeries.size() > 1;
            return result;
        }

        if (result.referenceOutputIndex < 0)
            result.referenceOutputIndex = timing.referenceOutputIndex;
        else if (result.referenceOutputIndex != timing.referenceOutputIndex)
        {
            result.warning = juce::String::fromUTF8 ("출력마다 시간 기준이 달라 저장된 시간으로 표시합니다.");
            result.useStoredSampleTimeline = hardwareSeries.size() > 1;
            return result;
        }
    }

    if (! hardwareSeries.empty())
    {
        result.commonReferenceAvailable = true;
        const auto referenceSeries = std::find_if (
            series.begin(),
            series.end(),
            [&result] (const auto& item)
            {
                return item.hardwareOutput
                    && item.hardwareOutputIndex == result.referenceOutputIndex
                    && item.acousticTiming.status
                           == measurements::AcousticTimingStatus::valid
                    && item.acousticTiming.referenceOutputIndex
                           == result.referenceOutputIndex
                    && std::isfinite (item.acousticTiming.relativeDelayMs);
            });
        if (referenceSeries != series.end())
            result.originRelativeDelayMs =
                referenceSeries->acousticTiming.relativeDelayMs;
    }
    return result;
}

double mapImpulsePreviewSampleToMs (int sample,
                                    int rewStyleIrStartSample,
                                    double sampleRate,
                                    const ImpulsePreviewTimingAlignment& alignment,
                                    const measurements::AcousticTimingMetadata& timing) noexcept
{
    if (! std::isfinite (sampleRate) || sampleRate <= 0.0)
        return 0.0;
    if (alignment.useStoredSampleTimeline)
        return (double) sample * 1000.0 / sampleRate;
    if (alignment.commonReferenceAvailable
        && timing.status == measurements::AcousticTimingStatus::referenceAligned
        && measurements::isUsableAcousticTiming (timing)
        && std::isfinite (alignment.originRelativeDelayMs))
        return ((double) sample - timing.referenceOriginSample) * 1000.0 / sampleRate
               - alignment.originRelativeDelayMs;
    if (rewStyleIrStartSample < 0)
        return (double) sample * 1000.0 / sampleRate;
    const auto relativeDelayMs =
        alignment.commonReferenceAvailable
        && std::isfinite (timing.relativeDelayMs)
        && std::isfinite (alignment.originRelativeDelayMs)
            ? timing.relativeDelayMs - alignment.originRelativeDelayMs
            : 0.0;
    return ((double) sample - (double) rewStyleIrStartSample) * 1000.0 / sampleRate + relativeDelayMs;
}

int mapImpulsePreviewMsToSample (
    double timeMs,
    int rewStyleIrStartSample,
    int responseSampleCount,
    double sampleRate,
    const ImpulsePreviewTimingAlignment& alignment,
    const measurements::AcousticTimingMetadata& timing) noexcept
{
    if (! std::isfinite (timeMs) || ! std::isfinite (sampleRate)
        || sampleRate <= 0.0 || responseSampleCount <= 0)
        return 0;

    if (! alignment.useStoredSampleTimeline && alignment.commonReferenceAvailable
        && timing.status == measurements::AcousticTimingStatus::referenceAligned
        && measurements::isUsableAcousticTiming (timing)
        && std::isfinite (alignment.originRelativeDelayMs))
    {
        const auto sample = (timeMs + alignment.originRelativeDelayMs) * sampleRate / 1000.0
                            + timing.referenceOriginSample;
        return (int) std::floor (juce::jlimit (0.0, (double) responseSampleCount, sample));
    }
    if (alignment.useStoredSampleTimeline || rewStyleIrStartSample < 0)
        return juce::jlimit (
            0,
            responseSampleCount,
            (int) std::floor (timeMs * sampleRate / 1000.0));

    const auto relativeDelayMs =
        alignment.commonReferenceAvailable
        && std::isfinite (timing.relativeDelayMs)
        && std::isfinite (alignment.originRelativeDelayMs)
            ? timing.relativeDelayMs - alignment.originRelativeDelayMs
            : 0.0;
    return juce::jlimit (
        0,
        responseSampleCount,
        (int) std::floor (
            (timeMs - relativeDelayMs) * sampleRate / 1000.0)
            + rewStyleIrStartSample);
}

double chooseLinear125Step (double targetStep) noexcept
{
    if (! std::isfinite (targetStep) || targetStep <= 0.0)
        return 1.0;

    const auto exponent = std::floor (std::log10 (targetStep));
    const auto scale = std::pow (10.0, exponent);
    const auto normalised = targetStep / scale;
    if (normalised <= 1.0)
        return scale;
    if (normalised <= 2.0)
        return 2.0 * scale;
    if (normalised <= 5.0)
        return 5.0 * scale;
    return 10.0 * scale;
}

std::vector<double> smoothMagnitudePreviewSeries (const MagnitudePreviewSeries& series,
                                                  FractionalOctaveSmoothingMode smoothingMode,
                                                  double minimumFrequencyHz)
{
    if (smoothingMode == FractionalOctaveSmoothingMode::off)
        return series.rawValuesDb;

    return applyFractionalOctaveSmoothingToTargetAxis (series.frequenciesHz,
                                                       series.rawValuesDb,
                                                       series.frequenciesHz,
                                                       smoothingMode,
                                                       std::isfinite (minimumFrequencyHz) && minimumFrequencyHz > 0.0
                                                           ? minimumFrequencyHz : 20.0);
}
}
