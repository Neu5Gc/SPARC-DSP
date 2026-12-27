#include "BeatBacchXtcRenderer.h"

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdint>
#include <cstring>

#if defined(_MSC_VER) && defined(_M_X64)
#include <intrin.h>
#include <immintrin.h>
#elif defined(__AVX2__) && defined(__FMA__)
#include <immintrin.h>
#endif

namespace xtc::adaptive
{
namespace
{
using Renderer = BeatBacchXtcRenderer;
using Complex = std::complex<double>;
constexpr double pi = 3.141592653589793;

// Only a bit-exact unit matrix can bypass the FIR. In particular, never
// classify tiny nonzero taps as zero under a flush-to-zero FP mode.
bool isIdentity(const float* matrix) noexcept
{
    static constexpr float unit[4 * Renderer::activeTaps] {1, 0, 0, 1};
    return std::memcmp(matrix, unit, sizeof unit) == 0;
}

// A common delay and independent output delays are unitary at every
// frequency. Evaluate the compact matrix before applying either delay.
double driveUpperBound(const float* h, int grid = 4096) noexcept
{
    double curvature = 0;
    for (int k = 0; k < Renderer::activeTaps; ++k)
    {
        double energy = 0;
        for (int j = 0; j < 4; ++j)
        {
            const double x = h[4 * k + j];
            energy += x * x;
        }
        const auto* t = h + 4 * k;
        const double det = double(t[0]) * t[3] - double(t[1]) * t[2];
        const double half = energy * .5;
        // Spectral norm per tap, as in the R3 calibration bound.
        const double norm = std::sqrt(half + std::sqrt((std::max)(0., half * half - det * det)));
        curvature += k * k * (grid == 4096 ? std::sqrt(energy) : norm);
    }

    double peakSquared = 0;
    for (int bin = 0; bin <= grid / 2; ++bin)
    {
        const auto z = std::polar(1.0, -2 * pi * bin / grid);
        Complex a {}, b {}, c {}, d {};
        for (int k = Renderer::activeTaps - 1; k >= 0; --k)
        {
            a = a * z + double(h[4 * k]);
            b = b * z + double(h[4 * k + 1]);
            c = c * z + double(h[4 * k + 2]);
            d = d * z + double(h[4 * k + 3]);
        }
        // Largest eigenvalue of H*H.
        const double l = std::norm(a) + std::norm(c);
        const double r = std::norm(b) + std::norm(d);
        const double cross = std::abs(std::conj(a) * b + std::conj(c) * d);
        const double largest = 0.5 * (l + r + std::hypot(l - r, 2 * cross));
        peakSquared = (std::max)(peakSquared, largest);
    }
    // Linear interpolation is convex. Between bins the operator norm of
    // the interpolation error is <= max ||H''|| * (2 pi / grid)^2 / 8.
    return std::sqrt(peakSquared) + curvature * (0.5 * pi * pi / (grid * grid));
}

#if defined(_MSC_VER) && defined(_M_X64)
bool supportsFma() noexcept
{
    int cpu[4];
    __cpuid(cpu, 1);
    constexpr int required = (1 << 12) | (1 << 27) | (1 << 28); // FMA, OSXSAVE, AVX
    return (cpu[2] & required) == required && (_xgetbv(0) & 6) == 6;
}
__declspec(noinline)
#elif defined(__AVX2__) && defined(__FMA__)
constexpr bool supportsFma() noexcept { return true; }
#else
constexpr bool supportsFma() noexcept { return false; }
#endif
#if (defined(_MSC_VER) && defined(_M_X64)) || (defined(__AVX2__) && defined(__FMA__))
// Preserve the R2 tap-major, input-minor accumulation order.
void convolve32(const float h[][2], const float* const x[2], float* y, int frames) noexcept
{
    // Eight independent FMA chains share one coefficient broadcast.
    // Keep the 32-frame path for the padded tail and short fragments.
    int j = 0;
    for (; j + 64 <= frames; j += 64)
    {
        __m256 acc[8] {};
        for (int k = 0; k < Renderer::activeTaps; ++k)
            for (int i = 0; i < 2; ++i)
            {
                const __m256 v = _mm256_set1_ps(h[k][i]);
                const float* p = x[i] + j - k;
                for (int t = 0; t < 8; ++t)
                    acc[t] = _mm256_fmadd_ps(_mm256_loadu_ps(p + t * 8), v, acc[t]);
            }
        for (int t = 0; t < 8; ++t)
            _mm256_storeu_ps(y + j + 8 * t, acc[t]);
    }
    for (; j < frames; j += 32)
    {
        __m256 a = _mm256_setzero_ps(), b = a, c = a, d = a;
        for (int k = 0; k < Renderer::activeTaps; ++k)
            for (int i = 0; i < 2; ++i)
            {
                const __m256 v = _mm256_set1_ps(h[k][i]);
                const float* p = x[i] + j - k;
                a = _mm256_fmadd_ps(_mm256_loadu_ps(p), v, a);
                b = _mm256_fmadd_ps(_mm256_loadu_ps(p + 8), v, b);
                c = _mm256_fmadd_ps(_mm256_loadu_ps(p + 16), v, c);
                d = _mm256_fmadd_ps(_mm256_loadu_ps(p + 24), v, d);
            }
        _mm256_storeu_ps(y + j, a);
        _mm256_storeu_ps(y + j + 8, b);
        _mm256_storeu_ps(y + j + 16, c);
        _mm256_storeu_ps(y + j + 24, d);
    }
}

#if defined(_MSC_VER)
__declspec(noinline)
#endif
// R3 shares each input vector between the two speaker accumulators.
// A partial final vector reads only the unused end of the 128-frame scratch.
void stereo32(const float h[][Renderer::activeTaps][2], const float* const x[2],
              float* left, float* right, int frames) noexcept
{
    for (int j = 0; j < frames; j += 32)
    {
        __m256 l[4] {}, r[4] {};
        for (int i = 0; i < 2; ++i)
            for (int k = 0; k < Renderer::activeTaps; ++k)
            {
                const auto a = _mm256_set1_ps(h[0][k][i]);
                const auto b = _mm256_set1_ps(h[1][k][i]);
                for (int t = 0; t < 4; ++t)
                {
                    const auto v = _mm256_loadu_ps(x[i] + j - k + 8 * t);
                    l[t] = _mm256_fmadd_ps(v, a, l[t]);
                    r[t] = _mm256_fmadd_ps(v, b, r[t]);
                }
            }
        const auto bytes = (std::min)(32, frames - j) * sizeof(float);
        std::memcpy(left + j, l, bytes);
        std::memcpy(right + j, r, bytes);
    }
}
#endif
} // namespace

Renderer::Bank Renderer::Bank::certify(const float* matrix, std::size_t count,
                                       int leftPeak, int rightPeak) noexcept
{
    if (!matrix || count != 4 * taps || leftPeak < 0 || rightPeak < 0 ||
        std::abs(leftPeak - rightPeak) > maxAlignment)
        return {};

    for (int j = 0; j < 4 * taps; ++j)
    {
        // Inspect the representation even in fast-math builds.
        std::uint32_t bits;
        std::memcpy(&bits, matrix + j, sizeof(bits));
        bits &= 0x7fffffffU;
        if (bits >= 0x7f800000U) return {};
        if ((j < 4 * delay || j >= 4 * (delay + activeTaps)) && bits != 0) return {};
    }

    Bank bank;
    bank.upper = driveUpperBound(matrix + 4 * delay);
    if (!(bank.upper > 0 && bank.upper <= driveLimit)) return {};
    const int latest = (std::max)(leftPeak, rightPeak);
    bank.onset[0] += latest - leftPeak;
    bank.onset[1] += latest - rightPeak;
    for (int s = 0; s < 2; ++s)
        for (int k = 0; k < activeTaps; ++k)
            for (int i = 0; i < 2; ++i)
                bank.h[s][k][i] = matrix[4 * (delay + k) + 2 * s + i];
    bank.identity = isIdentity(matrix + 4 * delay);
    return bank;
}

Renderer::Bank Renderer::Bank::certifyR3(const float* matrix, std::size_t count) noexcept
{
    if (!matrix || count != 4 * activeTaps) return {};
    for (int j = 0; j < 4 * activeTaps; ++j)
    {
        std::uint32_t bits;
        std::memcpy(&bits, matrix + j, sizeof bits);
        if ((bits & 0x7fffffffU) >= 0x7f800000U) return {};
        const int path = j % 4;
        if ((path == 0 || path == 3) && std::abs(matrix[j]) > std::abs(matrix[path]))
            return {};
    }
    if (!matrix[0] || !matrix[3]) return {};
    Bank result;
    result.upper = driveUpperBound(matrix, 32768);
    if (!(result.upper > 0 && result.upper <= r3Limit)) return {};
    for (int s = 0; s < 2; ++s)
    {
        result.onset[s] = 0;
        for (int k = 0; k < activeTaps; ++k)
            for (int i = 0; i < 2; ++i)
                result.h[s][k][i] = matrix[4 * k + 2 * s + i];
    }
    result.identity = isIdentity(matrix);
    return result;
}

bool Renderer::prepare(double sampleRate, int maxBlockSize) noexcept
{
    maximum = 0;
    writer = 0;
    mailbox.store(1, std::memory_order_relaxed);
    current = 2;
    next = 3;
    pages[current] = {};
    fading = false;
    reset();
    if (sampleRate != 48000 || maxBlockSize <= 0) return false;
    maximum = maxBlockSize;
    vectorized = supportsFma();
    for (int i = 0; i < interval; ++i)
        fade[i] = float(0.5 - 0.5 * std::cos(pi * i / (interval - 1)));
    return true;
}

void Renderer::reset() noexcept
{
    std::memset(history, 0, sizeof history);
    phase = 0;
    if (fading) std::swap(current, next);
    fading = false;
    receive(true);
}

bool Renderer::setConfig(const Bank& bank) noexcept
{
    if (!maximum || !bank) return false;
    pages[writer] = bank;
    writer = mailbox.exchange(writer | dirty, std::memory_order_acq_rel) & ~dirty;
    return true;
}

void Renderer::receive(bool immediate) noexcept
{
    if (!(mailbox.load(std::memory_order_acquire) & dirty)) return;
    next = mailbox.exchange(next, std::memory_order_acq_rel) & ~dirty;
    if (immediate || !pages[current]) std::swap(current, next);
    else fading = true;
}

bool Renderer::process(const float* left, const float* right, float* outLeft, float* outRight,
                       int frames) noexcept
{
    if (!left || !right || !outLeft || !outRight || outLeft == outRight ||
        frames <= 0 || frames > maximum)
        return false;

    for (int pos = 0; pos < frames;)
    {
        if (!phase) receive(false);
        if (!pages[current]) return false;
        const int n = (std::min)({block, frames - pos, interval - phase});
        for (int i = 0; i < 2; ++i)
        {
            // Keep non-finite input out of both banks and future blocks.
            const auto* src = (i ? right : left) + pos;
            auto* dst = history[i] + historySize;
            for (int k = 0; k < n; ++k)
                dst[k] = std::isfinite(src[k]) ? src[k] : 0.f;
        }
        auto render = [&](const Bank& bank, float* l, float* r) noexcept
        {
            if (bank.identity)
            {
                std::memcpy(l, history[0] + historySize - bank.onset[0], n * sizeof(float));
                std::memcpy(r, history[1] + historySize - bank.onset[1], n * sizeof(float));
                return;
            }
#if (defined(_MSC_VER) && defined(_M_X64)) || (defined(__AVX2__) && defined(__FMA__))
            if (vectorized && !bank.onset[0] && !bank.onset[1])
            {
                const float* x[] {history[0] + historySize, history[1] + historySize};
                stereo32(bank.h, x, l, r, n);
                return;
            }
#endif
            convolve(bank, 0, l, n);
            convolve(bank, 1, r, n);
        };
        render(pages[current], outLeft + pos, outRight + pos);
        if (fading)
        {
            float destination[2][block];
            render(pages[next], destination[0], destination[1]);
            for (int s = 0; s < 2; ++s)
            {
                float* y = (s ? outRight : outLeft) + pos;
                for (int j = 0; j < n; ++j)
                    y[j] += fade[phase + j] * (destination[s][j] - y[j]);
            }
        }
        // Advance by the number just consumed, even if the next chunk differs.
        for (auto& channel : history)
            std::memmove(channel, channel + n, historySize * sizeof(float));
        pos += n;
        phase += n;
        if (phase == interval)
        {
            if (fading) std::swap(current, next);
            fading = false;
            phase = 0;
        }
    }
    return true;
}

void Renderer::convolve(const Bank& bank, int s, float* output, int frames) const noexcept
{
    const int start = historySize - bank.onset[s];
    const float* x[2] {history[0] + start, history[1] + start};
#if (defined(_MSC_VER) && defined(_M_X64)) || (defined(__AVX2__) && defined(__FMA__))
    if (vectorized)
    {
        const int full = frames / 32 * 32;
        convolve32(bank.h[s], x, output, full);
        if (frames != full)
        {
            // The last vector ends at or before the 128-frame scratch
            // boundary even for zero-onset R3. Ignore unused lanes.
            static_assert(block % 32 == 0);
            const float* tail[2] {x[0] + full, x[1] + full};
            float last[32];
            convolve32(bank.h[s], tail, last, 32);
            std::memcpy(output + full, last, (frames - full) * sizeof(float));
        }
        return;
    }
#endif
    for (int j = 0; j < frames; ++j)
    {
        double sum = 0;
        for (int k = 0; k < activeTaps; ++k)
            for (int i = 0; i < 2; ++i)
                sum += double(bank.h[s][k][i]) * x[i][j - k];
        output[j] = float(sum);
    }
}
} // namespace xtc::adaptive
