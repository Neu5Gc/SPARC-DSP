#include "MasterFlagshipV2Renderer.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#if defined(__AVX2__) && (defined(__FMA__) || defined(_MSC_VER))
#include <immintrin.h>
#define SPARC_VECTOR_FIR 1
#endif
namespace xtc::adaptive
{
using std::max;
using std::min;
void MasterFlagshipV2Renderer::Protection::process(const float *in, float *out, int n) noexcept
{
    for (int i = 0; i < n; i++, in += 2, out += 2)
    {
        double displacement = 0, risk = 0;
        for (int j = 0; j < 2; j++)
        {
            v[j] += c.pole * (in[j] - v[j]);
            x[j] += c.pole * (v[j] - x[j]);
            lp[j] += c.low * (in[j] - lp[j]);
            displacement = max(displacement, std::abs(x[j]) * c.dc);
            risk = max(risk, max(displacement / c.knee, std::abs(lp[j])));
        }
        double u = min(1., max(0., (risk - .34) / .30));
        target =
            min(target + c.release * (1 - target), min(1 - .09 * u * u * (3 - 2 * u), .87 / max(.87, displacement)));
        g += c.smooth * (target - g);
        double y[2], peak = .976;
        for (int j = 0; j < 2; j++)
        {
            // Linked broadband component controls bass-to-voice tilt.
            y[j] = in[j] + (g - 1) * (.45 * lp[j] + .55 * in[j]);
            peak = max(peak, max(std::abs(y[j]), std::abs(1.5 * y[j] - .5 * prev[j])));
            prev[j] = y[j];
        }
        safety = min(safety + c.recover * (1 - safety), .976 / peak);
        // q = (x + v)/2. Bound its next step; x follows q by convex averaging.
        for (int j = 0; j < 2; j++)
        {
            const double a = c.pole, b = 1 - a, d = c.dc * a;
            const double zero = .5 * b * ((1 + a) * actualV[j] + actualX[j]);
            const double slope = .5 * (1 + a) * d;
            double w = y[j] * safety;
            const double pred = zero + slope * w;
            if (std::abs(pred) > .955)
            {
                double excess = std::abs(pred) - .955;
                w -= std::copysign(excess * excess / (.035 + excess) / slope, pred);
                w = std::clamp(w, -.976, .976);
            }
            out[j] = float(w);
            actualV[j] = b * actualV[j] + d * out[j];
            actualX[j] = b * actualX[j] + a * actualV[j];
        }
    }
}
void MasterFlagshipV2Renderer::reset() noexcept
{
    guard.reset();
    std::memset(x, 0, sizeof x);
    first = true;
    active = 0;
}
bool MasterFlagshipV2Renderer::setConfig(int rate, const float *taps, int count) noexcept
{
    if (!taps || (rate != 44100 && rate != 48000 && rate != 88200 && rate != 96000) ||
        count != (rate * 192 + 24000) / 48000)
        return false;
    for (int k = 0; k < count * 16; ++k)
        if (!std::isfinite(taps[k]))
            return false;
    for (int i = 0; i < B; ++i)
        fade[i] = float(.5 - .5 * std::cos(3.141592653589793 * i / (B - 1)));
    length = count;
    std::memcpy(bank, taps, count * 16 * sizeof(float));
    auto pole = [rate](double a) { return 1 - std::pow(1 - a, 48000. / rate); };
    guard.setConfig({1.65, pole(.020084), .82, pole(.185), pole(.000008), pole(.03), pole(.0003)});
    reset();
    return true;
}
bool MasterFlagshipV2Renderer::prepare(int rate, const float *taps, int count) noexcept
{

    return setConfig(rate, taps, count);
}
void MasterFlagshipV2Renderer::select(float mm, bool valid) noexcept
{
    if (!(std::abs(mm) <= 70) || !valid)
        mm = 0, valid = false;
    const float f = std::min(1.f, std::abs(mm) * .02f);
    const int stride = length * 4;
    auto center = bank + (valid ? 2 * stride : 0);
    auto side = valid ? bank + (mm < 0 ? 1 : 3) * stride : bank;
    active ^= 1;
    for (int k = 0; k < length; ++k)
        for (int i = 0; i < 2; ++i)
            for (int j = 0; j < 2; ++j)
            {
                int u = 4 * k + 2 * j + i;
                fir[active].h[i][k][j] = center[u] + f * (side[u] - center[u]);
            }
    if (first)
    {
        for (int i = 0; i < 2; ++i)
            std::memcpy(fir[1 - active].h[i], fir[active].h[i], length * 2 * sizeof(float));
        first = false;
    }
}
void MasterFlagshipV2Renderer::convolve(float *lo, float *ro, int n, const Fir &cfir) noexcept
{
    const auto &h = cfir.h;
#ifdef SPARC_VECTOR_FIR
    for (int j = 0; j < n; j += 32)
    {
        __m256 a = _mm256_setzero_ps(), b = a, c = a, d = a, e = a, f = a, g = a, u = a;
        for (int i = 0; i < 2; ++i)
            for (int k = 0; k < length; ++k)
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
        lo[j] = ro[j] = 0;
        for (int i = 0; i < 2; ++i)
            for (int k = 0; k < length; ++k)
            {
                lo[j] += x[i][T + j - k] * h[i][k][0];
                ro[j] += x[i][T + j - k] * h[i][k][1];
            }
    }
#endif
}
// Round SIMD reads within internal history only. No history reset on pose loss.
bool MasterFlagshipV2Renderer::process(const float *l, const float *r, float *lo, float *ro, float mm,
                                       bool valid, int frames) noexcept
{
    if (frames<1 || frames>B || !length || !l || !r || !lo || !ro || lo == ro)
        return false;
    select(mm, valid);
    for (int k = 0; k < frames; ++k)
    {
        x[0][T + k] = std::isfinite(l[k]) ? l[k] : 0.f;
        x[1][T + k] = std::isfinite(r[k]) ? r[k] : 0.f;
    }
    float next[2][B];
    const int padded=(frames+31)&~31;
    convolve(old[0], old[1], padded, fir[1 - active]);
    convolve(next[0], next[1], padded, fir[active]);
    for (int i = 0; i < 2; ++i)
    {
        const float *y = next[i];
        for (int k = 0; k < frames; ++k)
            bus[2 * k + i] = old[i][k] + fade[(k+1)*B/frames-1] * (y[k] - old[i][k]);
        std::memmove(x[i], x[i] + frames, T * sizeof(float));
    }
    guard.process(bus, bus, frames);
    for (int k = 0; k < frames; k++)
    {
        lo[k] = bus[2 * k];
        ro[k] = bus[2 * k + 1];
    }
    return true;
}

} // namespace xtc::adaptive
