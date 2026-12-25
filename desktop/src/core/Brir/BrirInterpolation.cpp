#include "BrirInterpolation.h"
#include "Measurements/CommonClockSampler.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numeric>

namespace xtc
{
namespace
{
constexpr float silenceThreshold = 1.0e-12f;

struct Peak
{
    int sample = 0;
    float magnitude = 0.0f;
};

bool appendError (juce::String& error, const juce::String& message)
{
    error = message;
    return false;
}

bool validateBrir (const std::shared_ptr<BrirData>& brir, const juce::String& name, juce::String& error)
{
    if (brir == nullptr)
        return appendError (error, name + " BRIR is missing.");

    if (! std::isfinite (brir->getSampleRate()) || brir->getSampleRate() <= 0.0)
        return appendError (error, name + " BRIR has an invalid sample rate.");

    const auto samples = brir->getNumSamples();
    if (samples < 4)
        return appendError (error, name + " BRIR has no samples.");

    for (int path = 0; path < 4; ++path)
    {
        const auto& channel = brir->getChannel ((ResponseChannel) path);
        if ((int) channel.size() != samples)
            return appendError (error, name + " BRIR channel lengths do not match.");

        auto pathPeak = 0.0f;
        for (const auto value : channel)
        {
            if (! std::isfinite (value))
                return appendError (error, name + " BRIR contains non-finite samples.");
            pathPeak = juce::jmax (pathPeak, std::abs (value));
        }

        if (pathPeak <= silenceThreshold)
            return appendError (error, name + " BRIR path " + juce::String (path)
                                      + " contains no usable impulse energy.");
    }

    return true;
}

bool validatePair (const std::shared_ptr<BrirData>& first,
                   const std::shared_ptr<BrirData>& second,
                   juce::String& error)
{
    if (! validateBrir (first, "First", error) || ! validateBrir (second, "Second", error))
        return false;

    if (std::abs (first->getSampleRate() - second->getSampleRate()) > 1.0e-6)
        return appendError (error, "BRIR sample rates do not match.");
    if (first->getNumSamples() != second->getNumSamples())
        return appendError (error, "BRIR sample counts do not match.");
    return true;
}

struct DirectEstimate
{
    bool valid = false;
    double sample = -1.0;
    double peakRelativeDb = -180.0;
    bool usedExpectedWindow = false;
};

double refinePeakSample (const std::vector<float>& signal, int sample)
{
    if (sample <= 0 || sample + 1 >= (int) signal.size())
        return (double) sample;

    const auto left = std::abs (signal[(size_t) (sample - 1)]);
    const auto centre = std::abs (signal[(size_t) sample]);
    const auto right = std::abs (signal[(size_t) (sample + 1)]);
    const auto denominator = left - 2.0 * centre + right;
    const auto offset = std::abs (denominator) > 1.0e-12
        ? juce::jlimit (-0.5, 0.5, 0.5 * (left - right) / denominator)
        : 0.0;
    return sample + offset;
}

bool isLocalMagnitudePeak (const std::vector<float>& signal, int sample) noexcept
{
    const auto magnitude = std::abs (signal[(size_t) sample]);
    return magnitude >= std::abs (signal[(size_t) (sample - 1)])
        && magnitude >= std::abs (signal[(size_t) (sample + 1)]);
}

DirectEstimate findDirectSample (const std::vector<float>& signal,
                                 double sampleRate,
                                 const BrirInterpolationOptions& options)
{
    auto globalPeak = 0.0f;
    for (const auto value : signal)
        globalPeak = juce::jmax (globalPeak, std::abs (value));

    if (options.expectedDirectSample >= 0.0)
    {
        DirectEstimate estimate;
        estimate.usedExpectedWindow = true;
        const auto start = juce::jlimit (
            1, (int) signal.size() - 2,
            (int) std::floor (options.expectedDirectSample
                              - options.directSearchBeforeSeconds * sampleRate));
        const auto end = juce::jlimit (
            start, (int) signal.size() - 2,
            (int) std::ceil (options.expectedDirectSample
                             + options.directSearchAfterSeconds * sampleRate));

        auto preWindowEnergy = 0.0;
        for (int i = 0; i < start; ++i)
            preWindowEnergy += (double) signal[(size_t) i] * signal[(size_t) i];
        const auto preWindowRms = start > 0 ? std::sqrt (preWindowEnergy / start) : 0.0;
        const auto relativeThreshold = globalPeak
            * (float) std::pow (10.0, options.minimumExpectedDirectPeakRelativeDb / 20.0);
        const auto threshold = juce::jmax (relativeThreshold,
                                           (float) (preWindowRms * 6.0));

        auto firstCandidate = -1;
        for (int i = start; i <= end; ++i)
        {
            if (std::abs (signal[(size_t) i]) >= threshold
                && isLocalMagnitudePeak (signal, i))
            {
                firstCandidate = i;
                break;
            }
        }

        if (firstCandidate < 0)
            return estimate;

        const auto clusterEnd = juce::jmin (
            end, firstCandidate + juce::jmax (1, (int) std::round (
                options.directWaveletClusterSeconds * sampleRate)));
        auto selected = firstCandidate;
        for (int i = firstCandidate + 1; i <= clusterEnd; ++i)
        {
            if (isLocalMagnitudePeak (signal, i)
                && std::abs (signal[(size_t) i]) > std::abs (signal[(size_t) selected]))
                selected = i;
        }

        estimate.valid = true;
        estimate.sample = refinePeakSample (signal, selected);
        estimate.peakRelativeDb = globalPeak > silenceThreshold
            ? 20.0 * std::log10 (juce::jmax ((double) std::abs (signal[(size_t) selected]),
                                             1.0e-30)
                                  / globalPeak)
            : -180.0;
        return estimate;
    }

    const auto threshold = globalPeak * 0.0316227766f; // -30 dB
    for (int i = 1; i + 1 < (int) signal.size(); ++i)
    {
        const auto magnitude = std::abs (signal[(size_t) i]);
        if (magnitude >= threshold
            && isLocalMagnitudePeak (signal, i))
        {
            return { true,
                     refinePeakSample (signal, i),
                     globalPeak > silenceThreshold
                         ? 20.0 * std::log10 (juce::jmax ((double) magnitude, 1.0e-30)
                                              / globalPeak)
                         : -180.0,
                     false };
        }
    }

    const auto peak = (int) std::distance (signal.begin(),
                                           std::max_element (signal.begin(), signal.end(), [] (float a, float b)
                                           {
                                               return std::abs (a) < std::abs (b);
                                           }));
    return { true, (double) peak, 0.0, false };
}

std::vector<float> makeZeroPhaseLowpass (const std::vector<float>& input, double sampleRate, double cutoffHz)
{
    const auto count = (int) input.size();
    if (count == 0 || cutoffHz <= 0.0 || cutoffHz >= sampleRate * 0.5)
        return input;

    // Offline forward/reverse second-order Butterworth. The reverse pass
    // removes phase delay; high = input - low remains exactly complementary.
    const auto q = 1.0 / std::sqrt (2.0);
    const auto omega = 2.0 * juce::MathConstants<double>::pi * cutoffHz / sampleRate;
    const auto alpha = std::sin (omega) / (2.0 * q);
    const auto cosine = std::cos (omega);
    const auto a0 = 1.0 + alpha;
    const auto b0 = ((1.0 - cosine) * 0.5) / a0;
    const auto b1 = (1.0 - cosine) / a0;
    const auto b2 = b0;
    const auto a1 = (-2.0 * cosine) / a0;
    const auto a2 = (1.0 - alpha) / a0;
    const auto run = [&] (const std::vector<float>& source)
    {
        std::vector<float> filtered (source.size());
        auto z1 = 0.0;
        auto z2 = 0.0;
        for (size_t i = 0; i < source.size(); ++i)
        {
            const auto y = b0 * source[i] + z1;
            z1 = b1 * source[i] - a1 * y + z2;
            z2 = b2 * source[i] - a2 * y;
            filtered[i] = (float) y;
        }
        return filtered;
    };
    const auto mirror = [count] (int sample)
    {
        while (sample < 0 || sample >= count)
            sample = sample < 0 ? -sample : 2 * count - 2 - sample;
        return sample;
    };
    const auto requestedPadding = std::ceil (3.0 * sampleRate / cutoffHz);
    const auto padding = requestedPadding >= (double) count - 1.0
        ? count - 1
        : juce::jmax (1, (int) requestedPadding);
    std::vector<float> padded ((size_t) (count + 2 * padding));
    for (int i = -padding; i < count + padding; ++i)
        padded[(size_t) (i + padding)] = input[(size_t) mirror (i)];
    auto forward = run (padded);
    std::reverse (forward.begin(), forward.end());
    auto reverse = run (forward);
    std::reverse (reverse.begin(), reverse.end());
    return std::vector<float> (reverse.begin() + padding, reverse.begin() + padding + count);
}

std::vector<Peak> findSalientPeaks (const std::vector<float>& high,
                                    int direct,
                                    int earlyEnd,
                                    int minimumSpacing,
                                    int maximumCount)
{
    auto maximum = 0.0f;
    for (int i = juce::jlimit (0, (int) high.size(), direct); i < earlyEnd; ++i)
        maximum = juce::jmax (maximum, std::abs (high[(size_t) i]));
    const auto threshold = maximum * 0.1f; // Early-reflection landmarks: -20 dB.

    std::vector<Peak> candidates;
    for (int i = juce::jmax (1, direct + 1); i + 1 < earlyEnd; ++i)
    {
        const auto magnitude = std::abs (high[(size_t) i]);
        if (magnitude >= threshold
            && magnitude >= std::abs (high[(size_t) (i - 1)])
            && magnitude >= std::abs (high[(size_t) (i + 1)]))
            candidates.push_back ({ i, magnitude });
    }

    std::sort (candidates.begin(), candidates.end(), [] (const Peak& a, const Peak& b)
    {
        return a.magnitude > b.magnitude;
    });

    std::vector<Peak> selected;
    for (const auto& candidate : candidates)
    {
        const auto tooClose = std::any_of (selected.begin(), selected.end(), [&] (const Peak& existing)
        {
            return std::abs (existing.sample - candidate.sample) < minimumSpacing;
        });
        if (! tooClose)
            selected.push_back (candidate);
        if ((int) selected.size() >= maximumCount)
            break;
    }

    std::sort (selected.begin(), selected.end(), [] (const Peak& a, const Peak& b)
    {
        return a.sample < b.sample;
    });
    return selected;
}

struct LandmarkMatch
{
    double first = 0.0;
    double second = 0.0;
    double target = 0.0;
};

std::vector<LandmarkMatch> matchLandmarks (const std::vector<Peak>& first,
                                           const std::vector<Peak>& second,
                                           double firstDirect,
                                           double secondDirect,
                                           double targetDirect,
                                           int earlyEnd,
                                           double sampleRate,
                                           double weight)
{
    std::vector<LandmarkMatch> matches;
    matches.push_back ({ firstDirect, secondDirect, targetDirect });

    // Ordered pairing prevents reflection-path crossing. A candidate must have
    // comparable direct-relative time (within 20 ms) and amplitude (within 20 dB).
    auto a = 0u;
    auto b = 0u;
    while (a < first.size() && b < second.size())
    {
        const auto firstRelative = first[a].sample - firstDirect;
        const auto secondRelative = second[b].sample - secondDirect;
        const auto timeDifference = std::abs (firstRelative - secondRelative);
        const auto amplitudeRatio = (double) juce::jmax (first[a].magnitude, 1.0e-12f)
                                  / (double) juce::jmax (second[b].magnitude, 1.0e-12f);
        const auto amplitudeDifferenceDb = std::abs (20.0 * std::log10 (amplitudeRatio));
        if (timeDifference <= 0.020 * sampleRate && amplitudeDifferenceDb <= 20.0)
        {
            const auto target = (1.0 - weight) * first[a].sample + weight * second[b].sample;
            if (target > matches.back().target && target < earlyEnd)
                matches.push_back ({ (double) first[a].sample, (double) second[b].sample, target });
            ++a;
            ++b;
        }
        else if (firstRelative < secondRelative)
        {
            ++a;
        }
        else
        {
            ++b;
        }
    }
    return matches;
}

float sampleWarped (const std::vector<float>& signal, double index)
{
    if (signal.empty())
        return 0.0f;
    if (index <= 0.0)
        return signal.front();
    const auto last = (int) signal.size() - 1;
    if (index >= last)
        return signal.back();
    const auto left = (int) std::floor (index);
    if (index == left) return signal[(size_t) left];
    if (left >= 31 && left + 32 <= last)
    {
        static const measurements::detail::CommonClockSampler sampler (1.0);
        return sampler.sample (signal, index);
    }
    const auto fraction = (float) (index - left);
    return signal[(size_t) left] + fraction * (signal[(size_t) (left + 1)] - signal[(size_t) left]);
}

float sampleWarpedZeroPadded (const std::vector<float>& signal, double index)
{
    if (signal.empty() || index < 0.0 || index > (double) signal.size() - 1.0)
        return 0.0f;

    return sampleWarped (signal, index);
}

std::vector<float> warpToTarget (const std::vector<float>& input,
                                 const std::vector<double>& sourceLandmarks,
                                 const std::vector<double>& targetLandmarks,
                                 int earlyEnd)
{
    std::vector<float> output ((size_t) earlyEnd, 0.0f);
    for (int target = 0; target < earlyEnd; ++target)
    {
        auto segment = 0u;
        while (segment + 1 < targetLandmarks.size() && target > targetLandmarks[segment + 1])
            ++segment;
        const auto next = juce::jmin ((int) segment + 1, (int) targetLandmarks.size() - 1);
        const auto fromTarget = targetLandmarks[segment];
        const auto toTarget = targetLandmarks[(size_t) next];
        const auto fromSource = sourceLandmarks[segment];
        const auto toSource = sourceLandmarks[(size_t) next];
        const auto fraction = toTarget > fromTarget + 1.0e-9
            ? (double) (target - fromTarget) / (double) (toTarget - fromTarget)
            : 0.0;
        output[(size_t) target] = sampleWarped (input, fromSource + fraction * (toSource - fromSource));
    }
    return output;
}

std::vector<float> alignWholeResponseToDirect (const std::vector<float>& input,
                                                double sourceDirect,
                                                double targetDirect)
{
    std::vector<float> aligned (input.size(), 0.0f);
    const auto sourceOffset = sourceDirect - targetDirect;
    for (size_t target = 0; target < aligned.size(); ++target)
        aligned[target] = sampleWarpedZeroPadded (input,
                                                  (double) target + sourceOffset);
    return aligned;
}

double rms (const std::vector<float>& samples, int first, int last)
{
    if (last <= first)
        return 0.0;
    auto sum = 0.0;
    for (int i = first; i < last; ++i)
        sum += (double) samples[(size_t) i] * samples[(size_t) i];
    return std::sqrt (sum / (last - first));
}

std::vector<float> blendLateTail (const std::vector<float>& first,
                                  const std::vector<float>& second,
                                  double weight,
                                  int seamStart,
                                  BrirInterpolationPathDiagnostics& diagnostics)
{
    std::vector<float> tail (first.size());
    const auto begin = juce::jlimit (0, (int) first.size(), seamStart);
    const auto firstRms = rms (first, begin, (int) first.size());
    const auto secondRms = rms (second, begin, (int) second.size());
    const auto targetRms = std::sqrt ((1.0 - weight) * firstRms * firstRms + weight * secondRms * secondRms);
    for (size_t i = 0; i < tail.size(); ++i)
        tail[i] = (float) ((1.0 - weight) * first[i] + weight * second[i]);

    const auto blendedRms = rms (tail, begin, (int) tail.size());
    if (targetRms > silenceThreshold && blendedRms < targetRms * 0.25)
    {
        const auto rmsTolerance = juce::jmax (1.0e-12,
                                              targetRms * 1.0e-9);
        auto useFirst = firstRms > secondRms + rmsTolerance;
        if (std::abs (firstRms - secondRms) <= rmsTolerance)
        {
            // At an exact midpoint, content ordering makes the fallback
            // invariant to endpoint argument order.
            useFirst = std::lexicographical_compare (second.begin(), second.end(),
                                                     first.begin(), first.end());
        }
        tail = useFirst ? first : second;
        diagnostics.usedNearestTailFallback = true;
    }
    else if (blendedRms > silenceThreshold && targetRms > silenceThreshold)
    {
        const auto gain = juce::jlimit (0.5, 2.0, targetRms / blendedRms);
        for (auto& sample : tail)
            sample = (float) (sample * gain);
    }
    return tail;
}

std::vector<float> interpolatePath (const std::vector<float>& first,
                                    const std::vector<float>& second,
                                    double sampleRate,
                                    double weight,
                                    const BrirInterpolationOptions& options,
                                    BrirInterpolationPathDiagnostics& diagnostics,
                                    int pathIndex,
                                    juce::String& error)
{
    const auto count = (int) first.size();
    const auto firstEstimate = findDirectSample (first, sampleRate, options);
    const auto secondEstimate = findDirectSample (second, sampleRate, options);
    if (! firstEstimate.valid || ! secondEstimate.valid)
    {
        error = "BRIR path " + juce::String (pathIndex)
              + " has no trustworthy direct arrival in the expected capture window ("
              + juce::String (options.expectedDirectSample, 1) + " samples).";
        return {};
    }
    const auto firstDirect = firstEstimate.sample;
    const auto secondDirect = secondEstimate.sample;
    const auto configuredEarlyLength = (int) std::round (options.earlyWindowSeconds * sampleRate);
    const auto earlyEnd = juce::jlimit (2, count,
                                        (int) std::ceil (juce::jmax (firstDirect, secondDirect)
                                                        + configuredEarlyLength));
    const auto overlap = juce::jlimit (1, earlyEnd - 1, (int) std::round (options.earlyLateOverlapSeconds * sampleRate));
    const auto seamStart = earlyEnd - overlap;
    const auto targetDirect = (1.0 - weight) * firstDirect + weight * secondDirect;
    diagnostics.firstDirectSample = firstDirect;
    diagnostics.secondDirectSample = secondDirect;
    diagnostics.interpolatedDirectSample = targetDirect;
    diagnostics.firstDirectPeakRelativeDb = firstEstimate.peakRelativeDb;
    diagnostics.secondDirectPeakRelativeDb = secondEstimate.peakRelativeDb;
    diagnostics.usedExpectedDirectWindow = firstEstimate.usedExpectedWindow
                                        && secondEstimate.usedExpectedWindow;

    const auto firstLow = makeZeroPhaseLowpass (first, sampleRate, options.lowHighSplitHz);
    const auto secondLow = makeZeroPhaseLowpass (second, sampleRate, options.lowHighSplitHz);
    std::vector<float> firstHigh ((size_t) count), secondHigh ((size_t) count);
    for (int i = 0; i < count; ++i)
    {
        firstHigh[(size_t) i] = first[(size_t) i] - firstLow[(size_t) i];
        secondHigh[(size_t) i] = second[(size_t) i] - secondLow[(size_t) i];
    }

    const auto minimumSpacing = juce::jmax (1, (int) std::round (options.minimumLandmarkSpacingSeconds * sampleRate));
    const auto firstPeaks = findSalientPeaks (firstHigh, (int) std::ceil (firstDirect), earlyEnd,
                                              minimumSpacing, options.maximumEarlyLandmarks);
    const auto secondPeaks = findSalientPeaks (secondHigh, (int) std::ceil (secondDirect), earlyEnd,
                                               minimumSpacing, options.maximumEarlyLandmarks);
    const auto matches = matchLandmarks (firstPeaks, secondPeaks, firstDirect, secondDirect, targetDirect,
                                         earlyEnd, sampleRate, weight);
    diagnostics.matchedLandmarkCount = (int) matches.size() - 1;
    diagnostics.usedLandmarkWarp = matches.size() > 1;
    diagnostics.usedDirectAlignmentFallback = ! diagnostics.usedLandmarkWarp;

    std::vector<double> firstLandmarks { 0.0 }, secondLandmarks { 0.0 }, targetLandmarks { 0.0 };
    for (const auto& match : matches)
    {
        if (match.first > firstLandmarks.back() && match.second > secondLandmarks.back() && match.target > targetLandmarks.back())
        {
            firstLandmarks.push_back (match.first);
            secondLandmarks.push_back (match.second);
            targetLandmarks.push_back (match.target);
        }
    }
    if (firstLandmarks.back() < earlyEnd - 1
        && secondLandmarks.back() < earlyEnd - 1
        && targetLandmarks.back() < earlyEnd - 1)
    {
        firstLandmarks.push_back (earlyEnd - 1);
        secondLandmarks.push_back (earlyEnd - 1);
        targetLandmarks.push_back (earlyEnd - 1);
    }

    // Low and high both share direct-arrival mapping; only high receives the
    // additional early-reflection landmarks.
    const std::vector<double> firstDirectMap { 0.0, firstDirect, (double) earlyEnd - 1.0 };
    const std::vector<double> secondDirectMap { 0.0, secondDirect, (double) earlyEnd - 1.0 };
    const std::vector<double> targetDirectMap { 0.0, targetDirect, (double) earlyEnd - 1.0 };
    const auto firstLowWarped = warpToTarget (firstLow, firstDirectMap, targetDirectMap, earlyEnd);
    const auto secondLowWarped = warpToTarget (secondLow, secondDirectMap, targetDirectMap, earlyEnd);
    const auto firstHighWarped = warpToTarget (firstHigh, firstLandmarks, targetLandmarks, earlyEnd);
    const auto secondHighWarped = warpToTarget (secondHigh, secondLandmarks, targetLandmarks, earlyEnd);
    const auto firstTailAligned = alignWholeResponseToDirect (first, firstDirect,
                                                              targetDirect);
    const auto secondTailAligned = alignWholeResponseToDirect (second, secondDirect,
                                                               targetDirect);
    const auto tail = blendLateTail (firstTailAligned, secondTailAligned, weight, seamStart, diagnostics);

    std::vector<float> output ((size_t) count);
    for (int i = 0; i < earlyEnd; ++i)
    {
        const auto early = (float) ((1.0 - weight) * (firstLowWarped[(size_t) i] + firstHighWarped[(size_t) i])
                                  + weight * (secondLowWarped[(size_t) i] + secondHighWarped[(size_t) i]));
        if (i < seamStart)
        {
            output[(size_t) i] = early;
        }
        else
        {
            const auto phase = overlap > 1
                ? (double) (i - seamStart) / (double) (overlap - 1)
                : 1.0;
            const auto tailWeight = 0.5 - 0.5 * std::cos (juce::MathConstants<double>::pi * phase);
            output[(size_t) i] = (float) ((1.0 - tailWeight) * early + tailWeight * tail[(size_t) i]);
        }
    }
    std::copy (tail.begin() + earlyEnd, tail.end(), output.begin() + earlyEnd);
    return output;
}
} // namespace

bool validateBrirInterpolationOptions (const BrirInterpolationOptions& options,
                                       double sampleRate,
                                       int numSamples,
                                       juce::String& error)
{
    const auto sampleProductIsSafe = [sampleRate] (double seconds)
    {
        return std::isfinite (seconds)
            && seconds * sampleRate
                   <= (double) std::numeric_limits<int>::max() / 4.0;
    };
    if (! std::isfinite (sampleRate) || sampleRate <= 0.0 || numSamples < 4
        || ! std::isfinite (options.expectedDirectSample) || options.expectedDirectSample < -1.0
        || (options.expectedDirectSample >= 0.0
            && options.expectedDirectSample >= numSamples)
        || ! std::isfinite (options.directSearchBeforeSeconds) || options.directSearchBeforeSeconds < 0.0
        || ! std::isfinite (options.directSearchAfterSeconds) || options.directSearchAfterSeconds < 0.0
        || options.directSearchBeforeSeconds + options.directSearchAfterSeconds <= 0.0
        || ! sampleProductIsSafe (options.directSearchBeforeSeconds)
        || ! sampleProductIsSafe (options.directSearchAfterSeconds)
        || ! std::isfinite (options.directWaveletClusterSeconds) || options.directWaveletClusterSeconds <= 0.0
        || ! sampleProductIsSafe (options.directWaveletClusterSeconds)
        || ! std::isfinite (options.minimumExpectedDirectPeakRelativeDb)
        || options.minimumExpectedDirectPeakRelativeDb < -120.0
        || options.minimumExpectedDirectPeakRelativeDb > 0.0
        || ! std::isfinite (options.earlyWindowSeconds) || options.earlyWindowSeconds <= 0.0
        || ! sampleProductIsSafe (options.earlyWindowSeconds)
        || ! std::isfinite (options.lowHighSplitHz) || options.lowHighSplitHz <= 0.0
        || options.lowHighSplitHz >= sampleRate * 0.5
        || ! std::isfinite (options.earlyLateOverlapSeconds) || options.earlyLateOverlapSeconds <= 0.0
        || options.earlyLateOverlapSeconds >= options.earlyWindowSeconds
        || ! sampleProductIsSafe (options.earlyLateOverlapSeconds)
        || options.maximumEarlyLandmarks < 1
        || options.maximumEarlyLandmarks > 256
        || ! std::isfinite (options.minimumLandmarkSpacingSeconds) || options.minimumLandmarkSpacingSeconds <= 0.0
        || ! sampleProductIsSafe (options.minimumLandmarkSpacingSeconds))
    {
        error = "BRIR interpolation options are invalid.";
        return false;
    }
    return true;
}

BrirInterpolationResult interpolateBrir (const std::shared_ptr<BrirData>& first,
                                          const std::shared_ptr<BrirData>& second,
                                          double weight,
                                          BrirInterpolationOptions options)
{
    BrirInterpolationResult result;
    if (! std::isfinite (weight) || weight < 0.0 || weight > 1.0)
    {
        result.error = "BRIR interpolation weight must be finite and within [0, 1].";
        return result;
    }
    if (! validatePair (first, second, result.error))
        return result;
    if (! validateBrirInterpolationOptions (
            options, first->getSampleRate(), first->getNumSamples(), result.error))
        return result;

    if (weight == 0.0)
    {
        result.brir = first;
        return result;
    }
    if (weight == 1.0)
    {
        result.brir = second;
        return result;
    }

    std::array<std::vector<float>, 4> channels;
    for (int path = 0; path < 4; ++path)
    {
        channels[(size_t) path] = interpolatePath (first->getChannel ((ResponseChannel) path),
                                                   second->getChannel ((ResponseChannel) path),
                                                   first->getSampleRate(), weight, options,
                                                   result.diagnostics.paths[(size_t) path],
                                                   path, result.error);
        if (result.error.isNotEmpty())
            return result;
        if (result.diagnostics.paths[(size_t) path].usedDirectAlignmentFallback)
            result.diagnostics.warning += "Path " + juce::String (path) + " used direct-arrival fallback. ";
        if (result.diagnostics.paths[(size_t) path].firstDirectPeakRelativeDb < -40.0
            || result.diagnostics.paths[(size_t) path].secondDirectPeakRelativeDb < -40.0)
            result.diagnostics.warning += "Path " + juce::String (path)
                                        + " has a low-level direct arrival. ";
    }
    result.brir = BrirData::createFromChannels ("Interpolated BRIR", first->getSampleRate(), std::move (channels));
    return result;
}

InterpolatedBrirBankResult buildInterpolatedLateralBrirBank (const std::shared_ptr<BrirData>& left,
                                                              const std::shared_ptr<BrirData>& centre,
                                                              const std::shared_ptr<BrirData>& right,
                                                              int subdivisionsPerSpan,
                                                              BrirInterpolationOptions options)
{
    InterpolatedBrirBankResult result;
    if (subdivisionsPerSpan < 1 || subdivisionsPerSpan > 64)
    {
        result.error = "BRIR bank subdivisions per span must be within [1, 64].";
        return result;
    }
    if (! validatePair (left, centre, result.error) || ! validatePair (centre, right, result.error))
        return result;

    const auto appendNode = [&] (double position, const std::shared_ptr<BrirData>& brir, bool measured,
                                  const BrirInterpolationDiagnostics& diagnostics = {})
    {
        result.nodes.push_back ({ position, brir, measured, diagnostics });
        if (! measured)
        {
            ++result.virtualNodeCount;
            for (const auto& path : diagnostics.paths)
            {
                result.landmarkWarpedPathCount += path.usedLandmarkWarp ? 1 : 0;
                result.directAlignmentFallbackPathCount += path.usedDirectAlignmentFallback ? 1 : 0;
                result.nearestTailFallbackPathCount += path.usedNearestTailFallback ? 1 : 0;
            }
        }
    };
    appendNode (-1.0, left, true);
    for (int division = 1; division <= subdivisionsPerSpan; ++division)
    {
        const auto weight = (double) division / (double) subdivisionsPerSpan;
        const auto position = -1.0 + weight;
        if (division == subdivisionsPerSpan)
        {
            appendNode (0.0, centre, true);
            continue;
        }
        auto interpolation = interpolateBrir (left, centre, weight, options);
        if (! interpolation)
        {
            result.error = "Could not interpolate L-to-C virtual BRIR: " + interpolation.error;
            result.nodes.clear();
            return result;
        }
        appendNode (position, interpolation.brir, false, interpolation.diagnostics);
    }
    for (int division = 1; division <= subdivisionsPerSpan; ++division)
    {
        const auto weight = (double) division / (double) subdivisionsPerSpan;
        const auto position = weight;
        if (division == subdivisionsPerSpan)
        {
            appendNode (1.0, right, true);
            continue;
        }
        auto interpolation = interpolateBrir (centre, right, weight, options);
        if (! interpolation)
        {
            result.error = "Could not interpolate C-to-R virtual BRIR: " + interpolation.error;
            result.nodes.clear();
            return result;
        }
        appendNode (position, interpolation.brir, false, interpolation.diagnostics);
    }
    result.diagnosticsSummary = juce::String (result.virtualNodeCount) + " virtual BRIR nodes; "
                              + juce::String (result.landmarkWarpedPathCount) + " path landmark warps; "
                              + juce::String (result.directAlignmentFallbackPathCount) + " direct-arrival fallbacks; "
                              + juce::String (result.nearestTailFallbackPathCount) + " nearest-tail fallbacks.";
    return result;
}
} // namespace xtc
