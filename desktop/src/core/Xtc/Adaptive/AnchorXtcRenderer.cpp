#include "AnchorXtcRenderer.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#if defined(__AVX2__) && (defined(_MSC_VER) || defined(__FMA__))
#include <immintrin.h>
#endif

namespace xtc::adaptive
{
namespace
{
using Renderer = AnchorXtcRenderer;

bool valid (Renderer::Axis axis) noexcept
{
    if (! axis.values || axis.count < 2 || axis.values[0] != 0) return false;
    for (std::size_t i = 1; i < axis.count; ++i)
        if (! std::isfinite (axis.values[i]) || axis.values[i] <= axis.values[i-1]) return false;
    return true;
}

struct Interval { std::size_t index; float weight; };

Interval locate (Renderer::Axis axis, float value) noexcept
{
    const auto* upper = std::lower_bound (axis.values + 1, axis.values + axis.count, value);
    return { std::size_t (upper - axis.values - 1), (value - upper[-1]) / (*upper - upper[-1]) };
}

float lerp (float a, float b, float w) noexcept
{
    return a + w * (b - a);
}

float interpolate (const float* q, float u) noexcept
{
    return -q[1]*u*(u-1)*(u-2)/6 + q[0]*(u+1)*(u-1)*(u-2)/2
           -q[-1]*(u+1)*u*(u-2)/2 + q[-2]*(u+1)*u*(u-1)/6;
}

// Each SIMD lane is a consecutive output sample. The caller guarantees
// 31 samples of readable padding beyond the strip (minimum delay is 48).
void convolve (const float (&z)[2][Renderer::taps], const float* left,
               const float* right, float* result, int count) noexcept
{
#if defined(__AVX2__) && (defined(_MSC_VER) || defined(__FMA__))
    for (int i = 0; i < count; i += 32)
    {
        __m256 a = _mm256_setzero_ps(), b = a, c = a, d = a;
        for (int ch = 0; ch < 2; ++ch)
        {
            const float* x = (ch ? right : left) + i;
            for (int k = 0; k < Renderer::taps; ++k)
            {
                const auto h = _mm256_set1_ps (z[ch][k]);
                a = _mm256_fmadd_ps (h, _mm256_loadu_ps (x-k), a);
                b = _mm256_fmadd_ps (h, _mm256_loadu_ps (x-k+8), b);
                c = _mm256_fmadd_ps (h, _mm256_loadu_ps (x-k+16), c);
                d = _mm256_fmadd_ps (h, _mm256_loadu_ps (x-k+24), d);
            }
        }
        _mm256_storeu_ps (result+i, a);
        _mm256_storeu_ps (result+i+8, b);
        _mm256_storeu_ps (result+i+16, c);
        _mm256_storeu_ps (result+i+24, d);
    }
#else
    for (int i = 0; i < count; ++i)
    {
        float sum = 0;
        for (int k = 0; k < Renderer::taps; ++k)
            sum += z[0][k]*left[i-k] + z[1][k]*right[i-k];
        result[i] = sum;
    }
#endif
}
}

bool AnchorXtcRenderer::prepare (const Bank& next, double rate) noexcept
{
    length = 0;
    if (! (rate >= 8000 && rate <= 192000) || ! next.filters || ! next.rotationDeg.count
        || next.positionMm.count > next.filterCount / next.rotationDeg.count
        || ! valid (next.positionMm) || ! valid (next.rotationDeg)) return false;
    stride = next.positionMm.count * next.rotationDeg.count;
    if (next.filterCount % stride != 0) return false;
    for (std::size_t i = 0; i < next.filterCount; ++i)
        for (const auto& speaker : next.filters[i].z)
            for (const auto& channel : speaker)
                for (float tap : channel)
                    if (! std::isfinite (tap)) return false;
    bank = next;
    length = int (rate * 0.008 + 0.5);
    for (int i = 0; i < length; ++i)
        fade[i] = float (0.5 - 0.5 * std::cos (3.141592653589793 * i / (length-1)));
    reset();
    return true;
}

void AnchorXtcRenderer::reset() noexcept
{
    std::memset (history, 0, sizeof history);
    std::memset (filters, 0, sizeof filters);
    phase = length;
    active = 0;
    current = {};
    current.enabled = false;
    target = pending = current;
}

bool AnchorXtcRenderer::setConfig (const Config& next) noexcept
{
    if (! length) return false;
    bool ok = next.cell < bank.filterCount / stride
              && std::isfinite (next.sigma_pos_mm) && next.sigma_pos_mm >= 0
              && std::isfinite (next.sigma_rot_deg) && next.sigma_rot_deg >= 0;
    for (float d : next.delaySamples) ok = ok && d >= 48 && d <= 144;
    pending = next;
    if (! ok || ! next.enabled || next.sigma_pos_mm >= bank.positionMm.values[bank.positionMm.count-1]
        || next.sigma_rot_deg >= bank.rotationDeg.values[bank.rotationDeg.count-1])
    {
        pending.enabled = false;
        if (target.enabled) transition (pending);
    }
    return ok;
}

void AnchorXtcRenderer::transition (const Config& next) noexcept
{
    auto& from = filters[active];
    auto& to = filters[1-active];
    if (phase < length)
    {
        // Emergency Off during motion. Both FIRs share the same delay, so
        // collapsing the last audible blend preserves the convolution state.
        const int last = std::max (0, phase-1);
        for (int j = 0; j < 3; ++j)
        {
            current.delaySamples[j] = lerp (current.delaySamples[j], target.delaySamples[j],
                                            float (last) / (length-1));
            for (int c = 0; c < 2; ++c)
                for (int k = 0; k < taps; ++k)
                    from.z[j][c][k] = lerp (from.z[j][c][k], to.z[j][c][k], fade[last]);
        }
        current.enabled = true;
    }
    phase = 0;
    target = next;
    if (! next.enabled)
    {
        target.delaySamples = current.delaySamples;
        std::memset (&to, 0, sizeof to);
        return;
    }
    if (! current.enabled) current.delaySamples = next.delaySamples;
    const auto p = locate (bank.positionMm, next.sigma_pos_mm);
    const auto r = locate (bank.rotationDeg, next.sigma_rot_deg);
    const auto* low = bank.filters + next.cell * stride + p.index * bank.rotationDeg.count + r.index;
    const auto* high = low + bank.rotationDeg.count;
    for (int j = 0; j < 3; ++j)
        for (int c = 0; c < 2; ++c)
            for (int k = 0; k < taps; ++k)
            {
                const float a = lerp (low[0].z[j][c][k], low[1].z[j][c][k], r.weight);
                const float b = lerp (high[0].z[j][c][k], high[1].z[j][c][k], r.weight);
                to.z[j][c][k] = lerp (a, b, p.weight);
            }
}

bool AnchorXtcRenderer::process (const float* const* input, float* const* output, int samples) noexcept
{
    if (! length || samples < 0 || ! input || ! output || ! input[0] || ! input[1]
        || ! output[0] || ! output[1] || ! output[2]) return false;
    for (int offset = 0; offset < samples;)
    {
        if (phase == length && pending.enabled
            && (! current.enabled || current.cell != pending.cell
                || current.sigma_pos_mm != pending.sigma_pos_mm
                || current.sigma_rot_deg != pending.sigma_rot_deg
                || current.delaySamples != pending.delaySamples))
            transition (pending);
        int count = std::min (block, samples-offset);
        if (phase < length) count = std::min (count, length-phase);
        render (input, output, offset, count);
        offset += count;
        if (phase < length)
        {
            phase += count;
            if (phase == length)
            {
                active = 1-active;
                current = target;
            }
        }
    }
    return true;
}

void AnchorXtcRenderer::render (const float* const* input, float* const* output,
                                int offset, int count) noexcept
{
    const int base = historySize-count;
    for (int c = 0; c < 2; ++c)
    {
        std::memmove (history[c], history[c]+count, base*sizeof (float));
        for (int i = 0; i < count; ++i)
        {
            const float sample = input[c][offset+i];
            history[c][base+i] = std::isfinite (sample) ? sample : 0.f;
        }
    }
    const bool moving = phase < length;
    for (int j = 0; j < 3; ++j)
    {
        float* out = output[j]+offset;
        if (j == 1) std::fill_n (out, count, 0.f);
        else std::copy_n (history[j/2]+base-dryDelay, count, out);
        if (! current.enabled && ! target.enabled) continue;

        const auto delay = [&] (int i)
        {
            return moving ? lerp (current.delaySamples[j], target.delaySamples[j],
                                  float (phase+i)/(length-1)) : current.delaySamples[j];
        };
        const int hi = int (std::max (delay (0), delay (count-1))) + 2;
        const int lo = int (std::min (delay (0), delay (count-1))) - 1;
        float strip[2][256]; // round up (128 + 144 - 48 + 3) to SIMD width
        for (int m = 0; m <= int (moving); ++m)
            convolve (filters[active ^ m].z[j], history[0]+base-hi, history[1]+base-hi,
                      strip[m], count+hi-lo);
        for (int i = 0; i < count; ++i)
        {
            const float d = delay (i);
            const int index = i+hi-int (d);
            const float a = interpolate (strip[0]+index, d-int (d));
            if (! moving) out[i] += a;
            else
            {
                const float b = interpolate (strip[1]+index, d-int (d));
                out[i] += phase+i == length-1 ? b : lerp (a, b, fade[phase+i]);
            }
        }
    }
}
}
