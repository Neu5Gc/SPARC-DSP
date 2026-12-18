#pragma once
#include "JuceIncludes.h"
#include <algorithm>
#include <cmath>
#include <complex>
#include <functional>
#include <vector>

namespace xtc::measurements
{
struct RoomCorrectionDirectSoundResult
{
    bool valid = false;
    std::vector<double> frequenciesHz, magnitudeDb, halfWindowSamples;
    double sampleRate = 48000.0;
    double cycles = 6.0;
    double minimumHalfWindowMs = 0.25;
    double maximumHalfWindowMs = 10.0;
    double pointsPerOctave = 96.0;
    bool windowClipped = false;
    juce::String warning, error;
};

/** Offline magnitude-only direct-sound conditioning. The caller must verify
    that directPeakSample is a trustworthy direct arrival; this function never
    substitutes the strongest peak or invents a direct arrival for an LFE IR.

    Each frequency uses a centred raised-cosine window, unit weight at the
    direct peak and zero beyond its support. Total width is cycles/f, bounded
    to 0.5--20 ms. Only samples within that support enter the oscillator sum.
    No window-energy, peak, or channel normalisation is applied. This is SPARC
    conditioning policy, not a claim of bit-equivalence with another product.
    Frequencies and amplitudes are design-copy data, not a predicted room IR. */
inline RoomCorrectionDirectSoundResult analyseRoomCorrectionDirectSound (
    const std::vector<float>& impulse, int directPeakSample,
    double sampleRate = 48000.0, double cycles = 6.0,
    const std::function<bool()>& cancel = {})
{
    RoomCorrectionDirectSoundResult result;
    result.sampleRate = sampleRate; result.cycles = cycles;
    const auto cancelled = [&] { return cancel && cancel(); };
    const auto fail = [&] (const juce::String& message)
    {
        result.valid = false; result.error = message;
        result.frequenciesHz.clear(); result.magnitudeDb.clear(); result.halfWindowSamples.clear();
        return result;
    };
    if (! std::isfinite (sampleRate) || sampleRate != 48000.0
        || ! std::isfinite (cycles) || cycles <= 0.0)
        return fail ("Direct-sound conditioning requires 48 kHz and a positive finite cycle count.");
    if (impulse.empty() || impulse.size() > 262144
        || directPeakSample < 0 || (size_t) directPeakSample >= impulse.size())
        return fail ("Direct-sound conditioning requires a verified peak inside a retained IR of at most 262144 samples.");
    for (size_t i = 0; i < impulse.size(); ++i)
    {
        if ((i & 255U) == 0 && cancelled()) return fail ("Direct-sound conditioning cancelled.");
        if (! std::isfinite (impulse[i])) return fail ("Direct-sound conditioning received nonfinite IR samples.");
    }
    if (impulse[(size_t) directPeakSample] == 0.0f)
        return fail ("The supplied direct peak has zero amplitude; no direct-sound reference is available.");

    constexpr double lowHz = 250.0, highHz = 21600.0;
    const auto bins = (size_t) std::ceil (std::log2 (highHz / lowHz) * result.pointsPerOctave) + 1;
    result.frequenciesHz.reserve (bins); result.magnitudeDb.reserve (bins); result.halfWindowSamples.reserve (bins);
    const auto minimumHalf = sampleRate * result.minimumHalfWindowMs * 0.001;
    const auto maximumHalf = sampleRate * result.maximumHalfWindowMs * 0.001;
    const auto pi = juce::MathConstants<double>::pi;
    for (size_t bin = 0; bin < bins; ++bin)
    {
        if (cancelled()) return fail ("Direct-sound conditioning cancelled.");
        const auto f = std::min (highHz, lowHz * std::exp2 (bin / result.pointsPerOctave));
        const auto half = std::clamp ((cycles / f) * (sampleRate * 0.5), minimumHalf, maximumHalf);
        result.windowClipped |= directPeakSample - half < 0.0
            || directPeakSample + half > (double) impulse.size() - 1.0;
        const auto first = std::max (0, (int) std::ceil (directPeakSample - half));
        const auto last = std::min ((int) impulse.size() - 1, (int) std::floor (directPeakSample + half));
        // A peak-relative oscillator makes the magnitude insensitive to the
        // arbitrary retained-IR origin and avoids large absolute phase angles.
        const auto phaseStep = -2.0 * pi * f / sampleRate;
        const auto step = std::polar (1.0, phaseStep);
        auto oscillator = std::polar (1.0, phaseStep * (first - directPeakSample));
        std::complex<double> sum {};
        for (int sample = first; sample <= last; ++sample)
        {
            if (((sample - first) & 127) == 0 && cancelled())
                return fail ("Direct-sound conditioning cancelled.");
            const auto distance = std::abs ((double) sample - directPeakSample);
            if (distance < half)
            {
                const auto weight = 0.5 + 0.5 * std::cos (pi * distance / half);
                sum += (double) impulse[(size_t) sample] * weight * oscillator;
            }
            oscillator *= step;
        }
        const auto magnitude = std::abs (sum);
        if (! std::isfinite (magnitude)) return fail ("Direct-sound spectrum exceeded finite numeric range.");
        result.frequenciesHz.push_back (f);
        result.magnitudeDb.push_back (20.0 * std::log10 (std::max (1.e-30, magnitude)));
        result.halfWindowSamples.push_back (half);
    }
    if (cancelled()) return fail ("Direct-sound conditioning cancelled.");
    if (result.windowClipped)
        result.warning = "Direct-sound window touches the retained IR boundary; missing samples are not normalised or reconstructed.";
    result.valid = true;
    return result;
}
} // namespace xtc::measurements
