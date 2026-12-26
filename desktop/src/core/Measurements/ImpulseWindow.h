#pragma once

#include "JuceIncludes.h"

#include <vector>

namespace xtc::measurements
{
enum class ImpulseWindowType
{
    off,
    tukey025
};

enum class ImpulseReferenceMode
{
    irStart,
    directPeak,
    manual
};

struct ImpulseWindowSettings
{
    constexpr ImpulseWindowSettings() = default;
    constexpr ImpulseWindowSettings (ImpulseWindowType newType,
                                     ImpulseReferenceMode newReferenceMode,
                                     int newReferenceSample,
                                     double newLeftMs,
                                     double newRightMs) noexcept
        : type (newType), referenceMode (newReferenceMode), referenceSample (newReferenceSample),
          leftMs (newLeftMs), rightMs (newRightMs) {}
    /** Preserves legacy MeasurementPath aggregate initialization while callers
        migrate to the explicit window field. */
    constexpr ImpulseWindowSettings (bool) noexcept {}

    ImpulseWindowType type = ImpulseWindowType::off;
    ImpulseReferenceMode referenceMode = ImpulseReferenceMode::irStart;
    int referenceSample = -1;
    double leftMs = 125.0;
    double rightMs = 500.0;
};

struct ImpulseIrStartEstimate
{
    int sample = -1;
    bool reliable = false;
    juce::String warning;
};

struct ImpulseWindowMetadata
{
    ImpulseWindowType type = ImpulseWindowType::off;
    int leftBoundarySample = -1;
    int referenceSample = -1;
    int rightBoundarySample = -1;
    double minimumValidFrequencyHz = 0.0;
    std::vector<float> weights;

    bool isEnabled() const noexcept { return type != ImpulseWindowType::off && ! weights.empty(); }
};

/** Finds the leading 10%-of-direct-peak crossing. The supplied direct peak is
    authoritative: this function never substitutes a different, later peak. */
ImpulseIrStartEstimate findRewStyleIrStart (const std::vector<float>& samples,
                                            int validatedDirectPeakSample);
ImpulseIrStartEstimate findRewStyleIrStart (const std::vector<float>& samples,
                                            int validatedDirectPeakSample,
                                            double sampleRate);

/** Resolves the configured window reference from independently supplied analysis. */
int resolveImpulseWindowReference (const ImpulseWindowSettings& settings,
                                   int irStartSample,
                                   int directPeakSample) noexcept;

/** Builds a non-destructive half-Tukey (alpha 0.25) window. Off returns identity weights. */
ImpulseWindowMetadata buildImpulseWindow (int sampleCount,
                                          double sampleRate,
                                          const ImpulseWindowSettings& settings);

std::vector<float> applyImpulseWindow (const std::vector<float>& samples,
                                       const ImpulseWindowMetadata& window);
} // namespace xtc::measurements
