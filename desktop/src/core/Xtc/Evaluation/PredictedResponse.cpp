#include "PredictedResponse.h"

#include <cmath>

namespace xtc
{
namespace
{
std::vector<float> convolve (const std::vector<float>& a, const std::vector<float>& b)
{
    if (a.empty() || b.empty())
        return {};

    std::vector<float> result ((size_t) (a.size() + b.size() - 1), 0.0f);

    for (size_t i = 0; i < a.size(); ++i)
        for (size_t j = 0; j < b.size(); ++j)
            result[i + j] += a[i] * b[j];

    return result;
}

std::vector<float> convolveAndSum (const std::vector<float>& signalA,
                                   const std::vector<float>& filterA,
                                   const std::vector<float>& signalB,
                                   const std::vector<float>& filterB)
{
    const auto partA = convolve (signalA, filterA);
    const auto partB = convolve (signalB, filterB);

    const auto resultSize = juce::jmax (partA.size(), partB.size());
    std::vector<float> result (resultSize, 0.0f);

    for (size_t i = 0; i < partA.size(); ++i)
        result[i] += partA[i];

    for (size_t i = 0; i < partB.size(); ++i)
        result[i] += partB[i];

    return result;
}
} // namespace

PredictedResponseResult predictEffectiveResponse (const BrirData& measurement,
                                                  const DesignedFilterSet& filters,
                                                  juce::String sourceName)
{
    PredictedResponseResult result;

    if (! std::isfinite (measurement.getSampleRate())
        || measurement.getSampleRate() <= 0.0
        || measurement.getNumSamples() <= 0)
    {
        result.error = "The source BRIR is empty.";
        return result;
    }

    if (! filters.isValid())
    {
        result.error = "The XTC filter set is empty.";
        return result;
    }

    if (std::abs (measurement.getSampleRate() - filters.sampleRate) > 0.5)
    {
        result.error = "The BRIR and XTC filter sample rates do not match.";
        return result;
    }

    std::array<std::vector<float>, 4> channels;

    const auto& fll = measurement.getChannel (ResponseChannel::leftSpeakerToLeftEar);
    const auto& flr = measurement.getChannel (ResponseChannel::leftSpeakerToRightEar);
    const auto& frl = measurement.getChannel (ResponseChannel::rightSpeakerToLeftEar);
    const auto& frr = measurement.getChannel (ResponseChannel::rightSpeakerToRightEar);

    const auto& wll = filters.impulseResponses[(size_t) FilterPath::speakerLeftFromLeft];
    const auto& wlr = filters.impulseResponses[(size_t) FilterPath::speakerLeftFromRight];
    const auto& wrl = filters.impulseResponses[(size_t) FilterPath::speakerRightFromLeft];
    const auto& wrr = filters.impulseResponses[(size_t) FilterPath::speakerRightFromRight];

    channels[(size_t) ResponseChannel::leftSpeakerToLeftEar] = convolveAndSum (fll, wll, frl, wrl);
    channels[(size_t) ResponseChannel::leftSpeakerToRightEar] = convolveAndSum (flr, wll, frr, wrl);
    channels[(size_t) ResponseChannel::rightSpeakerToLeftEar] = convolveAndSum (fll, wlr, frl, wrr);
    channels[(size_t) ResponseChannel::rightSpeakerToRightEar] = convolveAndSum (flr, wlr, frr, wrr);

    result.data = BrirData::createFromChannels (std::move (sourceName), measurement.getSampleRate(), std::move (channels));
    return result;
}
} // namespace xtc
