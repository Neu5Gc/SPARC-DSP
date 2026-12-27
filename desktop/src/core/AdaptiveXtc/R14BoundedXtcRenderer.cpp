#include "../FiniteAudio.h"
#include "R14BoundedXtcRenderer.h"
#include <complex>
#include <vector>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstring>
#if defined(__AVX2__) && (defined(_MSC_VER) || defined(__FMA__))
#include <immintrin.h>
#endif

namespace xtc::adaptive
{
namespace
{
using Complex = std::complex<double>;
constexpr double pi = 3.141592653589793;
constexpr int fftSize = 8192;
using Renderer = R14BoundedXtcRenderer;

// Offline only. Evaluate stored floats in double, including the dry path.
// G has two columns, so we only need the 2x2 Gram matrix at each frequency.
struct Gram
{
    double left = 0, right = 0;
    Complex cross{};
    double largestSquared() const noexcept
    {
        return 0.5 * (left + right + std::hypot(left - right, 2 * std::abs(cross)));
    }
};

class DriveCheck
{
  public:
    DriveCheck() : reverse(fftSize), roots(fftSize / 2), left(fftSize), right(fftSize), bins(fftSize / 2 + 1)
    {
        for (int i = 1; i < fftSize; ++i)
            reverse[i] = (reverse[i / 2] >> 1) | ((i & 1) * (fftSize / 2));
        for (int i = 0; i < fftSize / 2; ++i)
            roots[i] = std::polar(1.0, -2 * pi * i / fftSize);
    }

    double bound(const float *cell, int outputs)
    {
        // After shifting the time origin to tap 480, sum upper bounds on
        // ||G''||. The dry stereo embedding has operator norm 1.
        constexpr int centre = Renderer::taps / 2;
        double curvature = (Renderer::delay - centre) * (Renderer::delay - centre);
        for (int k = 0; k < Renderer::taps; ++k)
        {
            double energy = 0;
            for (int c = 0; c < 2 * outputs; ++c)
            {
                const double x = cell[c * Renderer::taps + k];
                energy += x * x;
            }
            curvature += std::sqrt(energy) * (k - centre) * (k - centre);
        }
        std::fill(bins.begin(), bins.end(), Gram{});
        for (int s = 0; s < outputs; ++s)
        {
            transform(cell + (2 * s) * Renderer::taps, s == 0, left);
            transform(cell + (2 * s + 1) * Renderer::taps, s == 2, right);
            for (std::size_t i = 0; i < bins.size(); ++i)
            {
                bins[i].left += std::norm(left[i]);
                bins[i].right += std::norm(right[i]);
                bins[i].cross += left[i] * std::conj(right[i]);
            }
        }
        double peak = 0;
        for (const auto &bin : bins)
            peak = std::max(peak, bin.largestSquared());
        // Linear interpolation error between bins is <= max ||G''|| * dw^2 / 8.
        return std::sqrt(peak) + curvature * 0.5 * (pi / fftSize) * (pi / fftSize);
    }

  private:
    void transform(const float *h, bool dry, std::vector<Complex> &x) const
    {
        std::fill(x.begin(), x.end(), Complex{});
        for (int k = 0; k < Renderer::taps; ++k)
            x[reverse[k]] = h[k];
        if (dry) x[reverse[Renderer::delay]] += 1.;
        for (int size = 2; size <= fftSize; size *= 2)
            for (int base = 0; base < fftSize; base += size)
                for (int i = 0; i < size / 2; ++i)
                {
                    const auto a = x[base + i];
                    const auto b = x[base + i + size / 2] * roots[i * (fftSize / size)];
                    x[base + i] = a + b;
                    x[base + i + size / 2] = a - b;
                }
    }

    std::vector<int> reverse;
    std::vector<Complex> roots, left, right;
    std::vector<Gram> bins;
};
} // namespace

Renderer::Bank Renderer::Bank::certify(const float *keys, std::size_t keyCount, const float *filters,
                                       std::size_t filterCount, int outputs)
{
    if (!keys || !filters || keyCount % dimensions || keyCount < 4 * dimensions ||
        keyCount > 16384 * dimensions || (outputs != 3 && outputs != 5 && outputs != 7))
        return {};
    const auto count = keyCount / dimensions;
    const int stride = 2 * outputs * taps;
    if (filterCount != count * stride) return {};
    for (std::size_t i = 0; i < keyCount; ++i)
        if (!std::isfinite(keys[i])) return {};
    for (std::size_t i = 0; i < filterCount; ++i)
        if (!std::isfinite(filters[i])) return {};

    DriveCheck check;
    Bank result;
    for (std::size_t i = 0; i < count; ++i)
    {
        const double upper = check.bound(filters + i * stride, outputs);
        // Leave headroom for float rounding when mixing four cells. Both
        // the normalised weights and the fade are convex, including dry.
        if (!(upper <= driveLimit - 0.001)) return {};
        result.upper = std::max(result.upper, upper);
    }
    result.keys = keys;
    result.filters = filters;
    result.cells = static_cast<int>(count);
    result.speakers = outputs;
    return result;
}

Renderer::Config Renderer::Config::sensor(const float *z) noexcept
{
    if (!z || !(z[8] >= 0 && z[8] <= 65535) || !(z[6] >= 0 && z[7] >= 0)) return {{}, false};
    const int flags = static_cast<int>(z[8]);
    return {{2 * z[9], 2 * z[1], 2 * z[2], z[3], z[4], z[5], z[6], 2 * z[7], flags & 8 ? 5.f : 0.f,
             flags & 4 ? 5.f : 0.f},
            true};
}

bool Renderer::prepare(Bank next, double rate, int frames) noexcept
{
    bank = {};
    if (!next || rate != 48000 || frames != block) return false;
    bank = next;
    coefficients = bank.speakers * 2 * taps;
    for (int i = 0; i < interval; ++i)
        fade[i] = float(.5 - .5 * std::cos(pi * i / (interval - 1)));
    reset();
    return true;
}

void Renderer::reset() noexcept
{
    std::memset(history, 0, sizeof history);
    std::memset(endpoints, 0, sizeof endpoints);
    writePage = 0;
    readPage = 1;
    mailbox.store(2, std::memory_order_relaxed);
    current = phase = missed = 0;
}

// Single producer, nominal period 8 ms. Distance is in mm-equivalent units.
// A malformed or out-of-coverage request still publishes delayed dry.
bool Renderer::setConfig(const Config &c) noexcept
{
    if (!bank.cells) return false;
    auto *dst = pages[writePage];
    bool ok = true;
    for (float x : c.key)
        ok &= std::isfinite(x);
    if (c.enabled && ok)
    {
        double dist[4]{1e100, 1e100, 1e100, 1e100};
        int id[4]{};
        for (int i = 0; i < bank.cells; ++i)
        {
            double r = 0;
            for (int j = 0; j < dimensions; ++j)
            {
                double t = double(c.key[j]) - bank.keys[dimensions * i + j];
                r += t * t;
            }
            if (r >= dist[3]) continue;
            int k = 3;
            while (k && r < dist[k - 1])
            {
                dist[k] = dist[k - 1];
                id[k] = id[k - 1];
                --k;
            }
            dist[k] = r;
            id[k] = i;
        }
        ok = dist[0] <= 16. * 16.;
        if (ok)
        {
            double sum = 0;
            for (double &x : dist)
            {
                x += 1e-5;
                x = 1. / (x * std::sqrt(x));
                sum += x;
            }
            for (int k = 0; k < 4; ++k)
            {
                float w = float(dist[k] / sum);
                const auto *src = bank.filters + id[k] * coefficients;
                if (!k)
                {
                    for (int t = 0; t < coefficients; ++t)
                        dst[t] = src[t] * w;
                }
                else
                {
                    for (int t = 0; t < coefficients; ++t)
                        dst[t] += src[t] * w;
                }
            }
        }
    }
    if (!ok || !c.enabled) std::memset(dst, 0, coefficients * sizeof(float));
    // Producer, mailbox and consumer own distinct pages. A newer publication
    // can replace an unread one but cannot overwrite a consumer-owned page.
    writePage = mailbox.exchange(writePage | dirty, std::memory_order_acq_rel) & 3;
    return ok;
}

// Single consumer. One block per call. No dependence on producer progress.
bool Renderer::process(const float *const *input, float *const *output, int frames) noexcept
{
    if (!bank.cells || frames != block || !input || !output || !input[0] || !input[1]) return false;
    for (int s = 0; s < bank.speakers; ++s)
        if (!output[s]) return false;
    if (!phase)
    {
        current ^= 1;
        if (mailbox.load(std::memory_order_acquire) & dirty)
        {
            readPage = mailbox.exchange(readPage, std::memory_order_acq_rel) & 3;
            std::memcpy(endpoints[current], pages[readPage], coefficients * sizeof(float));
            missed = 0;
        }
        else if (++missed >= 3)
        {
            missed = 3;
            std::memset(endpoints[current], 0, coefficients * sizeof(float));
        }
        else
        {
            std::memcpy(endpoints[current], endpoints[1 - current], coefficients * sizeof(float));
        }
    }
    for (int ch = 0; ch < 2; ++ch)
    {
        std::memmove(history[ch], history[ch] + block, taps * sizeof(float));
        copyFiniteSamples(history[ch] + taps, input[ch], block);
    }
    for (int s = 0; s < bank.speakers; ++s)
    {
        alignas(32) float a[block], b[block];
        convolve(endpoints[1 - current] + 2 * taps * s, a);
        convolve(endpoints[current] + 2 * taps * s, b);
        for (int i = 0; i < block; ++i)
        {
            const float dry = s == 0   ? history[0][taps + i - delay]
                              : s == 2 ? history[1][taps + i - delay]
                                       : 0.f;
            output[s][i] = dry + (a[i] + fade[phase + i] * (b[i] - a[i]));
        }
    }
    phase = (phase + block) % interval;
    return true;
}

void Renderer::convolve(const float *h, float *y) const noexcept
{
#if defined(__AVX2__) && (defined(_MSC_VER) || defined(__FMA__))
    // Eight independent accumulators share each coefficient broadcast.
    static_assert(block % 64 == 0);
    for (int i = 0; i < block; i += 64)
    {
        __m256 a = _mm256_setzero_ps(), b = a, c = a, d = a, e = a, f = a, g = a, h3 = a;
        for (int ch = 0; ch < 2; ++ch)
        {
            const float *x = history[ch] + taps + i;
            for (int k = 0; k < taps; ++k)
            {
                const __m256 v = _mm256_set1_ps(h[ch * taps + k]);
                a = _mm256_fmadd_ps(v, _mm256_loadu_ps(x - k), a);
                b = _mm256_fmadd_ps(v, _mm256_loadu_ps(x - k + 8), b);
                c = _mm256_fmadd_ps(v, _mm256_loadu_ps(x - k + 16), c);
                d = _mm256_fmadd_ps(v, _mm256_loadu_ps(x - k + 24), d);
                e = _mm256_fmadd_ps(v, _mm256_loadu_ps(x - k + 32), e);
                f = _mm256_fmadd_ps(v, _mm256_loadu_ps(x - k + 40), f);
                g = _mm256_fmadd_ps(v, _mm256_loadu_ps(x - k + 48), g);
                h3 = _mm256_fmadd_ps(v, _mm256_loadu_ps(x - k + 56), h3);
            }
        }
        _mm256_storeu_ps(y + i, a);
        _mm256_storeu_ps(y + i + 8, b);
        _mm256_storeu_ps(y + i + 16, c);
        _mm256_storeu_ps(y + i + 24, d);
        _mm256_storeu_ps(y + i + 32, e);
        _mm256_storeu_ps(y + i + 40, f);
        _mm256_storeu_ps(y + i + 48, g);
        _mm256_storeu_ps(y + i + 56, h3);
    }
#else
    for (int i = 0; i < block; ++i)
    {
        float a = 0;
        for (int ch = 0; ch < 2; ++ch)
            for (int k = 0; k < taps; ++k)
                a += h[ch * taps + k] * history[ch][taps + i - k];
        y[i] = a;
    }
#endif
}

} // namespace xtc::adaptive
