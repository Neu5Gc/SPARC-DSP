#include "MasterFlagshipXtcRenderer.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#if defined(__AVX2__) && (defined(__FMA__) || defined(_MSC_VER))
#include <immintrin.h>
#define SPARC_VECTOR_FIR 1
#endif
namespace xtc::adaptive
{
bool MasterFlagshipXtcRenderer::prepare(const Bank &taps, bool local) noexcept
{
    return setConfig(taps, local);
}
bool MasterFlagshipXtcRenderer::setConfig(const Bank &taps, bool local) noexcept
{
    for (float tap : taps)
        if (!std::isfinite(tap))
            return false;
    for (int i = 0; i < U; i++)
        fade[i] = float(.5 - .5 * std::cos(3.141592653589793 * i / (U - 1)));
    bank = taps;
    personal = local;
    reset();
    return true;
}
void MasterFlagshipXtcRenderer::reset() noexcept
{
    guard.reset();
    std::memset(x, 0, sizeof x);
    std::memset(history, 0, sizeof history);
    phase = active = 0;
    age = -1;
    first = true;
}
void MasterFlagshipXtcRenderer::select(Sensor z) noexcept
{
    double pos = z.mm, w = 0;
    if (std::abs(pos) <= 100 && std::abs(z.yaw) <= 60 && z.sigma >= 0 && z.sigma <= 100 && z.flags >= 0 &&
        z.flags <= 255)
    {
        int f = int(z.flags);
        if (first)
            std::fill_n(history, 3, pos);
        if ((f & 8) && age < 0)
        {
            age = 0;
            origin = pos;
            velocity = (pos - history[0]) / 3;
        }
        if (age >= 0)
        {
            if (!(f & 8) && (z.sigma < 8 || !(f & 16)))
                age = -1;
            else
            {
                pos = origin + velocity * (1.5 + 1.34 * std::min(age, 28));
                age = std::min(age + 1, 1024);
            }
        }
        history[0] = history[1];
        history[1] = history[2];
        history[2] = z.mm;
        w = 1 - .32 * std::min(1., std::abs(z.mm) / 30) * std::min(1., std::abs(z.yaw) / 10);
        w = std::min(w, std::clamp(1 - z.sigma * .19, .39, 1.));
        if (f & 24)
            w = std::min(w, .39);
        if (!personal)
        {
            // Interpolated HRIR support declines between yaw calibration nodes.
            double radius = std::clamp(std::abs(z.mm) / 18 + std::abs(z.yaw) / 6, 0., 1.);
            double gap = std::abs(z.yaw - 10 * std::round(z.yaw / 10));
            w = (1 - .67 * radius) * std::clamp(1 - gap / 3, 0., 1.);
        }
        if (age > 55)
            w = 0;
    }
    else
    {
        pos = 0;
        age = -1;
    }
    double u = std::clamp(pos * .2 + 16, 0., 32.);
    int j = std::min(int(u), 31);
    active ^= 1;
    for (int k = 0; k < T; ++k)
        for (int o = 0; o < 2; ++o)
            for (int i = 0; i < 2; ++i)
            {
                int h = k * 4 + 2 * o + i;
                double a = bank[j * K + h], b = bank[(j + 1) * K + h], s = bank[33 * K + h];
                fir[active].h[i][k][o] = float(s + w * (a + (u - j) * (b - a) - s));
            }
    if (first)
    {
        fir[1 - active] = fir[active];
        first = false;
    }
}
void MasterFlagshipXtcRenderer::convolve(float *lo, float *ro, int n, const Fir &cfir) noexcept
{
    const auto &h = cfir.h;
#ifdef SPARC_VECTOR_FIR
    for (int j = 0; j < n; j += 32)
    {
        __m256 a = _mm256_setzero_ps(), b = a, c = a, d = a, e = a, f = a, g = a, u = a;
        for (int i = 0; i < 2; ++i)
            for (int k = 0; k < T; ++k)
            {
                const float *p = x[i] + T + j - k;
                const auto L = _mm256_set1_ps(h[i][k][0]), R = _mm256_set1_ps(h[i][k][1]);
                const auto v0 = _mm256_loadu_ps(p), v1 = _mm256_loadu_ps(p + 8);
                const auto v2 = _mm256_loadu_ps(p + 16), v3 = _mm256_loadu_ps(p + 24);
                a = _mm256_fmadd_ps(v0, L, a);
                e = _mm256_fmadd_ps(v0, R, e);
                b = _mm256_fmadd_ps(v1, L, b);
                f = _mm256_fmadd_ps(v1, R, f);
                c = _mm256_fmadd_ps(v2, L, c);
                g = _mm256_fmadd_ps(v2, R, g);
                d = _mm256_fmadd_ps(v3, L, d);
                u = _mm256_fmadd_ps(v3, R, u);
            }
        _mm256_storeu_ps(lo + j, a);
        _mm256_storeu_ps(ro + j, e);
        _mm256_storeu_ps(lo + j + 8, b);
        _mm256_storeu_ps(ro + j + 8, f);
        _mm256_storeu_ps(lo + j + 16, c);
        _mm256_storeu_ps(ro + j + 16, g);
        _mm256_storeu_ps(lo + j + 24, d);
        _mm256_storeu_ps(ro + j + 24, u);
    }
#else
    for (int j = 0; j < n; ++j)
    {
        float left = 0, right = 0;
        for (int i = 0; i < 2; ++i)
            for (int k = 0; k < T; ++k)
            {
                left += x[i][T + j - k] * h[i][k][0];
                right += x[i][T + j - k] * h[i][k][1];
            }
        lo[j] = left;
        ro[j] = right;
    }
#endif
}
// Supply one fresh observation for each 384-frame boundary inside this block.
// Missing packet -> covariance fallback. Return number of boundaries consumed.
int MasterFlagshipXtcRenderer::process(const float *l, const float *r, float *lo, float *ro, int n,
                                       const Sensor *z) noexcept
{
    if (!bank || !l || !r || !lo || !ro || lo == ro || (n != 32 && n != 64 && n != 128))
        return -1;
    int changes = 0;
    for (int p = 0; p < n;)
    {
        if (!phase)
        {
            select(z ? *z : Sensor{0, 0, -1, 0});
            ++changes;
        }
        int len = std::min(n - p, U - phase);
        for (int i = 0; i < 2; ++i)
            std::memcpy(x[i] + T, (i ? r : l) + p, len * sizeof(float));
        convolve(old[0], old[1], len, fir[1 - active]);
        convolve(lo + p, ro + p, len, fir[active]);
        for (int i = 0; i < 2; ++i)
        {
            float *y = (i ? ro : lo) + p;
#ifdef SPARC_VECTOR_FIR
            for (int k = 0; k < len; k += 8)
            {
                auto a = _mm256_loadu_ps(old[i] + k), b = _mm256_loadu_ps(y + k);
                _mm256_storeu_ps(y + k, _mm256_fmadd_ps(_mm256_sub_ps(b, a), _mm256_loadu_ps(fade + phase + k), a));
            }
#else
            for (int k = 0; k < len; k++)
                y[k] = old[i][k] + (y[k] - old[i][k]) * fade[phase + k];
#endif
            std::memmove(x[i], x[i] + len, T * sizeof(float));
        }
        p += len;
        phase = (phase + len) % U;
    }
    // Linked gain is applied once to the combined speaker pair. Never
    // interpolate independent limiter histories or reset on a pose change.
    for (int k = 0; k < n; k++)
    {
        bus[2 * k] = lo[k];
        bus[2 * k + 1] = ro[k];
    }
    guard.process(bus, bus, n);
    for (int k = 0; k < n; k++)
    {
        lo[k] = bus[2 * k];
        ro[k] = bus[2 * k + 1];
    }
    return changes;
}

} // namespace xtc::adaptive
