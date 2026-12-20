#pragma once

#include "Capture/BrirMeasurementProcessor.h"

namespace xtc::measurements
{
inline constexpr double measurementStartSilenceSeconds = 0.500;
inline constexpr int minimumMeasurementArmSamples = 256;

bool shouldIncludeOperatorSettleForPass (int passIndex) noexcept;

/** Resolves the non-recorded arm interval. The operator settle interval belongs
    only to the first capture started by one user action; later passes retain
    only one device block (or the minimum safeguard). */
int resolveMeasurementArmSilenceSamples (double sampleRate,
                                         int deviceBlockSize,
                                         bool includeOperatorSettle) noexcept;

enum class MeasurementDomain
{
    binaural,
    omnidirectional
};

struct MeasurementSweepRange
{
    double startHz = 10.0;
    double endHz = 20000.0;
};

struct ResolvedMeasurementSweep
{
    bool valid = false;
    MeasurementSweepRange requestedRange;
    BrirMeasurementProcessor::SweepDefinition definition;
    juce::String error;
};

/** Central measurement-band policy shared by capture UIs and future filter
    design views. The excitation extends beyond the requested analysis band so
    response estimates are not made at the sweep endpoints. */
ResolvedMeasurementSweep resolveMeasurementSweep (
    MeasurementDomain,
    MeasurementSweepRange,
    double sampleRate,
    double durationSeconds,
    int preRollSamples,
    int tailSamples);

double minimumMeasurementStartHz (MeasurementDomain) noexcept;
double maximumMeasurementEndHz (double sampleRate) noexcept;

/** ORIR storage keeps the direct arrival context and enough decay to analyse
    low frequencies. This is intentionally separate from the display window. */
BrirMeasurementProcessor::ProcessingOptions makeOmnidirectionalProcessingOptions (
    double sampleRate,
    double requestedStartHz,
    int directPeakHintSample = -1);
} // namespace xtc::measurements
