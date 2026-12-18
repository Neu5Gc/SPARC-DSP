#include "HybridBrtfField.h"

#include "BrirConditioning.h"
#include "HybridBrtfAlignmentPolicy.h"
#include "Dsp/FractionalDelay.h"

#include <algorithm>
#include <cmath>

namespace xtc
{
namespace
{
constexpr double positionTolerance = 1.0e-9;
constexpr float usableEnergyFloor = 1.0e-12f;
constexpr double maximumDiscardedAlignmentEnergyFraction = 1.0e-3;

struct DirectPathFit
{
    double hrirToMeasuredOffsetSamples = 0.0;
    double gain = 0.0;
    double correlation = 0.0;
    bool valid = false;
};

struct PreparedAnchor
{
    HybridBrtfAnchor source;
    std::array<DirectPathFit, 4> directFits;
    std::shared_ptr<BrirData> residual;
};

bool validateBrir (const std::shared_ptr<BrirData>& brir,
                   double expectedSampleRate,
                   int expectedSamples,
                   juce::String& error)
{
    if (brir == nullptr
        || ! std::isfinite (brir->getSampleRate())
        || brir->getSampleRate() <= 0.0
        || brir->getNumSamples() < 8)
    {
        error = "Hybrid BRTF anchor contains an invalid BRIR.";
        return false;
    }
    if (expectedSampleRate > 0.0
        && std::abs (brir->getSampleRate() - expectedSampleRate) > 1.0e-6)
    {
        error = "Hybrid BRTF anchor BRIR sample rates do not match.";
        return false;
    }
    if (expectedSamples > 0 && brir->getNumSamples() != expectedSamples)
    {
        error = "Hybrid BRTF anchor BRIR lengths do not match.";
        return false;
    }

    for (int path = 0; path < 4; ++path)
    {
        const auto& channel = brir->getChannel ((ResponseChannel) path);
        if ((int) channel.size() != brir->getNumSamples())
        {
            error = "Hybrid BRTF anchor has inconsistent channel lengths.";
            return false;
        }
        auto peak = 0.0f;
        for (const auto sample : channel)
        {
            if (! std::isfinite ((double) sample))
            {
                error = "Hybrid BRTF anchor contains non-finite samples.";
                return false;
            }
            peak = juce::jmax (peak, std::abs (sample));
        }
        if (peak <= usableEnergyFloor)
        {
            error = "Hybrid BRTF anchor contains an empty response path.";
            return false;
        }
    }
    return true;
}

double findDirectPeak (const std::vector<float>& samples,
                       double sampleRate,
                       const HybridBrtfOptions& options)
{
    if (samples.size() < 3)
        return -1.0;

    auto globalPeak = 0.0f;
    for (const auto sample : samples)
        globalPeak = juce::jmax (globalPeak, std::abs (sample));
    if (globalPeak <= usableEnergyFloor)
        return -1.0;

    int start = 1;
    int end = (int) samples.size() - 2;
    if (options.expectedDirectSample >= 0.0)
    {
        start = juce::jlimit (
            1, end,
            (int) std::floor (options.expectedDirectSample
                              - options.directSearchBeforeSeconds * sampleRate));
        end = juce::jlimit (
            start, (int) samples.size() - 2,
            (int) std::ceil (options.expectedDirectSample
                             + options.directSearchAfterSeconds * sampleRate));
    }

    const auto threshold = options.expectedDirectSample >= 0.0
        ? globalPeak * 0.001f
        : globalPeak * 0.0316227766f;
    for (int sample = start; sample <= end; ++sample)
    {
        const auto magnitude = std::abs (samples[(size_t) sample]);
        if (magnitude >= threshold
            && magnitude >= std::abs (samples[(size_t) sample - 1])
            && magnitude >= std::abs (samples[(size_t) sample + 1]))
        {
            const auto left = std::abs (samples[(size_t) sample - 1]);
            const auto centre = magnitude;
            const auto right = std::abs (samples[(size_t) sample + 1]);
            const auto denominator = left - 2.0 * centre + right;
            const auto offset = std::abs (denominator) > 1.0e-12
                ? juce::jlimit (-0.5, 0.5, 0.5 * (left - right) / denominator)
                : 0.0;
            return sample + offset;
        }
    }
    return -1.0;
}

bool alignIntoMeasuredWindow (const std::vector<float>& source,
                              int outputSamples,
                              double delaySamples,
                              std::vector<float>& aligned)
{
    aligned.clear();
    if (source.empty() || outputSamples < 1
        || ! std::isfinite (delaySamples))
        return false;

    const auto roundedDelayAsDouble = std::ceil (std::abs (delaySamples));
    if (! std::isfinite (roundedDelayAsDouble)
        || roundedDelayAsDouble
               > (double) hybrid_brtf_detail::maximumAlignmentFftSamples)
        return false;

    const auto roundedDelay = (std::int64_t) roundedDelayAsDouble;
    if (! hybrid_brtf_detail::hasSafeAlignmentCapacity (
            outputSamples, roundedDelay))
        return false;

    const auto guard = (int) roundedDelay + 16;
    const auto workSamples = outputSamples + 2 * guard;
    std::vector<float> working ((size_t) workSamples, 0.0f);
    std::copy_n (source.begin(),
                 juce::jmin ((int) source.size(), outputSamples),
                 working.begin() + guard);
    auto shifted = dsp::applyFractionalDelaySamples (working, delaySamples);

    auto totalEnergy = 0.0;
    auto retainedEnergy = 0.0;
    for (int sample = 0; sample < workSamples; ++sample)
    {
        const auto value = (double) shifted[(size_t) sample];
        const auto sampleEnergy = value * value;
        totalEnergy += sampleEnergy;
        if (sample >= guard && sample < guard + outputSamples)
            retainedEnergy += sampleEnergy;
    }
    if (! std::isfinite (totalEnergy) || ! std::isfinite (retainedEnergy)
        || totalEnergy <= (double) usableEnergyFloor * usableEnergyFloor
        || totalEnergy - retainedEnergy
               > totalEnergy * maximumDiscardedAlignmentEnergyFraction)
        return false;

    aligned.assign (shifted.begin() + guard,
                    shifted.begin() + guard + outputSamples);
    return true;
}

const std::vector<float>& earForPath (const PersonalHrirSample& sample,
                                      int path) noexcept
{
    return path == (int) ResponseChannel::leftSpeakerToLeftEar
            || path == (int) ResponseChannel::rightSpeakerToLeftEar
        ? sample.leftEar
        : sample.rightEar;
}

int speakerForPath (int path) noexcept
{
    return path <= (int) ResponseChannel::leftSpeakerToRightEar ? 0 : 1;
}

DirectPathFit fitDirectPath (const std::vector<float>& measured,
                             const std::vector<float>& hrir,
                             double sampleRate,
                             const HybridBrtfOptions& options,
                             std::vector<float>& renderedDirect)
{
    DirectPathFit fit;
    const auto measuredPeak = findDirectPeak (measured, sampleRate, options);
    if (measuredPeak < 0.0 || hrir.empty())
        return fit;

    const auto hrirPeak = (double) findPeakIndex (hrir);
    fit.hrirToMeasuredOffsetSamples = measuredPeak - hrirPeak;
    std::vector<float> aligned;
    if (! alignIntoMeasuredWindow (
            hrir, (int) measured.size(),
            fit.hrirToMeasuredOffsetSamples, aligned))
        return fit;

    const auto first = juce::jlimit (
        0, (int) measured.size(),
        (int) std::floor (measuredPeak) - options.directFitSamplesBefore);
    const auto last = juce::jlimit (
        first + 1, (int) measured.size(),
        (int) std::ceil (measuredPeak) + options.directFitSamplesAfter + 1);
    auto dot = 0.0;
    auto hrirEnergy = 0.0;
    auto measuredEnergy = 0.0;
    for (int sample = first; sample < last; ++sample)
    {
        dot += (double) aligned[(size_t) sample] * measured[(size_t) sample];
        hrirEnergy += (double) aligned[(size_t) sample] * aligned[(size_t) sample];
        measuredEnergy += (double) measured[(size_t) sample] * measured[(size_t) sample];
    }
    if (hrirEnergy <= 1.0e-18 || measuredEnergy <= 1.0e-18)
        return fit;

    fit.gain = dot / hrirEnergy;
    fit.correlation = std::abs (dot) / std::sqrt (hrirEnergy * measuredEnergy);
    fit.valid = std::isfinite (fit.gain)
        && std::isfinite (fit.correlation)
        && std::abs (fit.gain) > 1.0e-8
        && std::abs (fit.gain) <= options.maximumAbsoluteDirectGain
        && fit.correlation >= options.minimumDirectCorrelation;
    if (! fit.valid)
        return fit;

    renderedDirect.resize (aligned.size());
    for (size_t sample = 0; sample < aligned.size(); ++sample)
        renderedDirect[sample] = (float) (fit.gain * aligned[sample]);
    return fit;
}

double interpolateAngle (double first, double second, double weight) noexcept
{
    auto delta = std::fmod (second - first, 360.0);
    if (delta > 180.0)
        delta -= 360.0;
    else if (delta < -180.0)
        delta += 360.0;
    return first + weight * delta;
}

juce::String pathName (int path)
{
    static constexpr std::array<const char*, 4> names {
        "FLL", "FLR", "FRL", "FRR"
    };
    return names[(size_t) juce::jlimit (0, 3, path)];
}

std::shared_ptr<BrirData> interpolateResidualLinearly (
    const std::shared_ptr<BrirData>& first,
    const std::shared_ptr<BrirData>& second,
    double weight)
{
    if (first == nullptr || second == nullptr
        || first->getNumSamples() != second->getNumSamples()
        || std::abs (first->getSampleRate() - second->getSampleRate()) > 1.0e-6)
        return {};

    std::array<std::vector<float>, 4> channels;
    for (int path = 0; path < 4; ++path)
    {
        const auto& a = first->getChannel ((ResponseChannel) path);
        const auto& b = second->getChannel ((ResponseChannel) path);
        channels[(size_t) path].resize (a.size());
        for (size_t sample = 0; sample < a.size(); ++sample)
        {
            const auto value = (1.0 - weight) * a[sample] + weight * b[sample];
            if (! std::isfinite (value))
                return {};
            channels[(size_t) path][sample] = (float) value;
        }
    }
    return BrirData::createFromChannels (
        "Linearly interpolated room residual",
        first->getSampleRate(),
        std::move (channels));
}
} // namespace

struct HybridBrtfField::Impl
{
    std::vector<PreparedAnchor> anchors;
    std::shared_ptr<const PersonalHrirProfile> personalHrir;
    HybridBrtfOptions options;
    bool hybridReady = false;
    juce::String warning;
};

HybridBrtfField::HybridBrtfField (std::shared_ptr<const Impl> newImpl)
    : impl (std::move (newImpl))
{
}

HybridBrtfBuildResult HybridBrtfField::build (
    std::vector<HybridBrtfAnchor> anchors,
    std::shared_ptr<const PersonalHrirProfile> personalHrir,
    HybridBrtfOptions options)
{
    HybridBrtfBuildResult result;
    if (anchors.size() < 2)
    {
        result.error = "Hybrid BRTF field requires at least two measured BRIR anchors.";
        return result;
    }
    if (! std::isfinite (options.expectedDirectSample)
        || options.expectedDirectSample < -1.0
        || ! std::isfinite (options.directSearchBeforeSeconds)
        || ! std::isfinite (options.directSearchAfterSeconds)
        || options.directSearchBeforeSeconds < 0.0
        || options.directSearchAfterSeconds <= 0.0
        || options.directFitSamplesBefore < 0
        || options.directFitSamplesAfter < 1
        || ! std::isfinite (options.minimumDirectCorrelation)
        || options.minimumDirectCorrelation < 0.0
        || options.minimumDirectCorrelation > 1.0
        || ! std::isfinite (options.maximumAbsoluteDirectGain)
        || options.maximumAbsoluteDirectGain <= 0.0)
    {
        result.error = "Hybrid BRTF fitting options are invalid.";
        return result;
    }

    for (const auto& anchor : anchors)
    {
        if (! std::isfinite (anchor.normalizedLateralPosition)
            || anchor.normalizedLateralPosition < -1.0
            || anchor.normalizedLateralPosition > 1.0
            || ! std::isfinite (anchor.loudspeakerAzimuthDegrees[0])
            || ! std::isfinite (anchor.loudspeakerAzimuthDegrees[1]))
        {
            result.error = "Hybrid BRTF anchor positions or azimuths are invalid.";
            return result;
        }
    }

    std::sort (anchors.begin(), anchors.end(),
               [] (const auto& a, const auto& b)
               {
                   return a.normalizedLateralPosition < b.normalizedLateralPosition;
               });
    const auto sampleRate = anchors.front().brir != nullptr
        ? anchors.front().brir->getSampleRate() : 0.0;
    const auto numSamples = anchors.front().brir != nullptr
        ? anchors.front().brir->getNumSamples() : 0;
    for (size_t index = 0; index < anchors.size(); ++index)
    {
        const auto& anchor = anchors[index];
        if ((index > 0
                && anchor.normalizedLateralPosition
                       - anchors[index - 1].normalizedLateralPosition
                       <= positionTolerance)
            || ! validateBrir (anchor.brir, sampleRate, numSamples, result.error))
        {
            if (result.error.isEmpty())
                result.error = "Hybrid BRTF anchor positions or azimuths are invalid.";
            return result;
        }
    }
    const auto maximumSafeSeconds = (double) std::numeric_limits<int>::max()
                                  / (4.0 * sampleRate);
    if ((options.expectedDirectSample >= 0.0
         && options.expectedDirectSample >= numSamples)
        || options.directSearchBeforeSeconds > maximumSafeSeconds
        || options.directSearchAfterSeconds > maximumSafeSeconds
        || options.directFitSamplesBefore >= numSamples
        || options.directFitSamplesAfter >= numSamples
        || ! validateBrirInterpolationOptions (
            options.brirInterpolation, sampleRate, numSamples, result.error))
    {
        if (result.error.isEmpty())
            result.error = "Hybrid BRTF fitting windows are invalid for the measured BRIR.";
        return result;
    }

    auto state = std::make_shared<Impl>();
    state->options = options;
    state->personalHrir = std::move (personalHrir);
    state->anchors.resize (anchors.size());
    for (size_t index = 0; index < anchors.size(); ++index)
        state->anchors[index].source = std::move (anchors[index]);

    if (state->personalHrir == nullptr)
    {
        state->warning = "Personal HRIR is not loaded; BRIR-only interpolation remains active.";
        result.warning = state->warning;
        result.field = std::shared_ptr<HybridBrtfField> (
            new HybridBrtfField (std::move (state)));
        return result;
    }
    if (std::abs (state->personalHrir->getSampleRate() - sampleRate) > 1.0e-6)
    {
        state->warning = "Personal HRIR and measured BRIR sample rates differ; using BRIR-only interpolation.";
        result.warning = state->warning;
        result.field = std::shared_ptr<HybridBrtfField> (
            new HybridBrtfField (std::move (state)));
        return result;
    }
    if (state->personalHrir->getRenderedIrLength() > numSamples)
    {
        state->warning = "Rendered personal HRIR is longer than the measured BRIR; using BRIR-only interpolation.";
        result.warning = state->warning;
        result.field = std::shared_ptr<HybridBrtfField> (
            new HybridBrtfField (std::move (state)));
        return result;
    }

    for (auto& anchor : state->anchors)
    {
        std::array<PersonalHrirSample, 2> speakerResponses {
            state->personalHrir->sampleHorizontal (
                anchor.source.loudspeakerAzimuthDegrees[0]),
            state->personalHrir->sampleHorizontal (
                anchor.source.loudspeakerAzimuthDegrees[1])
        };
        if (! speakerResponses[0] || ! speakerResponses[1])
        {
            state->warning = "A measured speaker direction is outside the personal HRIR field; using BRIR-only interpolation.";
            result.warning = state->warning;
            result.field = std::shared_ptr<HybridBrtfField> (
                new HybridBrtfField (std::move (state)));
            return result;
        }

        std::array<std::vector<float>, 4> residualChannels;
        for (int path = 0; path < 4; ++path)
        {
            const auto& measured = anchor.source.brir->getChannel (
                (ResponseChannel) path);
            std::vector<float> direct;
            anchor.directFits[(size_t) path] = fitDirectPath (
                measured,
                earForPath (speakerResponses[(size_t) speakerForPath (path)], path),
                sampleRate,
                options,
                direct);
            if (! anchor.directFits[(size_t) path].valid)
            {
                state->warning = "Personal direct fit failed for " + pathName (path)
                               + "; using BRIR-only interpolation.";
                result.warning = state->warning;
                result.field = std::shared_ptr<HybridBrtfField> (
                    new HybridBrtfField (std::move (state)));
                return result;
            }

            residualChannels[(size_t) path].resize (measured.size());
            for (size_t sample = 0; sample < measured.size(); ++sample)
                residualChannels[(size_t) path][sample] = measured[sample] - direct[sample];
        }
        anchor.residual = BrirData::createFromChannels (
            "Personal HRIR room residual",
            sampleRate,
            std::move (residualChannels));
    }

    state->hybridReady = true;
    result.field = std::shared_ptr<HybridBrtfField> (
        new HybridBrtfField (std::move (state)));
    return result;
}

HybridBrtfEvaluationResult HybridBrtfField::evaluate (
    double position,
    HybridBrtfEvaluationMode mode) const
{
    HybridBrtfEvaluationResult result;
    if (impl == nullptr
        || ! std::isfinite (position)
        || impl->anchors.size() < 2
        || position < impl->anchors.front().source.normalizedLateralPosition
        || position > impl->anchors.back().source.normalizedLateralPosition)
    {
        result.error = "Requested lateral position is outside the measured hybrid BRTF field.";
        return result;
    }

    for (const auto& anchor : impl->anchors)
    {
        if (std::abs (position - anchor.source.normalizedLateralPosition)
            <= positionTolerance)
        {
            result.brir = anchor.source.brir;
            result.diagnostics = "Exact measured BRIR anchor.";
            return result;
        }
    }

    const auto upper = std::upper_bound (
        impl->anchors.begin(), impl->anchors.end(), position,
        [] (double value, const PreparedAnchor& anchor)
        {
            return value < anchor.source.normalizedLateralPosition;
        });
    const auto& second = *upper;
    const auto& first = *(upper - 1);
    const auto weight = (position - first.source.normalizedLateralPosition)
                      / (second.source.normalizedLateralPosition
                         - first.source.normalizedLateralPosition);

    const auto baseline = interpolateBrir (
        first.source.brir,
        second.source.brir,
        weight,
        impl->options.brirInterpolation);
    if (! baseline)
    {
        result.error = "BRIR-only fallback failed: " + baseline.error;
        return result;
    }
    if (mode == HybridBrtfEvaluationMode::brirOnly)
    {
        result.brir = baseline.brir;
        result.diagnostics = "Explicit BRIR-only interpolation.";
        return result;
    }
    if (! impl->hybridReady)
    {
        result.brir = baseline.brir;
        result.fellBackToBrirOnly = true;
        result.diagnostics = impl->warning;
        return result;
    }

    std::array<PersonalHrirSample, 2> speakerResponses;
    for (int speaker = 0; speaker < 2; ++speaker)
    {
        const auto azimuth = interpolateAngle (
            first.source.loudspeakerAzimuthDegrees[(size_t) speaker],
            second.source.loudspeakerAzimuthDegrees[(size_t) speaker],
            weight);
        speakerResponses[(size_t) speaker] =
            impl->personalHrir->sampleHorizontal (azimuth);
        if (! speakerResponses[(size_t) speaker])
        {
            result.brir = baseline.brir;
            result.fellBackToBrirOnly = true;
            result.diagnostics = "Virtual speaker direction is outside the personal HRIR field.";
            return result;
        }
    }

    auto residualOptions = impl->options.brirInterpolation;
    residualOptions.expectedDirectSample = -1.0;
    const auto alignedResidual = interpolateBrir (
        first.residual,
        second.residual,
        weight,
        residualOptions);
    auto residualBrir = alignedResidual.brir;
    if (residualBrir == nullptr)
        residualBrir = interpolateResidualLinearly (
            first.residual, second.residual, weight);
    if (residualBrir == nullptr)
    {
        result.brir = baseline.brir;
        result.fellBackToBrirOnly = true;
        result.diagnostics = "Room-residual interpolation failed: "
                           + alignedResidual.error;
        return result;
    }

    const auto sampleCount = first.source.brir->getNumSamples();
    std::array<std::vector<float>, 4> channels;
    for (int path = 0; path < 4; ++path)
    {
        const auto& firstFit = first.directFits[(size_t) path];
        const auto& secondFit = second.directFits[(size_t) path];
        const auto offset = (1.0 - weight) * firstFit.hrirToMeasuredOffsetSamples
                          + weight * secondFit.hrirToMeasuredOffsetSamples;
        const auto gain = (1.0 - weight) * firstFit.gain
                        + weight * secondFit.gain;
        std::vector<float> direct;
        if (! alignIntoMeasuredWindow (
                earForPath (
                    speakerResponses[(size_t) speakerForPath (path)], path),
                sampleCount, offset, direct))
        {
            result.brir = baseline.brir;
            result.fellBackToBrirOnly = true;
            result.diagnostics =
                "Personal HRIR alignment would discard energy outside the measured BRIR window.";
            return result;
        }

        const auto& room = residualBrir->getChannel ((ResponseChannel) path);
        channels[(size_t) path].resize ((size_t) sampleCount);
        for (int sample = 0; sample < sampleCount; ++sample)
        {
            const auto value = room[(size_t) sample] + (float) gain * direct[(size_t) sample];
            if (! std::isfinite ((double) value))
            {
                result.brir = baseline.brir;
                result.fellBackToBrirOnly = true;
                result.diagnostics = "Hybrid reconstruction produced a non-finite sample.";
                return result;
            }
            channels[(size_t) path][(size_t) sample] = value;
        }
    }

    result.brir = BrirData::createFromChannels (
        "Personal HRIR + measured room residual",
        first.source.brir->getSampleRate(),
        std::move (channels));
    result.usedPersonalHrir = true;
    result.diagnostics = "Personal direct HRIR reconstructed over an interpolated measured room residual.";
    return result;
}

bool HybridBrtfField::isHybridReady() const noexcept
{
    return impl != nullptr && impl->hybridReady;
}

int HybridBrtfField::getAnchorCount() const noexcept
{
    return impl != nullptr ? (int) impl->anchors.size() : 0;
}

juce::String HybridBrtfField::describe() const
{
    if (impl == nullptr)
        return "Hybrid BRTF field is unavailable.";
    return "Hybrid BRTF field: " + juce::String ((int) impl->anchors.size())
         + " measured anchors; personal HRIR "
         + (impl->hybridReady ? "ready." : "inactive. " + impl->warning);
}
} // namespace xtc
