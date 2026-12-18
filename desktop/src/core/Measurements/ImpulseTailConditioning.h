#pragma once

#include "JuceIncludes.h"
#include <functional>
#include <vector>

namespace xtc::measurements
{
struct IsolatedRingingBand
{
    double lowHz = 0.0, highHz = 0.0, peakHz = 0.0;
    double maximumCutDb = 0.0, startMs = 0.0;
};

struct ImpulseTailConditioningResult
{
    std::vector<std::vector<float>> channels; // Mono ORIR or linked L/R BRIR.
    std::vector<IsolatedRingingBand> bands;
    bool applied = false, cancelled = false;
    int onsetSample = -1, protectedSamples = 0;
    double totalEnergyChangeDb = 0.0, lateEnergyChangeDb = 0.0;
    juce::String reason, error;
    explicit operator bool() const noexcept { return error.isEmpty() && !cancelled && !channels.empty(); }
};

// Offline worker only; never call on an audio or message callback. Detect a
// sustained spectral ridge decaying more slowly than BOTH neighbours. Real
// narrow room modes are intentionally eligible. Fixed validated policy v1:
// 8 dB isolation, 6 dB relative decay, >=171 ms evidence, <=18 dB bin attenuation.
// Exact prefix through onset+80 ms, linked-ear masks, unchanged length/scale.
// No onset/time shift, ear normalisation, or estimate of physical room RT.
// analysisChannels optionally supplies the unconditioned original IR when the
// input has already had separate noise conditioning; its shape must match.
ImpulseTailConditioningResult attenuateIsolatedRinging (
    const std::vector<std::vector<float>>& channels, double sampleRate = 48000.0,
    const std::function<bool()>& shouldCancel = {},
    const std::vector<std::vector<float>>* analysisChannels = nullptr);
}
