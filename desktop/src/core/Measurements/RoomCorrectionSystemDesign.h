#pragma once
#include "Measurements/OmnidirectionalCorrectionDesigner.h"

namespace xtc::measurements
{
// Diagnostic only. Legacy captures lack the normalised excitation range, which is
// reported but is not a mismatch.
juce::String roomCorrectionSweepReview (const std::vector<const MeasurementPath*>&, bool* mismatch = nullptr);

/** Actual final FIR response on the common acoustic timing reference. */
struct RoomCorrectionSystemResponse
{
    int outputIndex = -1;
    OutputSourceSelect source = OutputSourceSelect::off;
    bool isSubwoofer = false;
    std::vector<double> frequenciesHz;
    std::vector<std::complex<double>> correctedComplex;
};

RoomCorrectionSystemResponse makeRoomCorrectionSystemResponse (
    const MeasurementPath&, const CorrectionDesignResult&, OutputSourceSelect,
    double appliedDelayMs = 0.0, double appliedGainDb = 0.0, bool modelMixDelay = true);

double roomCorrectionPeakDb (const CorrectionDesignResult&, const ChannelDspConfig&);

/** Nonpositive output gain that enforces the PEQ + actual FIR boost ceiling.
    NaN reports invalid filter data. Gain and delay are not part of the PEQ input. */
double roomCorrectionHeadroomGainDb (const CorrectionDesignResult&, const ChannelDspConfig&,
                                    double maximumBoostDb);

struct RoomCorrectionAlignmentSettings
{
    double searchRangeMs = 30.0; // UI may extend up to 250 ms.
    double coarseStepMs = 0.25;
    double fineStepMs = 0.02;
    bool operator== (const RoomCorrectionAlignmentSettings&) const = default;
};

struct RoomCorrectionSystemAlignment
{
    bool valid = false;
    double relativeSubDelayMs = 0.0; // Negative adds delay to mains instead.
    bool invertSubwoofer = false;
    double smoothedErrorDb = 0.0;
    double cancellationDb = 0.0;
    double robustnessErrorDb = 0.0;
    double score = 0.0;
    bool atSearchBoundary = false;
    std::vector<double> frequenciesHz;
    std::vector<std::complex<double>> mainAverage, subwoofer, combined, leftCombined, rightCombined;
    juce::String warning;
    juce::String error;
};

/** Complex summation precedes 1/6-octave magnitude scoring on a log grid.
    Inputs already contain the final FIR crossover; no crossover is applied here. */
RoomCorrectionSystemAlignment alignRoomCorrectionSystem (
    const std::vector<RoomCorrectionSystemResponse>&,
    double crossoverHz, double targetLevelDb,
    const RoomCorrectionAlignmentSettings& = {},
    const std::function<bool()>& shouldCancel = {});
} // namespace xtc::measurements
