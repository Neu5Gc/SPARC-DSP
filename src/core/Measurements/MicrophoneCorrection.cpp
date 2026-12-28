#include "MicrophoneCorrection.h"
#include "Math/OfflineFft.h"
#include <algorithm>
#include <limits>

namespace acoustic
{
namespace
{
using offline::Complex;
using offline::fft;
constexpr std::size_t taps = 4096;

bool validCurve(const MicCurve& points)
{
    if (points.size() < 2 || points.size() > 65536) return false;
    double previous = 0;
    for (const auto& p : points)
    {
        if (!std::isfinite(p.frequencyHz) || p.frequencyHz < 1 || p.frequencyHz > 24000
            || p.frequencyHz <= previous || !std::isfinite(p.correctionDb)
            || std::abs(p.correctionDb) > 36)
            return false;
        previous = p.frequencyHz;
    }
    return true;
}

// Fade to unity over at most one octave beyond the measured range.
double gainDb(const MicCurve& points, double hz)
{
    const auto& first = points.front();
    const auto& last = points.back();
    if (hz < first.frequencyHz || hz > last.frequencyHz)
    {
        const bool below = hz < first.frequencyHz;
        const double t = below ? (first.frequencyHz - hz) / (.5 * first.frequencyHz)
                               : (hz - last.frequencyHz) / std::min(last.frequencyHz, 24000 - last.frequencyHz);
        const double fade = .5 + .5 * std::cos(offline::pi * std::min(1., t));
        return (below ? first : last).correctionDb * fade;
    }
    const auto upper = std::lower_bound(points.begin(), points.end(), hz,
        [](const auto& p, double f){ return p.frequencyHz < f; });
    if (upper == points.begin() || hz == upper->frequencyHz) return upper->correctionDb;
    const auto& lower = *(upper - 1);
    const double weight = std::log(hz / lower.frequencyHz) / std::log(upper->frequencyHz / lower.frequencyHz);
    return std::lerp(lower.correctionDb, upper->correctionDb, weight);
}

std::vector<Complex> correctionSpectrum(const MicCurve& points, std::size_t length)
{
    // Real cepstrum of the even log magnitude, then causal liftering.
    constexpr auto size = taps * 2;
    std::vector<Complex> h(size);
    for (std::size_t k = 0; k < size; ++k)
        h[k] = gainDb(points, 48000. * std::min(k, size-k) / size) * std::log(10.) / 20;
    // A non-flat request narrower than one bin may miss every grid point.
    // Do not silently report an identity filter as successful calibration.
    if (std::all_of(h.begin(), h.end(), [](Complex v){ return v.real() == 0; })
        && std::any_of(points.begin(), points.end(), [](MicPoint p){ return p.correctionDb != 0; }))
        return {};
    fft(h, true);
    for (std::size_t k = 1; k < size/2; ++k) h[k] *= 2.;
    std::fill(h.begin() + size/2 + 1, h.end(), Complex{});
    fft(h);
    for (auto& v : h) v = std::exp(v);
    fft(h, true);
    h.resize(taps);
    for (std::size_t k = 0; k < taps; ++k)
    {
        const double t = std::clamp(8. * k / (taps - 1) - 7, 0., 1.);
        h[k] = h[k].real() * (.5 + .5 * std::cos(offline::pi * t));
    }
    h.resize(length);
    fft(h);
    return h;
}
}

std::vector<std::vector<float>> correctMicrophone(
    const std::vector<std::vector<float>>& channels, const std::vector<MicCurve>& curves)
{
    if (channels.empty() || channels.size() > 2 || curves.size() > channels.size()) return {};
    const auto count = channels.front().size();
    if (!count || count > 524288) return {};
    for (const auto& samples : channels)
        if (samples.size() != count || !std::all_of(samples.begin(), samples.end(),
                [](float v){ return std::isfinite(v); }))
            return {};
    if (curves.empty()) return channels;
    for (const auto& curve : curves) if (!validCurve(curve)) return {};

    const auto support = count + taps - 1;
    const auto size = offline::nextPower(support);
    std::vector<std::vector<float>> output(channels.size(), std::vector<float>(support));
    std::vector<Complex> h;
    for (std::size_t c = 0; c < channels.size(); ++c)
    {
        const auto& curve = curves[std::min(c, curves.size() - 1)];
        if (std::all_of(curve.begin(), curve.end(), [](const auto& p){ return p.correctionDb == 0; }))
        {
            std::copy(channels[c].begin(), channels[c].end(), output[c].begin());
            continue;
        }
        if (c < curves.size()) h = correctionSpectrum(curve, size);
        if (h.empty()) return {};
        std::vector<Complex> work(size);
        std::copy(channels[c].begin(), channels[c].end(), work.begin());
        fft(work);
        for (std::size_t k = 0; k < size; ++k) work[k] *= h[k];
        fft(work, true);
        for (std::size_t i = 0; i < support; ++i)
        {
            const auto value = work[i].real();
            if (!std::isfinite(value) || std::abs(value) > std::numeric_limits<float>::max()) return {};
            output[c][i] = static_cast<float>(value);
        }
    }
    return output;
}
}
