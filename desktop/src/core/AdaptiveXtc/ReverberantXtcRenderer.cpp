#include "../FiniteAudio.h"
#include "ReverberantXtcRenderer.h"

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
using Renderer = ReverberantXtcRenderer;
using Complex = std::complex<double>;
constexpr double pi = 3.141592653589793;

// Largest eigenvalue of H*H for the two speaker rows.
double normSquared(Complex a, Complex b, Complex c, Complex d) noexcept
{
    const double l = std::norm(a) + std::norm(c);
    const double r = std::norm(b) + std::norm(d);
    const double cross = std::abs(std::conj(a) * b + std::conj(c) * d);
    return 0.5 * (l + r + std::hypot(l - r, 2 * cross));
}

// Remove the common delay (unit magnitude). Between grid points the linear
// interpolant is convex and its error is bounded by max ||H''|| * step^2/8.
// Use the same sum of tap spectral norms as the offline room designer.
double driveUpperBound(const float* h, int length) noexcept
{
    constexpr double grid = 65536.0;
    double curvature = 0;
    for (int k = 1; k < length; ++k)
    {
        const float* p = h + 4 * k;
        curvature += k * k * std::sqrt(normSquared(p[0], p[1], p[2], p[3]));
    }

    double peakSquared = 0;
    const int lastBin = length == 1 ? 0 : int(grid / 2);
    for (int bin = 0; bin <= lastBin; ++bin)
    {
        const auto z = std::polar(1.0, -2 * pi * bin / grid);
        Complex a {}, b {}, c {}, d {};
        for (int k = length - 1; k >= 0; --k)
        {
            const float* p = h + 4 * k;
            a = a * z + double(p[0]);
            b = b * z + double(p[1]);
            c = c * z + double(p[2]);
            d = d * z + double(p[3]);
        }
        peakSquared = (std::max)(peakSquared, normSquared(a, b, c, d));
    }
    return std::sqrt(peakSquared) + curvature * (0.5 * pi * pi / (grid * grid));
}

#if defined(_MSC_VER) && defined(_M_X64)
bool supportsFma() noexcept
{
    int cpu[4];
    __cpuid(cpu, 1);
    constexpr int required = (1 << 12) | (1 << 27) | (1 << 28);
    return (cpu[2] & required) == required && (_xgetbv(0) & 6) == 6;
}
// Check OS preservation of opmask and ZMM state before entering this kernel.
const bool hasAvx512 = [] {
    int cpu[4];
    __cpuid(cpu, 0);
    if (cpu[0] < 7 || !supportsFma() || (_xgetbv(0) & 0xe6) != 0xe6) return false;
    __cpuidex(cpu, 7, 0);
    return (cpu[1] & (1 << 16)) != 0;
}();

// Share each coefficient across a full block without reordering taps.
__declspec(noinline)
void convolve128(const float h[][2][Renderer::taps - Renderer::delay], int length,
                 const float* const x[2], float* left, float* right) noexcept
{
    static_assert(Renderer::block == 128);
    __m512 l0 = _mm512_setzero_ps(), l1 = l0, l2 = l0, l3 = l0, l4 = l0, l5 = l0, l6 = l0, l7 = l0;
    __m512 r0 = _mm512_setzero_ps(), r1 = r0, r2 = r0, r3 = r0, r4 = r0, r5 = r0, r6 = r0, r7 = r0;
    for (int i = 0; i < 2; ++i)
        for (int k = 0; k < length; ++k)
        {
            const auto u = _mm512_set1_ps(h[0][i][k]);
            const auto v = _mm512_set1_ps(h[1][i][k]);
            const float* p = x[i] - k;
            const auto a0 = _mm512_loadu_ps(p + 0);
            l0 = _mm512_fmadd_ps(a0, u, l0);
            r0 = _mm512_fmadd_ps(a0, v, r0);
            const auto a1 = _mm512_loadu_ps(p + 16);
            l1 = _mm512_fmadd_ps(a1, u, l1);
            r1 = _mm512_fmadd_ps(a1, v, r1);
            const auto a2 = _mm512_loadu_ps(p + 32);
            l2 = _mm512_fmadd_ps(a2, u, l2);
            r2 = _mm512_fmadd_ps(a2, v, r2);
            const auto a3 = _mm512_loadu_ps(p + 48);
            l3 = _mm512_fmadd_ps(a3, u, l3);
            r3 = _mm512_fmadd_ps(a3, v, r3);
            const auto a4 = _mm512_loadu_ps(p + 64);
            l4 = _mm512_fmadd_ps(a4, u, l4);
            r4 = _mm512_fmadd_ps(a4, v, r4);
            const auto a5 = _mm512_loadu_ps(p + 80);
            l5 = _mm512_fmadd_ps(a5, u, l5);
            r5 = _mm512_fmadd_ps(a5, v, r5);
            const auto a6 = _mm512_loadu_ps(p + 96);
            l6 = _mm512_fmadd_ps(a6, u, l6);
            r6 = _mm512_fmadd_ps(a6, v, r6);
            const auto a7 = _mm512_loadu_ps(p + 112);
            l7 = _mm512_fmadd_ps(a7, u, l7);
            r7 = _mm512_fmadd_ps(a7, v, r7);
        }
    _mm512_storeu_ps(left + 0, l0); _mm512_storeu_ps(right + 0, r0);
    _mm512_storeu_ps(left + 16, l1); _mm512_storeu_ps(right + 16, r1);
    _mm512_storeu_ps(left + 32, l2); _mm512_storeu_ps(right + 32, r2);
    _mm512_storeu_ps(left + 48, l3); _mm512_storeu_ps(right + 48, r3);
    _mm512_storeu_ps(left + 64, l4); _mm512_storeu_ps(right + 64, r4);
    _mm512_storeu_ps(left + 80, l5); _mm512_storeu_ps(right + 80, r5);
    _mm512_storeu_ps(left + 96, l6); _mm512_storeu_ps(right + 96, r6);
    _mm512_storeu_ps(left + 112, l7); _mm512_storeu_ps(right + 112, r7);
}

__declspec(noinline)
#elif defined(__AVX2__) && defined(__FMA__)
constexpr bool supportsFma() noexcept { return true; }
#else
constexpr bool supportsFma() noexcept { return false; }
#endif
#if (defined(_MSC_VER) && defined(_M_X64)) || (defined(__AVX2__) && defined(__FMA__))
// Parallelize over frames only, preserving the research input-then-tap order.
void convolve32(const float h[][2][Renderer::taps - Renderer::delay], int length,
                const float* const x[2], float* left, float* right, int frames) noexcept
{
    for (int j = 0; j < frames; j += 32)
    {
        __m256 l0 = _mm256_setzero_ps(), l1 = l0, l2 = l0, l3 = l0;
        __m256 r0 = l0, r1 = l0, r2 = l0, r3 = l0;
        for (int i = 0; i < 2; ++i)
            for (int k = 0; k < length; ++k)
            {
                const float* p = x[i] + j - k;
                const auto u = _mm256_set1_ps(h[0][i][k]);
                const auto v = _mm256_set1_ps(h[1][i][k]);
                const auto a = _mm256_loadu_ps(p), b = _mm256_loadu_ps(p + 8);
                const auto c = _mm256_loadu_ps(p + 16), d = _mm256_loadu_ps(p + 24);
                l0 = _mm256_fmadd_ps(a, u, l0); r0 = _mm256_fmadd_ps(a, v, r0);
                l1 = _mm256_fmadd_ps(b, u, l1); r1 = _mm256_fmadd_ps(b, v, r1);
                l2 = _mm256_fmadd_ps(c, u, l2); r2 = _mm256_fmadd_ps(c, v, r2);
                l3 = _mm256_fmadd_ps(d, u, l3); r3 = _mm256_fmadd_ps(d, v, r3);
            }
        _mm256_storeu_ps(left + j, l0);       _mm256_storeu_ps(right + j, r0);
        _mm256_storeu_ps(left + j + 8, l1);   _mm256_storeu_ps(right + j + 8, r1);
        _mm256_storeu_ps(left + j + 16, l2);  _mm256_storeu_ps(right + j + 16, r2);
        _mm256_storeu_ps(left + j + 24, l3);  _mm256_storeu_ps(right + j + 24, r3);
    }
}
#endif
} // namespace

Renderer::Bank Renderer::Bank::certify(const float* matrix, std::size_t count) noexcept
{
    if (!matrix || count != 4 * taps) return {};
    Bank bank;
    for (int j = 0; j < 4 * taps; ++j)
    {
        // Check the representation even under fast math and flush-to-zero.
        std::uint32_t bits;
        std::memcpy(&bits, matrix + j, sizeof(bits));
        bits &= 0x7fffffffU;
        if (bits >= 0x7f800000U || (j < 4 * delay && bits != 0)) return {};
        if (bits != 0) bank.length = j / 4 - delay + 1;
    }
    if (!bank.length) return {};
    const float* h = matrix + 4 * delay;
    bank.upper = driveUpperBound(h, bank.length);
    if (!(bank.upper > 0 && bank.upper <= driveLimit)) return {};
    for (int k = 0; k < bank.length; ++k)
        for (int s = 0; s < 2; ++s)
            for (int i = 0; i < 2; ++i)
                bank.h[s][i][k] = h[4 * k + 2 * s + i];
    return bank;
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
    for (int j = 0; j < interval; ++j)
        fade[j] = float(0.5 - 0.5 * std::cos(pi * j / (interval - 1)));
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
        copyFiniteSamples(history[0] + taps, left + pos, n);
        copyFiniteSamples(history[1] + taps, right + pos, n);
        float* l = outLeft + pos;
        float* r = outRight + pos;
        convolve(pages[current], l, r, n);
        if (fading)
        {
            float a[block], b[block];
            convolve(pages[next], a, b, n);
            for (int j = 0; j < n; ++j)
            {
                const float w = fade[phase + j];
                l[j] += w * (a[j] - l[j]);
                r[j] += w * (b[j] - r[j]);
            }
        }
        for (auto& channel : history)
            std::memmove(channel, channel + n, taps * sizeof(float));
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

void Renderer::convolve(const Bank& bank, float* left, float* right, int frames) const noexcept
{
    const float* x[2] {history[0] + taps - delay, history[1] + taps - delay};
#if (defined(_MSC_VER) && defined(_M_X64)) || (defined(__AVX2__) && defined(__FMA__))
#if defined(_MSC_VER) && defined(_M_X64)
    if (frames == block && hasAvx512)
    {
        convolve128(bank.h, bank.length, x, left, right);
        return;
    }
#endif
    if (vectorized)
    {
        const int full = frames / 32 * 32;
        convolve32(bank.h, bank.length, x, left, right, full);
        if (frames != full)
        {
            // All 32 lanes lie in past history even for a one-frame tail.
            static_assert(delay >= 32);
            const float* tail[2] {x[0] + full, x[1] + full};
            float l[32], r[32];
            convolve32(bank.h, bank.length, tail, l, r, 32);
            std::memcpy(left + full, l, (frames - full) * sizeof(float));
            std::memcpy(right + full, r, (frames - full) * sizeof(float));
        }
        return;
    }
#endif
    for (int j = 0; j < frames; ++j)
    {
        float l = 0, r = 0;
        for (int i = 0; i < 2; ++i)
            for (int k = 0; k < bank.length; ++k)
            {
                l = std::fma(x[i][j - k], bank.h[0][i][k], l);
                r = std::fma(x[i][j - k], bank.h[1][i][k], r);
            }
        left[j] = l;
        right[j] = r;
    }
}
} // namespace xtc::adaptive
