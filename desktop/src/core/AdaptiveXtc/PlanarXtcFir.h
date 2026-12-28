#pragma once
#include <cmath>
#include <cstring>
#if defined(__AVX2__) && (defined(__FMA__) || defined(_MSC_VER))
#include <immintrin.h>

#endif
namespace xtc::adaptive::detail
{
template <int taps, int maxOutputs>
bool setConfig(const float *fir, int channels, float (&weights)[maxOutputs][2][taps], int &outputs) noexcept
{

    if (!fir || channels < 1 || channels > maxOutputs)
        return false;
    for (int k = 0; k < taps * channels * 2; ++k)
        if (!std::isfinite(fir[k]))
            return false;
    for (int s = 0; s < channels; ++s)
        for (int i = 0; i < 2; ++i)
            for (int k = 0; k < taps; ++k)
                weights[s][i][k] = fir[2 * (channels * k + s) + i];
    outputs = channels;
    return true;
}
template <int taps, int maxOutputs>
bool process(const float *l, const float *r, float *const *out, int frames, float (&history)[2][taps + 128],
             const float (&weights)[maxOutputs][2][taps], int outputs) noexcept
{
    if (!out || !outputs || !l || !r || (frames != 32 && frames != 64 && frames != 128))
        return false;
    for (int s = 0; s < outputs; ++s)
    {
        if (!out[s])
            return false;
        for (int prev = 0; prev < s; ++prev)
            if (out[s] == out[prev])
                return false;
    }
    for (int j = 0; j < frames; ++j)
    {
        history[0][taps + j] = std::isfinite(l[j]) ? l[j] : 0.f;
        history[1][taps + j] = std::isfinite(r[j]) ? r[j] : 0.f;
    }
    for (int s = 0; s < outputs; ++s)
    {
#if defined(__AVX2__) && (defined(__FMA__) || defined(_MSC_VER))
        for (int j = 0; j < frames; j += 32)
        {
            __m256 acc[4]{};
            for (int i = 0; i < 2; ++i)
                for (int k = 0; k < taps; ++k)
                {
                    auto w = _mm256_set1_ps(weights[s][i][k]);
                    for (int q = 0; q < 4; ++q)
                        acc[q] = _mm256_fmadd_ps(w, _mm256_loadu_ps(history[i] + taps + j - k + 8 * q), acc[q]);
                }
            for (int q = 0; q < 4; ++q)
                _mm256_storeu_ps(out[s] + j + 8 * q, acc[q]);
        }
#else
        for (int j = 0; j < frames; ++j)
        {
            float sum = 0;
            for (int i = 0; i < 2; ++i)
                for (int k = 0; k < taps; ++k)
                    sum += weights[s][i][k] * history[i][taps + j - k];
            out[s][j] = sum;
        }
#endif
    }
    for (auto &row : history)
        std::memmove(row, row + frames, taps * sizeof(float));
    return true;
}
} // namespace xtc::adaptive::detail
