#include "LowLatencyPartitionedConvolver.h"
#include <algorithm>
#include <cmath>
#include <cstring>

namespace xtc::convolution
{
using DSP = LowLatencyPartitionedConvolver;
template <int H, int Start, int Stop> void DSP::Tier<H, Start, Stop>::fft(Z *z, bool inverse) const noexcept
{
    for (int j = 0; j < N; j++)
        if (j < rev[j])
            std::swap(z[j], z[rev[j]]);
    for (int n = 1; n < N; n *= 2)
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
    if (!parts)
        return;
    cur = 0;
    fill = offset;
    std::memset(hist, 0, parts * sizeof hist[0]);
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
        for (int k = 0; k < N; k++)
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
    if (!configured)
        return;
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
