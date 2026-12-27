#include "LowLatencyPartitionedConvolver.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#if defined(_MSC_VER) && defined(_M_X64) && !defined(__clang__)
#include <intrin.h>
#include <immintrin.h>
#define XTC_CONV_WIDE
#pragma float_control(precise, on, push)
#endif

namespace xtc::convolution
{
#ifdef XTC_CONV_WIDE
namespace
{
// Dispatch once before audio starts. Keep the baseline translation unit at SSE2.
const bool wide = [] {
    int r[4];
    __cpuid(r, 0);
    if (r[0] < 7)
        return false;
    __cpuidex(r, 1, 0);
    constexpr int required = (1 << 27) | (1 << 28);
    if ((r[2] & required) != required || (_xgetbv(0) & 0xe6) != 0xe6)
        return false;
    __cpuidex(r, 7, 0);
    return (r[1] & (1 << 16)) != 0;
}();

// Four independent complex products, retaining both rounding steps.
__forceinline __m512d product(__m512d a, __m512d b) noexcept
{
    const auto x = _mm512_mul_pd(_mm512_permute_pd(a, 0), b);
    const auto y = _mm512_mul_pd(_mm512_permute_pd(a, 255), _mm512_permute_pd(b, 85));
    return _mm512_mask_sub_pd(_mm512_add_pd(x, y), 0x55, x, y);
}

template <class Z>
__declspec(noinline) void butterflies(Z *z, const Z *tw, int size, bool inverse) noexcept
{
    static_assert(sizeof(Z) == 2 * sizeof(double));
    const auto sign = _mm512_maskz_set1_epi64(inverse ? 0xaa : 0, INT64_MIN);
    for (int n = 4; n < size; n *= 2)
        for (int i = 0; i < size; i += 2 * n)
            for (int j = 0; j < n; j += 4)
            {
                auto *base = z + i + j;
                const auto a = _mm512_loadu_pd(base);
                const auto w = _mm512_xor_si512(_mm512_loadu_si512(tw + n + j), sign);
                const auto t = product(_mm512_loadu_pd(base + n), _mm512_castsi512_pd(w));
                _mm512_storeu_pd(base, _mm512_add_pd(a, t));
                _mm512_storeu_pd(base + n, _mm512_sub_pd(a, t));
            }
}

template <class Z>
__declspec(noinline) void accumulate(Z *tmp, const Z *z, const Z *d, const Z *m, int size) noexcept
{
    const auto sign = _mm512_maskz_set1_epi64(0xaa, INT64_MIN);
    // DC wraps to itself. Leave it and the last three bins to scalar code.
    for (int k = 1; k < size - 3; k += 4)
    {
        const auto reverse = _mm512_shuffle_f64x2(_mm512_loadu_pd(z + size - k - 3),
                                                  _mm512_loadu_pd(z + size - k - 3), 0x1b);
        const auto reflected = _mm512_castsi512_pd(_mm512_xor_si512(_mm512_castpd_si512(reverse), sign));
        const auto sum = _mm512_add_pd(_mm512_loadu_pd(tmp + k), product(_mm512_loadu_pd(d + k), _mm512_loadu_pd(z + k)));
        _mm512_storeu_pd(tmp + k, _mm512_add_pd(sum, product(_mm512_loadu_pd(m + k), reflected)));
    }
}
} // namespace
#endif

using DSP = LowLatencyPartitionedConvolver;
template <int H, int Start, int Stop> void DSP::Tier<H, Start, Stop>::fft(Z *z, bool inverse) const noexcept
{
    for (int j = 0; j < N; j++)
        if (j < rev[j])
            std::swap(z[j], z[rev[j]]);
#ifdef XTC_CONV_WIDE
    const int limit = wide ? 4 : N;
#else
    constexpr int limit = N;
#endif
    for (int n = 1; n < limit; n *= 2)
        for (int i = 0; i < N; i += 2 * n)
            for (int j = 0; j < n; j++)
            {
                Z a = z[i + j], w = tw[n + j];
                if (inverse)
                    w.y = -w.y;
                Z t = z[i + j + n] * w;
                z[i + j] = a + t;
                z[i + j + n] = a - t;
            }
#ifdef XTC_CONV_WIDE
    if (wide)
        butterflies(z, tw, N, inverse);
#endif
}

// X = L + iR. The two real inputs are recovered from X[k] and conj(X[-k]).
// Fold inverse scaling into the direct and mirrored transfer functions.
template <int H, int Start, int Stop> void DSP::Tier<H, Start, Stop>::load(const Tap *f, int length) noexcept
{
    parts = ((std::max)(0, (std::min)(Stop, length) - Start) + H - 1) / H;
    if (!parts)
        return;
    for (int n = 1; n < N; n *= 2)
        for (int j = 0; j < n; j++)
        {
            double a = -3.141592653589793 * j / n;
            tw[n + j] = {std::cos(a), std::sin(a)};
        }
    rev[0] = 0;
    for (int j = 1; j < N; j++)
        rev[j] = (rev[j / 2] >> 1) + (j & 1) * (N / 2);
    for (int p = 0; p < parts; p++)
    {
        auto a = direct[p], b = mirror[p];
        std::fill_n(a, N, Z{});
        std::fill_n(b, N, Z{});
        for (int j = 0; j < H && Start + p * H + j < length; j++)
        {
            auto m = f[Start + p * H + j];
            a[j] = {(double(m.ll) + m.rr) / (2 * N), (double(m.rl) - m.lr) / (2 * N)};
            b[j] = {(double(m.ll) - m.rr) / (2 * N), (double(m.rl) + m.lr) / (2 * N)};
        }
        fft(a);
        fft(b);
    }
}

template <int H, int Start, int Stop> void DSP::Tier<H, Start, Stop>::reset(int offset) noexcept
{
    cur = 0;
    fill = offset;
    std::memset(hist, 0, sizeof hist);
    std::memset(time, 0, sizeof time);
    std::memset(ready, 0, sizeof ready);
}

template <int H, int Start, int Stop> void DSP::Tier<H, Start, Stop>::compute() noexcept
{
    std::memcpy(hist[cur], time, sizeof time);
    fft(hist[cur]);
    std::fill_n(tmp, N, Z{});
    int row = cur;
    for (int p = 0; p < parts; p++)
    {
        const Z *z = hist[row];
        int first = 0;
#ifdef XTC_CONV_WIDE
        if (wide)
        {
            tmp[0] = tmp[0] + direct[p][0] * z[0] + mirror[p][0] * Z{z[0].x, -z[0].y};
            accumulate(tmp, z, direct[p], mirror[p], N);
            first = N - 3;
        }
#endif
        for (int k = first; k < N; k++)
        {
            const auto reflected = z[(N - k) & (N - 1)];
            tmp[k] = tmp[k] + direct[p][k] * z[k] + mirror[p][k] * Z{reflected.x, -reflected.y};
        }
        if (--row < 0)
            row = parts - 1;
    }
    fft(tmp, true);
}

template <int H, int Start, int Stop> DSP::Z DSP::Tier<H, Start, Stop>::tick(Z x, bool last) noexcept
{
    static_assert(Start == 0 || Start == H);
    if (!parts)
        return {};
    const Z result = ready[fill];
    time[H + fill++] = x;
    // A split head hop uses zeroes for future input. Commit only full hops.
    if (fill == H || (Start == 0 && last))
    {
        compute();
        if constexpr (Start > 0)
            std::memcpy(ready, tmp + H, sizeof ready);
        if (fill == H)
        {
            if (++cur == parts)
                cur = 0;
            std::memcpy(time, time + H, sizeof(Z) * H);
            std::fill_n(time + H, H, Z{});
            fill = 0;
        }
    }
    return result;
}

bool DSP::prepare(double rate, int maxBlock, Mode mode) noexcept
{
    if (rate != 48000 || maxBlock <= 0)
        return false;
    uniform = mode == Mode::uniform;
    maximum = maxBlock;
    configured = false;
    return true;
}
bool DSP::setConfig(const Tap *taps, std::size_t count) noexcept
{
    if (!maximum || !taps || !count || count > capacity)
        return false;
    for (std::size_t k = 0; k < count; ++k)
    {
        const auto &t = taps[k];
        if (!std::isfinite(t.ll) || !std::isfinite(t.lr) || !std::isfinite(t.rl) || !std::isfinite(t.rr))
            return false;
    }
    int n = int(count);
    head.load(taps, uniform ? n : (std::min)(64, n));
    if (!uniform)
    {
        mid.load(taps, n);
        late.load(taps, n);
        tail.load(taps, n);
    }
    configured = true;
    reset();
    return true;
}
void DSP::reset() noexcept
{
    head.reset();
    // Stagger the delayed tiers with zero pre-roll.
    if (!uniform)
    {
        mid.reset();
        late.reset(32);
        tail.reset(96);
    }
}
bool DSP::process(const float *l, const float *r, float *left, float *right, int frames) noexcept
{
    if (!configured || !l || !r || !left || !right || left == right || frames <= 0 || frames > maximum)
        return false;
    Z delayed[32];
    for (int j = 0; j < frames;)
    {
        int start = head.fill;
        int n = (std::min)(32 - start, frames - j);
        for (int i = 0; i < n; i++)
        {
            const auto a = l[j + i], b = r[j + i];
            Z x{std::isfinite(a) ? a : 0.f, std::isfinite(b) ? b : 0.f};
            delayed[i] = uniform ? Z{} : mid.tick(x) + late.tick(x) + tail.tick(x);
            head.tick(x, i == n - 1);
        }
        for (int i = 0; i < n; i++)
        {
            Z y = delayed[i] + head.tmp[32 + start + i];
            left[j + i] = float(y.x);
            right[j + i] = float(y.y);
        }
        j += n;
    }
    return true;
}
} // namespace xtc::convolution
#ifdef XTC_CONV_WIDE
#pragma float_control(pop)
#endif
