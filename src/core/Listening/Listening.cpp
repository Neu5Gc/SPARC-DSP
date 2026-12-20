#include "Listening.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <complex>
#include <numbers>
#include <stdexcept>
#include <string>
#include <utility>

namespace sparc::listening
{
namespace
{
using Bin = std::complex<double>;
using Spectrum = std::vector<Bin>;

void require(bool ok, const char* why)
{
    if (!ok) throw std::invalid_argument(why);
}

void validate(const Audio& audio, std::size_t count, const char* what)
{
    require(audio.size() == count && count && !audio.front().empty(), what);
    for (const auto& row : audio)
        require(row.size() == audio.front().size()
                && std::all_of(row.begin(), row.end(), [](float x) { return std::isfinite(x); }), what);
}

// Fixed transform plan reused across frames and all matrix paths.
class Transform
{
    std::vector<std::size_t> reverse;
    Spectrum roots;
public:
    explicit Transform(std::size_t n) : reverse(n), roots(n / 2)
    {
        for (std::size_t i = 1; i < n; ++i)
            reverse[i] = (reverse[i / 2] >> 1) | ((i & 1) * (n / 2));
        for (std::size_t i = 0; i < roots.size(); ++i)
            roots[i] = std::polar(1., -2. * std::numbers::pi * double(i) / double(n));
    }

    void run(Spectrum& x, bool inverse = false) const
    {
        const auto n = x.size();
        for (std::size_t i = 0; i < n; ++i)
            if (i < reverse[i]) std::swap(x[i], x[reverse[i]]);
        for (std::size_t half = 1; half < n; half *= 2)
            for (std::size_t start = 0; start < n; start += 2 * half)
                for (std::size_t j = 0; j < half; ++j)
                {
                    const auto w = roots[j * (n / (2 * half))];
                    const auto a = x[start + j];
                    const auto b = x[start + j + half] * (inverse ? std::conj(w) : w);
                    x[start + j] = a + b;
                    x[start + j + half] = a - b;
                }
        if (inverse)
            for (auto& value : x) value /= double(n);
    }
};

double ramp(double x)
{
    x = std::clamp(x, 0., 1.);
    return x * x * (3. - 2. * x);
}

Audio steer(const Audio& input, unsigned rate, const Settings& settings)
{
    constexpr int n = 1024, hop = n / 4;
    constexpr double root2 = std::numbers::sqrt2;
    const auto length = static_cast<std::ptrdiff_t>(input[0].size());
    Audio out(5, Signal(input[0].size()));
    Transform fft(n);
    Spectrum left(n), right(n), centre(n);
    Signal window(n);
    for (int i = 0; i < n; ++i)
        window[i] = float(std::sin(std::numbers::pi * (i + .5) / n));

    // Real inter-channel similarity is 1 for mono, 0 for a single side,
    // and -1 for polarity reversal. Smooth numerator and denominator together.
    std::vector<double> power(n / 2 + 1), cross(n / 2 + 1);
    const double memory = std::exp(-hop / (.024 * rate));
    for (std::ptrdiff_t start = hop - n; start < length; start += hop)
    {
        const int begin = int(std::max<std::ptrdiff_t>(0, -start));
        const int end = int(std::min<std::ptrdiff_t>(n, length - start));
        std::fill(left.begin(), left.end(), Bin{});
        std::fill(right.begin(), right.end(), Bin{});
        for (int i = begin; i < end; ++i)
        {
            left[i] = double(input[0][start + i]) * window[i];
            right[i] = double(input[1][start + i]) * window[i];
        }
        fft.run(left);
        fft.run(right);
        for (int k = 0; k <= n / 2; ++k)
        {
            const auto l = left[k], r = right[k];
            power[k] = memory * power[k] + std::norm(l) + std::norm(r);
            cross[k] = memory * cross[k] + 2. * std::real(l * std::conj(r));
        }
        for (int k = 0; k <= n / 2; ++k)
        {
            const int lo = std::max(0, k - 1), hi = std::min(n / 2, k + 1);
            const double p = power[lo] + 2. * power[k] + power[hi];
            const double history = p > 0 ? (cross[lo] + 2. * cross[k] + cross[hi]) / p : 0.;
            // A loud preceding image must not pull a new isolated tone into
            // the centre. Let history stabilise only ambiguous current bins.
            const double energy = std::norm(left[k]) + std::norm(right[k]);
            const double instant = energy > 0 ? 2. * std::real(left[k] * std::conj(right[k])) / energy : 0.;
            const double confidence = std::min(1., std::abs(instant));
            const double sim = instant + confidence * (1. - confidence) * (history - instant);
            const auto common = .5 * (left[k] + right[k]) * (settings.centre * ramp((sim - .6) / .4));
            const double high = ramp((double(k) * rate / n - 100.) / 150.);
            const double move = settings.surround * high * ramp((.96 - sim) / .76);
            centre[k] = root2 * common;
            left[k] = (left[k] - common) * (root2 * move);
            right[k] = (right[k] - common) * (root2 * move);
            if (k > 0 && k < n / 2)
            {
                centre[n-k] = std::conj(centre[k]);
                left[n-k] = std::conj(left[k]);
                right[n-k] = std::conj(right[k]);
            }
        }
        fft.run(centre, true);
        fft.run(left, true);
        fft.run(right, true);
        for (int i = begin; i < end; ++i)
        {
            const auto t = start + i;
            const double w = .5 * window[i]; // sum of four squared windows = 2
            out[2][t] += float(w * centre[i].real());
            out[3][t] += float(w * left[i].real());
            out[4][t] += float(w * right[i].real());
        }
    }
    // Compute the fronts as a residual to enforce the fold even at boundaries.
    for (int ear = 0; ear < 2; ++ear)
        for (std::size_t t = 0; t < input[0].size(); ++t)
            out[ear][t] = float(input[ear][t] - (double(out[2][t]) + out[3+ear][t]) / root2);
    return out;
}

// Sparse early returns only. No external decay donor, feedback or dry attenuation.
void reflections(Audio& scene, unsigned rate, float amount)
{
    if (amount == 0) return;
    const auto frames = scene[0].size();
    const auto tail = std::size_t(std::lround(.037 * rate));
    for (std::size_t k = 0; k < scene.size(); ++k)
    {
        auto& x = scene[k];
        const auto first = std::size_t(std::lround((k % 2 ? .013 : .011) * rate));
        x.resize(frames + tail);
        // Descending order reads only the unmodified input.
        for (auto i = frames; i-- > 0;)
        {
            x[i + first] += amount * .22f * x[i];
            x[i + 2 * first] -= amount * .14f * x[i];
            x[i + tail] += amount * .09f * x[i];
        }
    }
}

Audio pairConvolution(const Audio& scene, const Audio& filters)
{
    const auto taps = filters[0].size();
    const auto frames = scene[0].size();
    const auto n = std::bit_ceil(std::max<std::size_t>(1024, taps * 2));
    const auto block = n - taps + 1;
    Transform fft(n);
    std::vector<Spectrum> bank(filters.size(), Spectrum(n));
    for (std::size_t i = 0; i < filters.size(); ++i)
    {
        std::copy(filters[i].begin(), filters[i].end(), bank[i].begin());
        fft.run(bank[i]);
    }
    Audio out(2, Signal(frames + taps - 1));
    Spectrum src(n), sums[2] = {Spectrum(n), Spectrum(n)};
    for (std::size_t base = 0; base < frames; base += block)
    {
        const auto count = std::min(block, frames - base);
        for (auto& sum : sums) std::fill(sum.begin(), sum.end(), Bin{});
        for (std::size_t ch = 0; ch < scene.size(); ++ch)
        {
            std::copy_n(scene[ch].begin() + base, count, src.begin());
            std::fill(src.begin() + count, src.end(), Bin{});
            fft.run(src);
            for (int ear = 0; ear < 2; ++ear)
                for (std::size_t j = 0; j < n; ++j)
                    sums[ear][j] += src[j] * bank[2 * ch + ear][j];
        }
        for (int ear = 0; ear < 2; ++ear)
        {
            fft.run(sums[ear], true);
            for (std::size_t j = 0; j < count + taps - 1; ++j)
                out[ear][base + j] += float(sums[ear][j].real());
        }
    }
    return out;
}
}

Plan plan(const Settings& s, std::size_t channels)
{
    require(channels >= 1 && channels <= 16, "Expected 1 to 16 input channels");
    require(s.image == Image::original || s.image == Image::surround, "Invalid image");
    require(s.output == Output::speakers || s.output == Output::headphones, "Invalid output");
    require(s.transport == Transport::channels || s.transport == Transport::stereoXtc
            || s.transport == Transport::binauralXtc, "Invalid transport");
    for (float amount : {s.room, s.centre, s.surround})
        require(amount >= 0 && amount <= 1, "Mix controls must be in [0,1]");
    const bool upmix = s.image == Image::surround;
    require(!upmix || channels == 2, "Surround steering requires stereo");
    require(s.transport != Transport::stereoXtc || (!upmix && channels == 2),
            "Stereo XTC requires original stereo");
    const bool xtc = s.transport != Transport::channels;
    const bool headphones = s.output == Output::headphones;
    const auto scene = upmix ? 5u : channels;
    return {channels, scene, (xtc || headphones) ? 2u : scene,
            s.transport == Transport::binauralXtc, xtc, headphones};
}

Audio render(const Audio& source, unsigned rate, const Settings& s, const Filters& f)
{
    const auto route = plan(s, source.size());
    require(rate >= 32000 && rate <= 96000, "Expected a sample rate from 32 to 96 kHz");
    validate(source, route.sourceChannels, "Invalid input audio");
    const auto check = [](const Audio& fir, std::size_t inputs, const char* name)
    {
        validate(fir, 2 * inputs, name);
        require(fir[0].size() <= 65536, "Maximum impulse length is 65536 samples");
    };
    if (route.needsSceneBrir) check(f.sceneBrir, route.sceneChannels, "Invalid scene BRIR");
    if (route.needsXtc) check(f.xtc, 2, "Invalid XTC filters");
    if (route.needsPlaybackBrir)
        check(f.playbackBrir, route.needsXtc ? 2 : route.sceneChannels, "Invalid playback BRIR");

    auto signal = s.image == Image::surround ? steer(source, rate, s) : source;
    reflections(signal, rate, s.room);
    if (route.needsSceneBrir) signal = pairConvolution(signal, f.sceneBrir);
    if (route.needsXtc) signal = pairConvolution(signal, f.xtc);
    if (route.needsPlaybackBrir) signal = pairConvolution(signal, f.playbackBrir);
    validate(signal, route.outputChannels, "Output overflow");
    return signal;
}
}
