#include "../FiniteAudio.h"
#include "MultiRateXtcRenderer.h"
#include <algorithm>
#include <cmath>
#include <cstring>

#if defined(__AVX2__) && (defined(__FMA__) || defined(_MSC_VER))
#include <immintrin.h>
#define SPARC_VECTOR_FIR 1
#endif
namespace xtc::adaptive
{

bool MultiRateXtcRenderer::prepare(int rate, const float *bank, int count) noexcept
{
    if (!bank || count <= 0 || count != taps(rate))
        return false;
    for (int i = 0; i < 4 * count; ++i)
        if (!std::isfinite(bank[i]))
            return false;
    n = count;
    std::memcpy(h, bank, n * sizeof h[0]);
    reset();
    return true;
}
void MultiRateXtcRenderer::reset() noexcept
{
    std::memset(x, 0, sizeof x);
}
bool MultiRateXtcRenderer::process(const float *in, float *out) noexcept
{
    if (!in || !out || !n)
        return false;
    for (int i = 0; i < B; i++)
        for (int c = 0; c < 2; c++)
            x[c][n + i] = finiteSample(in[2 * i + c]);
    float y[2][B];
#ifdef SPARC_VECTOR_FIR
    for (int j = 0; j < B; j += 16)
    {
        auto a = _mm256_setzero_ps(), b = a, c = a, d = a;
        for (int k = 0; k < n; k++)
            for (int s = 0; s < 2; s++)
            {
                const float *p = x[s] + n + j - k;
                auto l = _mm256_set1_ps(h[k][s]), r = _mm256_set1_ps(h[k][2 + s]);
                auto u = _mm256_loadu_ps(p), v = _mm256_loadu_ps(p + 8);
                a = _mm256_fmadd_ps(l, u, a);
                b = _mm256_fmadd_ps(r, u, b);
                c = _mm256_fmadd_ps(l, v, c);
                d = _mm256_fmadd_ps(r, v, d);
            }
        _mm256_storeu_ps(y[0] + j, a);
        _mm256_storeu_ps(y[1] + j, b);
        _mm256_storeu_ps(y[0] + j + 8, c);
        _mm256_storeu_ps(y[1] + j + 8, d);
    }
#else
    for (auto &channel : y)
        std::fill_n(channel, B, 0.f);
    for (int k = 0; k < n; ++k)
        for (int s = 0; s < 2; ++s)
            for (int j = 0; j < B; ++j)
                for (int o = 0; o < 2; ++o)
                    y[o][j] += h[k][2 * o + s] * x[s][n + j - k];
#endif
    for (int i = 0; i < B; i++)
        for (int s = 0; s < 2; s++)
            out[2 * i + s] = y[s][i];
    for (auto &z : x)
        std::memmove(z, z + B, n * sizeof(float));
    return true;
}

} // namespace xtc::adaptive
