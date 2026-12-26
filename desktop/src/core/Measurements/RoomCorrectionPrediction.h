#pragma once
#include "JuceIncludes.h"
#include <complex>
#include <functional>
#include <vector>

namespace xtc { struct RoutingState; }
namespace xtc::measurements
{
struct RoomCorrectionStageResult;
struct AcousticTimingMetadata;
// Direct arrivals store the same relative delay in two units. Other timing
// modes do not use that pair (reference-aligned LFE uses its crop origin).
bool hasConsistentRelativeDelay (const AcousticTimingMetadata&, double sampleRate) noexcept;
inline constexpr int acousticSincRadius = 128;
// Full linear support, including acousticSincRadius samples of common guard.
std::vector<float> delayAcousticFraction (const std::vector<float>&, double fraction,
    const std::function<bool()>& cancel, juce::String& error);
struct RoomCorrectionPredictedChannel
{
    int programBusIndex = -1;
    juce::String label;
    // Reference-time spectrum, with the common WAV storage origin removed.
    std::vector<std::complex<double>> complexResponse;
    std::vector<float> impulse;
};
struct RoomCorrectionPrediction
{
    bool valid = false;
    double sampleRate = 48000.0;
    // WAV sample index corresponding to acoustic reference time zero.
    double timeOriginSamples = 0.0;
    std::vector<double> frequenciesHz;
    std::vector<RoomCorrectionPredictedChannel> channels;
    // Individual physical output spectra on the same reference-time axis. Here
    // programBusIndex stores the physical output index; impulse is omitted.
    std::vector<RoomCorrectionPredictedChannel> outputs;
    juce::String warning, error;
};

/** Full retained raw measurement, actual output PEQ, composed FIR, live Mix
    delay/gain and stage polarity. Each channel is a separate unit post-bus
    excitation: a Both route contributes unity to each independent excitation.
    No input/preamp/XTC processing, microphone calibration, measurement window,
    output limiter or absolute capture-level compensation is invented here. */
RoomCorrectionPrediction predictRoomCorrectionMeasurement (
    const RoomCorrectionStageResult&, const RoutingState&,
    const std::function<bool()>& cancel = {});

/** Transactional IEEE float32 multichannel WAV; no amplitude normalisation.
    Embedded LIST/ICMT JSON describes channel labels and acoustic time origin. */
bool exportRoomCorrectionPredictionWav (
    const RoomCorrectionPrediction&, const juce::File&, juce::String& error,
    const std::function<bool()>& cancel = {});
}
