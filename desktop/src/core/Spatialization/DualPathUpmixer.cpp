#include "../FiniteAudio.h"
#include "DualPathUpmixer.h"

#include <algorithm>
#include <cmath>

namespace xtc::spatial
{
namespace
{
constexpr float PI = 3.14159265358979323846f;
}

bool DualPathUpmixer::prepare (double rate, const SpatialLayout& layout, const float* weights) noexcept
{
    return rate == 48000.0 && setConfig (layout, weights);
}

void DualPathUpmixer::reset () noexcept
{
    history = {};
}

bool DualPathUpmixer::setConfig (const SpatialLayout& layout, const float* weights) noexcept
{
    const auto size = layout.channels.size ();
    if (size > maximumVirtualChannels)
        return false;
    int count = 0;
    float projection[maximumVirtualChannels]{}, forward[maximumVirtualChannels]{};
    float gains[maximumVirtualChannels]{};
    float largest = 0;
    for (size_t i = 0; i < size; ++i)
    {
        const auto& speaker = layout.channels[i];
        if (speaker.isLfe)
            continue;
        const float weight = weights ? weights[i] : 1.f;
        if (!std::isfinite (speaker.azimuthDegrees) || !(std::abs (speaker.elevationDegrees) <= 90) ||
            !std::isfinite (weight) || weight <= 0)
            return false;
        const float az = float (std::remainder (speaker.azimuthDegrees, 360.0)) * PI / 180;
        const float horizontal = cosf (float (speaker.elevationDegrees) * PI / 180);
        projection[i] = sinf (az) * horizontal;
        forward[i] = cosf (az) * horizontal;
        gains[i] = weight;
        ++count;
    }
    if (count < 3 || count > maxSpeakers)
        return false;
    n = count;
    bool used[maximumVirtualChannels]{};
    lfeCount = 0;
    for (int i = 0; i < int (size); ++i)
        if (layout.channels[i].isLfe)
        {
            used[i] = true;
            lfe[lfeCount++] = i;
        }
    // Nearest unused directions to +30, -30 and 0 degrees, then layout order.
    for (int j = 0; j < n; ++j)
    {
        int pick = -1;
        float best = -3;
        for (int i = 0; i < int (size); ++i)
            if (!used[i])
            {
                if (j >= 3)
                {
                    pick = i;
                    break;
                }
                const float score =
                    j == 2 ? forward[i] : .8660254f * forward[i] + (j == 0 ? .5f : -.5f) * projection[i];
                if (score > best)
                {
                    best = score;
                    pick = i;
                }
            }
        used[pick] = true;
        idx[j] = pick;
        if (j >= 2)
            largest = std::max (largest, gains[pick]);
    }
    for (int i = 0; i < N; ++i)
    {
        tw[i] = std::polar (1.f, -2 * PI * i / N);
        win[i] = sinf (PI * (i + .5f) / N);
    }
    prepareFront (projection);
    // VelvetN: globally distinct delays, deterministic signs, unit-power rows.
    unsigned seed = 2517;
    auto rnd = [&] () {
        seed = 1664525 * seed + 1013904223;
        return float (seed >> 8) / 16777216;
    };
    bool usedTap[300]{};
    float mass = 0;
    for (int j = 2; j < n; j++)
    {
        auto& a = row[j];
        int i = idx[j];
        a.gain = (gains[i] / largest) * (layout.channels[i].elevationDegrees > 0 ? .36f : 1.f);
        mass += a.gain * a.gain;
        // Odd horizontal projection gives mirrored speakers opposite phase offsets.
        a.phase = .496f * projection[i];
        int start = 12 + int ((j - 2) * 168.f / (n - 2) + rnd () * 2);
        float power = 0;
        for (int k = 0; k < 5; k++)
        {
            int dt = k ? int (28 + 10 * k + rnd () * 9) : 0;
            int delay = start + dt;
            while (usedTap[delay])
                delay = delay == 275 ? 14 : delay + 1;
            a.tap[k] = delay;
            usedTap[delay] = true;
            a.w[k] = (k && rnd () < .5f ? -1.f : 1.f) * expf (-dt / 50.f);
            power += a.w[k] * a.w[k];
        }
        for (auto& v : a.w)
            v /= sqrtf (power);
    }
    for (int j = 2; j < n; j++)
        row[j].gain /= sqrtf (mass);

    reset ();
    return true;
}

void DualPathUpmixer::fft (Frame& a, bool inv) const noexcept
{
    for (int i = 1, j = 0; i < N; i++)
    {
        int b = N / 2;
        for (; j & b; b >>= 1)
            j ^= b;
        j ^= b;
        if (i < j)
            std::swap (a[i], a[j]);
    }
    for (int m = 1; m < N; m *= 2)
        for (int i = 0; i < N; i += 2 * m)
            for (int j = 0; j < m; j++)
            {
                auto w = tw[j * N / (2 * m)];
                auto t = a[i + j + m] * (inv ? std::conj (w) : w);
                a[i + j + m] = a[i + j] - t;
                a[i + j] += t;
            }
}

// Solve unit power and zero lateral energy moment at half-ERB knots.
void DualPathUpmixer::prepareFront (const float* projection) noexcept
{
    constexpr int B = 96;
    for (auto& taps : fir)
        std::fill_n (taps, W + 1, 0.f);
    const float a = projection[idx[0]], b = projection[idx[1]], c = projection[idx[2]];
    const bool asymmetric = fabsf (a + b) > .06f;
    float knots[B][6]{};
    auto solve = [&] (float pc, float* g) {
        float pl = (fabsf (a - b) < 1e-6f) ? .5f * (1 - pc)
                                           : std::clamp ((-b * (1 - pc) - c * pc) / (a - b), 0.f, 1 - pc);
        g[0] = sqrtf (pl);
        g[1] = sqrtf (1 - pc - pl);
        g[2] = sqrtf (pc);
        g[3] = g[1] / sqrtf (1 - pc);
        g[4] = -g[0] / sqrtf (1 - pc);
        g[5] = 0;
        if (pc > 0 && asymmetric)
        {

            // Separate the stronger front feed from the other two,
            // distributing the difference component with bounded loading.
            if (g[0] >= g[1])
            {
                g[3] = sqrtf (1 - pl);
                g[4] = -g[0] * g[1] / g[3];
                g[5] = -g[0] * g[2] / g[3];
            }
            else
            {
                g[4] = -sqrtf (1 - g[1] * g[1]);
                g[3] = -g[1] * g[0] / g[4];
                g[5] = -g[1] * g[2] / g[4];
            }
            float norm = 1 / sqrtf (g[3] * g[3] + g[4] * g[4] + g[5] * g[5]);
            for (int i = 3; i <= 5; i++)
                g[i] *= norm;
        }
    };
    solve (0, flat);
    for (int k = 0; k < B; k++)
    {
        float f = (powf (10.f, k / 42.8f) - 1) / .00437f;
        float q = f / 3600;
        const float amount = asymmetric ? .22f : .08f;
        solve (amount * (.5f + .5f / (1 + q * q)), knots[k]);
    }
    for (int k = 0; k <= 256; k++)
    {
        float f = 24000.f * k / 256;
        float u = 42.8f * log10f (1 + .00437f * f);
        int i = int (u);
        for (int h = 0; h <= W; ++h)
        {
            const float basis = cosf (PI * k * h / 256) * (k == 0 || k == 256 ? .5f : 1.f) / 256;
            for (int j = 0; j < 6; ++j)
            {
                const float g = knots[i][j] + (u - i) * (knots[i + 1][j] - knots[i][j]);
                fir[j][h] += g * basis;
            }
        }
    }
}

void DualPathUpmixer::front (const float* m, const float* s, float mix, float* fl, float* fr,
                             float* center) noexcept
{
    auto& mid = history.mid;
    auto& side = history.side;
    auto& mPast = history.mPast;
    auto& sPast = history.sPast;
    if (mix == 1.f)
    {
        for (int i = 0; i < H; ++i)
        {
            fl[i] = flat[0] * m[i] + flat[3] * s[i];
            fr[i] = flat[1] * m[i] + flat[4] * s[i];
            center[i] = 0;
        }
        std::copy_n (m + H - W, W, mPast);
        std::copy_n (s + H - W, W, sPast);
        return;
    }
    alignas (64) float midbuf[H + 2 * W], sidebuf[H + 2 * W];
    std::copy_n (mPast, W, midbuf);
    std::copy_n (sPast, W, sidebuf);
    std::copy_n (m, H, midbuf + W);
    std::copy_n (s, H, sidebuf + W);
    std::copy_n (mid, W, midbuf + W + H);
    std::copy_n (side, W, sidebuf + W + H);
    std::copy_n (m + H - W, W, mPast);
    std::copy_n (s + H - W, W, sPast);
    float g[6];
    for (int j = 0; j < 6; j++)
        g[j] = (1 - mix) * fir[j][0] + mix * flat[j];
    for (int i = 0; i < H; i++)
    {
        fl[i] = g[0] * m[i] + g[3] * s[i];
        fr[i] = g[1] * m[i] + g[4] * s[i];
        center[i] = g[2] * m[i] + g[5] * s[i];
    }
    for (int h = 1; h <= W; h++)
    {
        for (int j = 0; j < 6; j++)
            g[j] = (1 - mix) * fir[j][h];
        for (int i = 0; i < H; i++)
        {
            float a = midbuf[i + W - h] + midbuf[i + W + h], b = sidebuf[i + W - h] + sidebuf[i + W + h];
            fl[i] += a * g[0] + b * g[3];
            fr[i] += a * g[1] + b * g[4];
            center[i] += a * g[2] + b * g[5];
        }
    }
}

bool DualPathUpmixer::process (const float* left, const float* right, float* out, int stride) noexcept
{
    if (!n || !left || !right || !out || stride < H || stride > 0x7fffffff / maximumVirtualChannels)
        return false;
    auto& [mid, side, previous, overlap, ring, mPast, sPast, diffuse, midEnergy, sideEnergy, head] = history;
    Frame spectrum, residual;
    alignas (64) float m[128], s[128], u[128], sym[128];
    float me = 0, se = 0, nextEnergy = 0;
    for (int i = 0; i < H; i++)
    {
        float a = finiteSample(left[i]), b = finiteSample(right[i]);
        m[i] = mid[i];
        s[i] = side[i];
        me += m[i] * m[i];
        se += s[i] * s[i];
        mid[i] = (a + b) * .70710678f;
        side[i] = (a - b) * .70710678f;
        nextEnergy += side[i] * side[i];
        spectrum[i] = s[i] * win[i];
        spectrum[i + H] = side[i] * win[i + H];
    }
    fft (spectrum);
    // Spectral participation ratio. Plateau regions freeze the routing.
    float power = 0, sq = 0;
    for (int k = 0; k <= 128; k++)
    {
        float p = std::norm (spectrum[k]);
        power += p;
        sq += p * p;
    }
    float occupancy = power * power / (129 * sq + 1e-24f);
    float goal = std::clamp ((occupancy - .13f) * 5.f, 0.f, 1.f);

    diffuse += .23f * (goal - diffuse);
    if (fabsf (diffuse - goal) < 1e-5f)
        diffuse = goal;
    float d = diffuse;
    midEnergy += .16f * (me - midEnergy);
    sideEnergy += .16f * (se - sideEnergy);
    float ratio = sideEnergy / (midEnergy + 1e-16f);
    // For almost mono tones, prevent block-energy beating. The quadratic
    // invariant x[i]^2 - x[i-h]*x[i+h] is phase independent on a sinusoid.
    if (ratio < .03f && occupancy < .045f)
    {
        auto stationary = [] (const float* v) {
            double acc = 0;
            for (int h : {1, 7, 23})
                for (int i = h; i < H - h; i++)
                    acc += double (v[i]) * v[i] - double (v[i - h]) * v[i + h];
            return std::max (0., acc);
        };
        ratio = float (stationary (s) / (stationary (m) + 1e-22));
    }
    float stereo = std::clamp ((ratio - .0004f) * 180.f, 0.f, 1.f);
    // HPR residual. Broadband plateau is unity; local high-frequency
    // noise survives under a strong narrowband bed.
    float hi = 0, hi2 = 0;
    for (int k = 8; k < 128; k++)
    {
        float e = std::norm (spectrum[k]);
        hi += e;
        hi2 += e * e;
    }
    float wide = std::clamp ((hi * hi / (hi2 + 1e-24f) - 2.8f) * .32f, 0.f, 1.f);
    wide *= std::clamp ((hi / (power + 1e-16f) - .0006f) * 140.f, 0.f, 1.f);

    // A loud upcoming attack must not reclassify the preceding tonal hop.
    if (nextEnergy > 3 * se + 1e-14f)
    {
        goal = 0;
        wide = 0;
    }
    float mask = std::max (goal, wide);
    for (int k = 0; k <= 128; k++)
    {
        float whiten =
            std::min (1.65f, sqrtf ((hi * .012f + 1e-23f) / (std::norm (spectrum[k]) + hi * .002f + 1e-23f)));
        float w = goal + (mask - goal) * std::clamp ((k - 6) * .45f, 0.f, 1.f) * whiten;
        residual[k] = spectrum[k] * w;
        if (k && k < 128)
            residual[256 - k] = std::conj (residual[k]);
    }
    fft (residual, true);
    int start = head;
    for (int i = 0; i < H; i++)
    {
        float noise = overlap[i] + residual[i].real () * win[i] / 256;
        overlap[i] = residual[i + 128].real () * win[i + 128] / 256;
        ring[head] = ring[head + 512] = noise;
        head = (head + 1) & 511;
    }
    // Harmonic HP via double box, zero-phase within fixed common latency.
    // prefix sums of past and current and one incoming hop
    float tmp[384], pre[385]{}, box[322]{};
    for (int i = 0; i < H; i++)
    {
        tmp[i] = previous[i];
        tmp[128 + i] = m[i];
        tmp[256 + i] = mid[i];
        previous[i] = tmp[128 + i];
    }
    for (int i = 0; i < 384; i++)
        pre[i + 1] = pre[i] + tmp[i];
    for (int i = 0; i < 321; i++)
        box[i + 1] = box[i] + pre[i + 64] - pre[i];
    float hp[160];
    for (int i = 0; i < 160; i++)
    {
        int t = i + 112;
        hp[i] = tmp[t] - (box[t + 1] - box[t - 63]) / 4096;
    }
    // The antisymmetric 9-sample difference gives |phase| <= atan(2 * .496).
    float wet = .125f * (1 - d) * stereo, ambient = .44f;
    alignas (64) float center[H];
    float directGain = sqrtf (1 - .5f * (d * d * ambient * ambient + wet * wet));
    if (n == 3 && d == 0)
        directGain = 1;
    float outputPower = 0;
    float *fl = out + idx[0] * stride, *fr = out + idx[1] * stride;
    front (m, s, d, fl, fr, center);
    for (int i = 0; i < H; i++)
    {
        fl[i] *= directGain;
        fr[i] *= directGain;
        outputPower += fl[i] * fl[i] + fr[i] * fr[i];
        u[i] = hp[i + 16];
        sym[i] = hp[i + 16 - 9] - hp[i + 16 + 9];
    }
    for (int j = 2; j < n; j++)
    {
        auto& sp = row[j];
        auto dst = out + idx[j] * stride;
        alignas (64) float z[H]{};
        for (int k = 0; k < 5; k++)
        {
            auto ptr = ring + ((start - sp.tap[k]) & 511);
            for (int i = 0; i < H; i++)
                z[i] += sp.w[k] * ptr[i];
        }
        for (int i = 0; i < H; i++)
        {
            float harm = j == 2 ? 0.f : wet * (u[i] + sp.phase * sym[i]);
            float full = sp.gain * (ambient * z[i] + harm) + (j == 2 ? directGain * center[i] : 0);
            dst[i] = full;
            outputPower += full * full;
        }
    }

    // Avoid gain modulation of steady tones. Only active residual hops
    // use a common power correction relative to the delayed stereo input.
    if (mask > 0 || d > 0)
    {
        float scale = sqrtf ((me + se) / (outputPower + 1e-22f));
        for (int j = 0; j < n; j++)
            for (int i = 0; i < H; i++)
                out[idx[j] * stride + i] *= scale;
    }

    for (int i = 0; i < lfeCount; ++i)
        std::fill_n (out + lfe[i] * stride, H, 0.f);
    return true;
}
} // namespace xtc::spatial
