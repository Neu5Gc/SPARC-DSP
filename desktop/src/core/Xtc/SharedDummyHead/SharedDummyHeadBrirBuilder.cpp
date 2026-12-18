#include "SharedDummyHeadBrirBuilder.h"

#include "Brir/BrirConditioning.h"
#include "Dsp/FractionalDelay.h"
#include "SharedDummyHeadSofaSource.h"

#include <array>
#include <optional>

namespace xtc::shared_dummy_head
{
namespace
{
const BinauralResponse* findResponse (const SofaSource& source, int elevationDeg, int azimuthDeg)
{
    const auto elevationIt = source.frontalResponsesByElevationAndAzimuthDeg.find (elevationDeg);
    if (elevationIt == source.frontalResponsesByElevationAndAzimuthDeg.end())
        return nullptr;

    const auto azimuthIt = elevationIt->second.find (azimuthDeg);
    return azimuthIt != elevationIt->second.end() ? &azimuthIt->second : nullptr;
}

struct SymmetrizedPair
{
    std::vector<float> direct;
    std::vector<float> cross;
    double directDelaySeconds = 0.0;
    double crossDelaySeconds = 0.0;
};

bool samplesAreFinite (const std::vector<float>& samples)
{
    if (samples.empty())
        return false;

    for (const auto sample : samples)
        if (! std::isfinite (sample))
            return false;

    return true;
}

bool pairLooksUsable (const SymmetrizedPair& pair, int expectedLength)
{
    if (expectedLength <= 0)
        return false;

    return (int) pair.direct.size() == expectedLength
        && (int) pair.cross.size() == expectedLength
        && samplesAreFinite (pair.direct)
        && samplesAreFinite (pair.cross)
        && std::isfinite (pair.directDelaySeconds)
        && std::isfinite (pair.crossDelaySeconds);
}

std::optional<SymmetrizedPair> buildSymmetrizedPair (const SofaSource& source,
                                                     const Settings& settings,
                                                     int absoluteAzimuthDeg)
{
    const auto* leftSide = findResponse (source, settings.elevationAngleDeg, absoluteAzimuthDeg);
    const auto* rightSide = findResponse (source, settings.elevationAngleDeg, -absoluteAzimuthDeg);
    if (leftSide == nullptr || rightSide == nullptr)
        return std::nullopt;

    SymmetrizedPair pair;
    if (settings.symmetrizeReference == SymmetrizeReference::right)
    {
        pair.direct = rightSide->rightEar;
        pair.cross = rightSide->leftEar;
        pair.directDelaySeconds = rightSide->rightDelaySeconds;
        pair.crossDelaySeconds = rightSide->leftDelaySeconds;
    }
    else
    {
        pair.direct = leftSide->leftEar;
        pair.cross = leftSide->rightEar;
        pair.directDelaySeconds = leftSide->leftDelaySeconds;
        pair.crossDelaySeconds = leftSide->rightDelaySeconds;
    }

    return pair;
}
} // namespace

juce::String describeSharedDummyHeadSettings (const Settings& settings)
{
    const auto referenceText = settings.symmetrizeReference == SymmetrizeReference::right
        ? "Use Right HRTF"
        : "Use Left HRTF";

    return "Shared HRIR settings:"
         + juce::String ("\n- Symmetrize Shared HRIR: ") + referenceText
         + juce::String ("\n- Elevation: ") + juce::String (settings.elevationAngleDeg) + " deg"
         + juce::String ("\n- Ipsilateral Angle: ") + juce::String (settings.ipsilateralAngleDeg) + " deg"
         + "\n- Contralateral Angle: " + juce::String (settings.contralateralAngleDeg) + " deg"
         + "\n- Cross-ear ITD Offset: " + juce::String (settings.crossEarItdOffsetUs) + " us";
}

TimingInfo describeSharedDummyHeadTiming (Settings settings)
{
    auto sourceResult = loadBuiltInSofaSource();
    if (! sourceResult)
        return { 0.0, 0.0, sourceResult.error };

    return describeSharedDummyHeadTiming (std::move (sourceResult.source), settings);
}

TimingInfo describeSharedDummyHeadTiming (std::shared_ptr<const SofaSource> source, Settings settings)
{
    settings.sanitise();

    if (source == nullptr || ! source->isValid() || ! std::isfinite (source->sampleRate))
        return { 0.0, 0.0, "Shared Dummy Head SOFA source is not available." };

    const auto ipsilateralPair = buildSymmetrizedPair (*source, settings, settings.ipsilateralAngleDeg);
    const auto contralateralPair = buildSymmetrizedPair (*source, settings, settings.contralateralAngleDeg);
    if (! ipsilateralPair.has_value() || ! contralateralPair.has_value())
        return { 0.0, 0.0, "Shared Dummy Head SOFA source does not contain the requested exact elevation/angle responses." };

    if (! pairLooksUsable (*ipsilateralPair, source->irLength)
        || ! pairLooksUsable (*contralateralPair, source->irLength))
    {
        return { 0.0, 0.0, "Shared Dummy Head SOFA source contains invalid HRIR samples or delays for the requested angle." };
    }

    TimingInfo info;
    // The built-in SOFA stores zero Data.Delay values, so the ITD readout comes
    // mostly from the waveform itself. Match the actual synthetic transfer
    // assembly: direct paths use the ipsilateral response, cross paths use the
    // contralateral response. SOFA Data.Delay is included when present.
    const auto directTimeSeconds = ipsilateralPair->directDelaySeconds
                                 + (double) findPeakIndex (ipsilateralPair->direct) / source->sampleRate;
    const auto crossTimeSeconds = contralateralPair->crossDelaySeconds
                                + (double) findPeakIndex (contralateralPair->cross) / source->sampleRate;
    info.originalItdUs = (crossTimeSeconds - directTimeSeconds) * 1.0e6;
    info.adjustedItdUs = info.originalItdUs + (double) settings.crossEarItdOffsetUs;
    return info;
}

BuildResult buildSharedDummyHeadBrir (Settings settings)
{
    auto sourceResult = loadBuiltInSofaSource();
    if (! sourceResult)
        return { {}, sourceResult.error, {} };

    return buildSharedDummyHeadBrir (std::move (sourceResult.source), settings);
}

BuildResult buildSharedDummyHeadBrir (std::shared_ptr<const SofaSource> source, Settings settings)
{
    BuildResult result;
    settings.sanitise();

    if (source == nullptr || ! source->isValid() || ! std::isfinite (source->sampleRate))
    {
        result.error = "Shared Dummy Head SOFA source is not available.";
        return result;
    }

    const auto ipsilateralPair = buildSymmetrizedPair (*source, settings, settings.ipsilateralAngleDeg);
    const auto contralateralPair = buildSymmetrizedPair (*source, settings, settings.contralateralAngleDeg);

    if (! ipsilateralPair.has_value() || ! contralateralPair.has_value())
    {
        result.error = "Shared Dummy Head SOFA source does not contain the requested exact elevation/angle responses.";
        return result;
    }

    if (! pairLooksUsable (*ipsilateralPair, source->irLength)
        || ! pairLooksUsable (*contralateralPair, source->irLength))
    {
        result.error = "Shared Dummy Head SOFA source contains invalid HRIR samples or delays for the requested angle.";
        return result;
    }

    const auto extraCrossDelaySeconds = (double) settings.crossEarItdOffsetUs * 1.0e-6;

    // Shared Dummy Head intentionally assembles a synthetic 4-channel transfer from
    // dummy-head HRIRs. This is not a measured speaker BRIR reconstruction.
    // Symmetrization is always enabled and mirrors the chosen left/right reference HRTF.
    // Positive ITD offsets delay only the cross-ear channels FLR / FRL.
    std::array<std::vector<float>, 4> channels;
    channels[(size_t) ResponseChannel::leftSpeakerToLeftEar] =
        dsp::applyFractionalDelaySeconds (ipsilateralPair->direct, source->sampleRate, ipsilateralPair->directDelaySeconds);
    channels[(size_t) ResponseChannel::leftSpeakerToRightEar] =
        dsp::applyFractionalDelaySeconds (contralateralPair->cross, source->sampleRate, contralateralPair->crossDelaySeconds + extraCrossDelaySeconds);
    channels[(size_t) ResponseChannel::rightSpeakerToLeftEar] =
        dsp::applyFractionalDelaySeconds (contralateralPair->cross, source->sampleRate, contralateralPair->crossDelaySeconds + extraCrossDelaySeconds);
    channels[(size_t) ResponseChannel::rightSpeakerToRightEar] =
        dsp::applyFractionalDelaySeconds (ipsilateralPair->direct, source->sampleRate, ipsilateralPair->directDelaySeconds);

    auto name = juce::String ("Shared Dummy Head")
              + " | built-in 5128 SOFA"
              + " | elev " + juce::String (settings.elevationAngleDeg) + " deg"
              + " | ipsi " + juce::String (settings.ipsilateralAngleDeg) + " deg"
              + " | contra " + juce::String (settings.contralateralAngleDeg) + " deg"
              + " | ITD " + juce::String (settings.crossEarItdOffsetUs) + " us";

    result.measurement = BrirData::createFromChannels (name, source->sampleRate, std::move (channels));
    result.summary = "Shared Dummy Head transfer assembled from built-in SOFA."
                   + juce::String ("\nSource: ") + source->sourceFile.getFullPathName()
                   + "\nListener: " + source->listenerShortName
                   + "\nThis is an intentional synthetic 4-channel transfer assembly, not a physical speaker BRIR reconstruction."
                   + "\n" + describeSharedDummyHeadSettings (settings)
                   + "\nITD sign convention: positive offsets delay FLR/FRL relative to FLL/FRR.";
    return result;
}
} // namespace xtc::shared_dummy_head
