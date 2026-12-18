#pragma once

#include "SpatialBrir.h"

namespace xtc::spatial
{
struct FilterLatencySettings
{
    // 0 preserve, 1 suggest only, 2 automatic, 3 explicit manual prefix removal.
    int mode = 2;
    // New preparations inspect energy and response error. Deserialised projects
    // without this field keep policy 0 (legacy fixed pre-peak retention).
    int targetPrefixPolicy = 1; // 0 fixed interval, 1 response-checked prefix.
    double brirPrePeakMs = 5.0, targetPrePeakMs = 20.0;
    double manualBrirTrimMs = 0.0, manualTargetTrimMs = 0.0;
};

bool validFilterLatencySettings (const FilterLatencySettings&) noexcept;

struct FilterLatencyResult
{
    std::vector<StereoBrir> responses;
    std::vector<float> target;
    int suggestedBrirTrimSamples = 0, suggestedTargetTrimSamples = 0;
    int appliedBrirTrimSamples = 0, appliedTargetTrimSamples = 0;
    // Positions in the ORIGINAL supplied arrays; subtract the corresponding
    // applied trim to obtain the remaining time origin in the returned arrays.
    int earliestBrirPeakSample = -1, targetPeakSample = -1;
    double targetSuggestionRemovedEnergyDb = -300.0;
    double targetSuggestionRelativeError = 0.0, targetSuggestionMagnitudeChangeDb = 0.0;
    double targetPrePeakEnergyDb = -300.0;
    juce::String report, error;
    explicit operator bool() const noexcept { return error.isEmpty() && ! responses.empty(); }
};

// Offline only, 48 kHz, 1..32 directions, each ear 64..262144 finite samples.
// One identical BRIR prefix is removed from every ear and direction; relative
// delays, levels and all retained samples are exact, and omni arrays stay intact.
// Automatic BRIR removal requires credible direct arrival in EVERY ear, retains
// the requested pre-peak interval and at least 32 samples before validated onset.
// Untrusted BRIR detection disables automatic BRIR trimming with explicit evidence.
// Target is optional. Its reference is the global absolute peak, not a claim
// about direct arrival. New policy preserves significant pre-ringing: removed
// energy <= -60dB of total and complex response error <= 1% across 20..20kHz
// with a -60dB spectral denominator floor. These are numerical product limits,
// not an audibility guarantee. Legacy policy retains targetPrePeakMs (20ms).
// No fade/normalisation/padding. Every retained sample remains exact.
// Positive manual BRIR trimming requires validated direct arrivals. Manual target
// trimming preserves its peak and any independently validated direct arrival.
// Suggest/preserve analyse but never apply trims. Caller-owned data is immutable.
FilterLatencyResult prepareFilterLatency (const std::vector<StereoBrir>& source,
    const std::vector<float>& target, const FilterLatencySettings& = {},
    const std::function<bool()>& cancelled = {});
} // namespace xtc::spatial
