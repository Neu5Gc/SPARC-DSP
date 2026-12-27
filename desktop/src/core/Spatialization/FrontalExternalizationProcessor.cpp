#include "FrontalExternalizationProcessor.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#if defined(__AVX2__) && (defined(__FMA__) || defined(_MSC_VER))
#include <immintrin.h>
#define SPARC_VECTOR_FIR 1
#endif
namespace xtc::spatial
{
bool FrontalExternalizationProcessor::prepare(const Hrir &ir) noexcept
{
    for (float v : ir)
        if (!std::isfinite(v))
            return false;
    std::memcpy(h, ir, sizeof h);
    reset();
    ready = true;
    return true;
}
bool FrontalExternalizationProcessor::setConfig(const Config &config) noexcept
{
    // Keep the fractional-delay allpass strictly stable over ±1.5 degrees.
    if (!(std::abs(config.samplesPerDegree) <= .6f && std::abs(config.shelf) <= 1.f))
        return false;
    for (int i = 0; i < 48; i++)
        if (!std::isfinite(config.gains[i]) || config.delays[i] < 0 || config.delays[i] >= 2048)
            return false;
    room = config;
    return true;
}
void FrontalExternalizationProcessor::reset() noexcept
{
    memset(buf, 0, sizeof buf);
    memset(ring, 0, sizeof ring);
    for (int c = 0; c < 2; c++)
        ringDry[c] = last[c] = out[c] = 0;
    pos = 0;
}
// n in {32,64,128}, smooth yaw in degrees, planar input, interleaved output
bool FrontalExternalizationProcessor::process(const float *x, const float *yaw, float *y, int n) noexcept
{
    if (!ready || !x || !yaw || !y || (n != 32 && n != 64 && n != 128))
        return false;
    memcpy(buf + 280, x, n * sizeof(float));
    for (int c = 0; c < 2; c++)
    {
        alignas(32) float dry[128];
#ifdef SPARC_VECTOR_FIR
        for (int i = 0; i < n; i += 32)
        {
            __m256 a = {}, b = {}, d = {}, e = {};
            for (int k = 0; k < 280; k++)
            {
                auto v = _mm256_set1_ps(h[c][k]);
                auto p = buf + 280 + i - k;
                a = _mm256_fmadd_ps(v, _mm256_loadu_ps(p), a);
                b = _mm256_fmadd_ps(v, _mm256_loadu_ps(p + 8), b);
                d = _mm256_fmadd_ps(v, _mm256_loadu_ps(p + 16), d);
                e = _mm256_fmadd_ps(v, _mm256_loadu_ps(p + 24), e);
            }
            _mm256_store_ps(dry + i, a);
            _mm256_store_ps(dry + i + 8, b);
            _mm256_store_ps(dry + i + 16, d);
            _mm256_store_ps(dry + i + 24, e);
        }
#else
        for (int i = 0; i < n; i++)
        {
            dry[i] = 0;
            for (int k = 0; k < 280; k++)
                dry[i] += h[c][k] * buf[280 + i - k];
        }
#endif
        for (int i = 0; i < n; i++)
        {
            int p = (pos + i) & 2047;
            ring[c][p] = dry[i] - room.shelf * ringDry[c];
            ringDry[c] = dry[i];
            float wet = 0;
            for (int k = 0; k < 24; k++)
                wet += room.gains[c * 24 + k] * ring[c][(p - room.delays[c * 24 + k]) & 2047];
            float delta = std::clamp(std::isfinite(yaw[i]) ? yaw[i] : 0.f, -1.5f, 1.5f) * room.samplesPerDegree *
                          (c ? -1.f : 1.f);
            float a = -delta / (2 + delta);
            out[c] = last[c] + a * (dry[i] - out[c]);
            last[c] = dry[i];
            y[2 * i + c] = out[c] + wet;
        }
    }
    pos = (pos + n) & 2047;
    memmove(buf, buf + n, 280 * sizeof(float));
    return true;
}

} // namespace xtc::spatial
