#pragma once

#include "JuceIncludes.h"
#include "Xtc/Generation/GeneratorSettings.h"
#include "Math/ComplexMatrix2x2.h"

#include <array>
#include <complex>
#include <cmath>
#include <cstdint>
#include <memory>
#include <vector>

namespace xtc
{
enum class StaticFilterVariant
{
    none = 0,
    publicStatic
};

enum class FilterPath
{
    speakerLeftFromLeft = 0,
    speakerLeftFromRight,
    speakerRightFromLeft,
    speakerRightFromRight
};

inline constexpr std::array<FilterPath, 4> allFilterPaths {
    FilterPath::speakerLeftFromLeft,
    FilterPath::speakerLeftFromRight,
    FilterPath::speakerRightFromLeft,
    FilterPath::speakerRightFromRight
};

inline juce::String toDisplayString (FilterPath path)
{
    switch (path)
    {
        case FilterPath::speakerLeftFromLeft:  return "Spk L <- In L";
        case FilterPath::speakerLeftFromRight: return "Spk L <- In R";
        case FilterPath::speakerRightFromLeft: return "Spk R <- In L";
        case FilterPath::speakerRightFromRight:return "Spk R <- In R";
    }

    return {};
}

struct DesignedFilterSet
{
    generation::Settings generatorSettings;
    generation::GeneratorKind effectiveGenerator = generation::GeneratorKind::fdrpLegacy;
    juce::String generatorDiagnosticsJson;
    std::vector<double> generatorRegularizationPerBin;
    StaticFilterVariant staticVariant = StaticFilterVariant::none;
    double sampleRate = 0.0;
    int fftSize = 0;
    int filterLength = 0;
    int matrixFilterLength = 0;
    int designDelaySamples = 0;
    int matrixLatencySamples = 0;
    double outputTrimLinear = 1.0;
    double recommendedXtcInputGainDb = 0.0;
    bool hasRecommendedXtcInputGain = false;
    juce::String summary;
    std::array<std::vector<float>, 4> impulseResponses;
    std::array<std::vector<float>, 4> analysisImpulseResponses;
    std::array<std::vector<float>, 4> rawSolverImpulseResponses;
    std::vector<double> publicStaticRawSolveAbsoluteRegularisationPerBin;
    std::vector<double> publicStaticRawSolveBetaLeftPerBin;
    std::vector<double> publicStaticRawSolveBetaRightPerBin;
    std::vector<double> publicStaticPerfectSpectralNormPerBin;
    std::vector<double> publicStaticAnalyticalSpectralNormPerBin;
    std::vector<double> publicStaticRenderedSpectralNormPerBin; // Actual final FIR on frequenciesHz.
    // The exact sampled axis used for Gamma selection, retained for unsmoothed diagnostics.
    std::vector<double> publicStaticGammaScanFrequenciesHz;
    std::vector<double> publicStaticGammaScanPerfectNorms;
    double publicStaticSpeakerEnvelopeCeilingLinear = 0.0;
    double publicStaticMinimumRegularizationLinear = 0.0;
    double publicStaticRequestedGammaLinear = 0.0;
    bool publicStaticAutomaticGamma = false;
    bool publicStaticPhysicalPlant = false; // False for historical row-normalised results.
    double publicStaticPhysicalPlantScale = 1.0; // Total frequency-independent a relative to design BRIR.
    double publicStaticGammaLimitingFrequencyHz = -1.0;
    int publicStaticGammaScanFftSize = 0;
    double publicStaticGammaBandLowHz = 0.0;
    double publicStaticGammaBandHighHz = 0.0;
    double publicStaticLowPassPassbandHz = 0.0; // Zero means no common low-pass.
    double publicStaticLowPassStopbandHz = 0.0;
    std::vector<double> frequenciesHz;

    bool isValid() const noexcept
    {
        if (! std::isfinite (sampleRate)
            || sampleRate <= 0.0
            || filterLength <= 0
            || ! std::isfinite (outputTrimLinear))
        {
            return false;
        }

        const auto expectedLength = static_cast<size_t> (filterLength);
        for (const auto& impulse : impulseResponses)
        {
            if (impulse.size() != expectedLength)
                return false;

            for (const auto sample : impulse)
                if (! std::isfinite (sample))
                    return false;
        }

        return true;
    }

    bool saveToWavFile (const juce::File&, juce::String& error) const;
};

std::uint64_t computeDesignedFilterFingerprint (const DesignedFilterSet&) noexcept;
juce::String formatDesignedFilterFingerprint (std::uint64_t);

struct DesignResult
{
    std::shared_ptr<DesignedFilterSet> filters;
    juce::String error;

    explicit operator bool() const noexcept
    {
        return filters != nullptr;
    }
};
} // namespace xtc
