#include "BrirHeadModelItd.h"
#include "Dsp/FractionalDelay.h"
#include <algorithm>
#include <cmath>

namespace xtc
{
namespace
{
struct Arrival { double sample = 0.0; juce::String error; };
Arrival arrival (const std::vector<float>& x, double rate, bool trustedModel = false)
{
    Arrival result;
    if (x.size() > 1048576 || x.size() < 64 || ! std::all_of (x.begin(), x.end(), [] (float v) { return std::isfinite (v); }))
    { result.error = "Empty, short or non-finite response."; return result; }
    const auto global = std::max_element (x.begin(), x.end(), [] (float a, float b) { return std::abs (a) < std::abs (b); });
    const auto peak = std::abs (*global);
    if (peak < 1.0e-8f) { result.error = "Silent response."; return result; }
    // First substantial lobe, not the earliest tiny pre-ringing extremum used
    // by the old cross-ear readout. Reject a later dominant reflection.
    int index = -1;
    for (int i = 1; i + 1 < (int) x.size(); ++i)
        if (std::abs (x[(size_t) i]) >= peak * 0.5f
            && std::abs (x[(size_t) i]) >= std::abs (x[(size_t) i-1])
            && std::abs (x[(size_t) i]) > std::abs (x[(size_t) i+1]))
        { index = i; break; }
    if (index < 2 || index + 2 >= (int) x.size())
    { result.error = "Direct arrival touches the response boundary."; return result; }
    const auto separation = std::max (3, (int) std::round (0.00035 * rate));
    // Several extrema of a band-limited direct pulse belong to one arrival.
    // Select its dominant lobe before evaluating separated competitors.
    const auto clusterEnd = std::min ((int) x.size()-2, index+separation);
    for (int i = index+1; i <= clusterEnd; ++i)
        if (std::abs (x[(size_t) i]) > std::abs (x[(size_t) index])) index = i;
    const auto localPeak = std::abs (x[(size_t) index]);
    if (localPeak < peak * 0.71f)
    { result.error = "A stronger later lobe makes the direct arrival ambiguous."; return result; }
    // The freshly generated free-field model can have a precursor from its
    // complex template/sphere residual; that is not evidence of a room echo.
    // Peak selection is identical. Never grant this provenance to measured IRs.
    for (int i = 0; ! trustedModel && i < index-separation; ++i)
        if (std::abs (x[(size_t) i]) > localPeak * 0.2f)
        { result.error = "Significant earlier energy makes the direct arrival ambiguous (" + juce::String (index-i) + " samples before peak, " + juce::String (std::abs (x[(size_t) i])/localPeak, 3) + " relative amplitude)."; return result; }
    const auto horizon = std::min ((int) x.size(), index + (int) std::round (0.002 * rate));
    for (int i = index + separation; i < horizon; ++i)
        if (std::abs (x[(size_t) i]) > localPeak * 0.8f)
        { result.error = "A competing early reflection makes the direct arrival ambiguous."; return result; }
    const double a = std::abs (x[(size_t) index-1]), b = localPeak, c = std::abs (x[(size_t) index+1]);
    const auto denominator = a - 2.0*b + c;
    result.sample = index + (denominator < -1.0e-15 ? std::clamp (0.5*(a-c)/denominator, -0.5, 0.5) : 0.0);
    return result;
}

bool boundaryIsQuiet (const std::vector<float>& x, int guard, bool beginning)
{
    double total = 0.0, edge = 0.0;
    for (int i = 0; i < (int) x.size(); ++i)
    {
        const auto energy = (double) x[(size_t) i] * x[(size_t) i];
        total += energy;
        if (beginning ? i < guard : i >= (int) x.size()-guard) edge += energy;
    }
    return total > 0.0 && edge / total < 1.0e-6;
}
bool safeShift (const std::vector<float>& input, double delay, std::vector<float>& output)
{
    if (std::abs (delay) < 1.0e-9) { output = input; return true; }
    const int guard = 128 + (int) std::ceil (std::abs (delay));
    std::vector<float> padded (input.size() + (size_t) guard*2, 0.0f);
    std::copy (input.begin(), input.end(), padded.begin()+guard);
    const auto shifted = dsp::applyFractionalDelaySamples (padded, delay);
    double before = 0.0, retained = 0.0, outside = 0.0;
    for (auto sample : input) before += (double) sample*sample;
    for (size_t i = 0; i < shifted.size(); ++i)
    {
        const auto v = (double) shifted[i];
        if (! std::isfinite (v)) return false;
        if (i >= (size_t) guard && i < input.size()+(size_t) guard) retained += v*v;
        else outside += v*v;
    }
    // Fractional real delay cannot preserve a self-conjugate Nyquist component.
    // Check the actual retained signal as well as pre-shift edge energy.
    if (before <= 0.0 || outside > before*1.0e-5 || std::abs (retained-before) > before*0.005)
        return false;
    output.assign (shifted.begin()+guard, shifted.begin()+guard+input.size());
    return true;
}
} // namespace

juce::String HeadModelItdReport::describe() const
{
    juce::String text = applied ? "Head-model ITD correction: applied." : "Head-model ITD correction: skipped.";
    if (reason.isNotEmpty()) text << " " << reason;
    if (estimatesAvailable)
        for (int speaker = 0; speaker < 2; ++speaker)
            text << "\n" << (speaker == 0 ? "Left" : "Right") << " speaker ITD: "
                 << juce::String (beforeUs[(size_t) speaker], 1) << " -> "
                 << juce::String (afterUs[(size_t) speaker], 1) << " us; model "
                 << juce::String (targetUs[(size_t) speaker], 1) << " us; cross-ear shift "
                 << juce::String (shiftSamples[(size_t) speaker], 3) << " samples.";
    return text;
}

HeadModelItdResult correctBrirItdToHeadModel (const BrirData& source, const BrirData& reference)
{
    HeadModelItdResult result;
    std::array<std::vector<float>, 4> original;
    for (int channel = 0; channel < 4; ++channel) original[(size_t) channel] = source.getChannel ((ResponseChannel) channel);
    const auto skip = [&] (juce::String reason)
    {
        result.report.reason = std::move (reason);
        result.report.afterUs = result.report.beforeUs;
        result.report.shiftSamples = {};
        result.measurement = BrirData::createFromChannels ("Measured BRIR (head-model ITD skipped)", source.getSampleRate(), original);
        return result;
    };
    const auto rate = source.getSampleRate();
    for (int channel = 0; channel < 4; ++channel)
        if (original[(size_t) channel].size() != original[0].size()
            || reference.getChannel ((ResponseChannel) channel).size() != reference.getChannel (ResponseChannel::leftSpeakerToLeftEar).size())
            return skip ("All four paths must have consistent lengths within each BRIR.");
    if (! std::isfinite (rate) || ! std::isfinite (reference.getSampleRate()) || std::abs (rate - 48000.0) > 1.0e-6 || std::abs (reference.getSampleRate()-rate) > 1.0e-6)
        return skip ("Measured and model responses must both be 48 kHz.");
    std::array<Arrival, 4> measured, model;
    for (int channel = 0; channel < 4; ++channel)
    {
        measured[(size_t) channel] = arrival (original[(size_t) channel], rate);
        model[(size_t) channel] = arrival (reference.getChannel ((ResponseChannel) channel), rate, true);
        if (measured[(size_t) channel].error.isNotEmpty() || model[(size_t) channel].error.isNotEmpty())
            return skip ("Path " + juce::String (channel+1) + ": "
                         + measured[(size_t) channel].error + " " + model[(size_t) channel].error);
    }
    constexpr std::array<int, 2> direct { 0, 3 }, cross { 1, 2 };
    for (size_t speaker = 0; speaker < 2; ++speaker)
    {
        result.report.beforeUs[speaker] = (measured[(size_t) cross[speaker]].sample-measured[(size_t) direct[speaker]].sample)*1.0e6/rate;
        result.report.targetUs[speaker] = (model[(size_t) cross[speaker]].sample-model[(size_t) direct[speaker]].sample)*1.0e6/rate;
        result.report.afterUs[speaker] = result.report.beforeUs[speaker];
    }
    result.report.estimatesAvailable = true;
    auto corrected = original;
    for (int speaker = 0; speaker < 2; ++speaker)
    {
        const auto s = (size_t) speaker, d = (size_t) direct[s], c = (size_t) cross[s];
        const auto before = measured[c].sample - measured[d].sample;
        const auto target = model[c].sample - model[d].sample;
        result.report.beforeUs[s] = before * 1.0e6/rate;
        result.report.targetUs[s] = target * 1.0e6/rate;
        if (std::abs (before) > 0.0014*rate || std::abs (target) > 0.0014*rate)
            return skip ("Interaural arrival is outside the supported 1.4 ms range; check channel mapping.");
        auto shift = target - before;
        if (std::abs (shift) > 0.0005*rate)
            return skip ("Required correction exceeds 0.5 ms; check model geometry and channel mapping.");
        const auto directPeak = *std::max_element (original[d].begin(), original[d].end(), [] (float a, float b) { return std::abs (a)<std::abs (b); });
        const auto crossPeak = *std::max_element (original[c].begin(), original[c].end(), [] (float a, float b) { return std::abs (a)<std::abs (b); });
        if (std::abs (crossPeak) < std::abs (directPeak)*0.00316228f)
            return skip ("Cross-ear response is below -50 dB relative to its direct ear.");
        for (int iteration = 0; iteration < 4; ++iteration)
        {
            if (std::abs (shift) > 0.0005*rate)
                return skip ("Fractional arrival refinement exceeded the correction limit.");
            const auto guard = (int) std::ceil (std::abs (shift)) + 32;
            if (std::abs (shift) > 1.0e-6 && ! boundaryIsQuiet (original[c], guard, shift < 0.0))
                return skip ("Time shift would truncate response energy; retain more pre-roll or decay tail.");
            if (! safeShift (original[c], shift, corrected[c]))
                return skip ("Finite time shift would discard energy or alter response energy excessively.");
            const auto after = arrival (corrected[c], rate);
            if (after.error.isNotEmpty()) return skip ("Corrected arrival is ambiguous: " + after.error);
            const auto residual = target - (after.sample-measured[d].sample);
            result.report.afterUs[s] = (after.sample-measured[d].sample)*1.0e6/rate;
            result.report.shiftSamples[s] = shift;
            if (std::abs (residual) <= 0.15) break;
            if (iteration == 3) return skip ("Fractional arrival check did not converge within 0.15 sample.");
            shift += residual;
        }
    }
    result.measurement = BrirData::createFromChannels ("Measured BRIR (head-model ITD corrected)", rate, std::move (corrected));
    result.report.applied = result.measurement != nullptr;
    return result;
}
} // namespace xtc
