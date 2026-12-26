#include "BlindBrirQualityVerifier.h"
#include <algorithm>
#include <cmath>
#include <cstring>
namespace xtc::diagnostics
{
namespace
{
struct Stats
{
    double peak = 0, total = 0, tail = 0, sum = 0, prev = 0, hf = 0;
    bool constant = true;
    int ties = 0, first = -1, onset = 0;
};
int classify(const double *x, int n, int fs, int side, bool checkPadding) noexcept
{
    if (!x || n < 128 || n > 960000 || (fs != 44100 && fs != 48000) || side < -1 || side > 1)
        return -2;
    Stats s[2];
    const int m = n / 8;
    for (int i = 0; i < n; ++i)
        for (int c = 0; c < 2; ++c)
        {
            auto &a = s[c];
            const double v = x[2 * i + c], p = std::abs(v);
            if (!(p <= 100))
                return -2;
            if (v != x[c])
                a.constant = false;
            if (p > 0 && a.first < 0)
                a.first = i;
            if (p > a.peak)
            {
                a.peak = p;
                a.ties = 1;
            }
            else if (p == a.peak)
                ++a.ties;
            a.total += v * v;
            if (i >= n - m)
            {
                a.tail += v * v;
                a.sum += v;
            }
            if (i >= n - 2 * m && i < n - m)
                a.prev += v * v;
            if (i > n - m)
            {
                const double d = v - x[2 * i + c - 2];
                a.hf += d * d;
            }
        }
    if (std::min(s[0].peak, s[1].peak) < 1e-10)
        return 8;
    // Flag digital padding only when it ends in a live quiet floor.
    // A genuine gated recording can also exhibit this signature.
    for (int c = 0; c < 2; ++c)
    {
        const int t = s[c].first;
        if (checkPadding && t >= .00025 * fs && t + 8 <= n)
        {
            bool quiet = true;
            for (int i = t; i < t + 8; ++i)
            {
                const double p = std::abs(x[2 * i + c]);
                quiet = quiet && p > 0 && p < .07 * s[c].peak;
            }
            if (quiet)
                return 7;
        }
    }
    for (auto &a : s)
        if (a.constant)
            return 8;
    for (auto &a : s)
        if (a.ties >= 2)
            return 3;
    for (int c = 0; c < 2; ++c)
    {
        double sum = 0;
        for (int i = 0; i < n; ++i)
        {
            double v = x[2 * i + c];
            sum += v * v;
            if (sum > .012 * s[c].total)
            {
                s[c].onset = i;
                break;
            }
        }
    }
    const int dt = std::abs(s[0].onset - s[1].onset);
    if (n < 1024 && dt > .0009 * fs && std::min(s[0].onset, s[1].onset) >= 10)
        return 7;
    bool noisy = false;
    double floorMax = 0;
    for (auto &a : s)
    {
        const double mean = a.sum / m;
        if (std::abs(mean) > std::max(.005, .8 * std::sqrt(std::max(0., a.tail / m - mean * mean))))
            return 8;
        floorMax = std::max(floorMax, a.tail / a.total);
        if (a.tail / a.total > .00065 && (a.prev < 1.7 * a.tail || a.hf > .85 * a.tail))
            noisy = true;
    }
    if (dt > .0011 * fs && noisy && n >= 1024 && floorMax > .001)
        return 4;
    if (dt > .0011 * fs && (!noisy || n < 1024))
    {
        const int early = s[0].onset < s[1].onset ? 0 : 1;
        const int t = s[1 - early].onset;
        double energy = 0;
        for (int i = t - 42; i < std::min(n, t + 55); ++i)
        {
            double v = x[2 * i + early];
            energy += v * v;
        }
        if (energy < .06 * s[early].total)
            return 7;
    }
    for (int c = 0; c < 2; ++c)
    {
        const int t = s[n < 1024 ? c : 1 - c].onset;
        for (int region = 0; region < 2; ++region)
        {
            int end = region ? n - 1 : t - 46;
            double power = 0, fourth = 0;
            for (int i = region ? t + (n < 1024 ? 72 : 90) : 0; i < end; ++i)
            {
                double d = x[2 * i + c + 2] - x[2 * i + c], q = d * d;
                power += q;
                fourth += q * q;
            }
            if (power > .05 * s[c].total && fourth > .042 * power * power)
                return 5;
        }
    }
    if (noisy)
        return 4;
    if (dt > .0011 * fs)
        return 7;
    double window[40];
    for (int i = 0; i < 40; ++i)
        window[i] = (i % 2 ? -.5 : .5) * (1 - std::cos(6.283185307179586 * i / 39));
    for (int c = 0; c < 2; ++c)
    {
        if (s[c].peak * s[c].peak >= .95 * s[c].total)
            continue;
        const double limit = (n < 1024 ? .09 : .16) * std::sqrt(s[c].total);
        for (int i = 7; i < n + 39; i += 8)
        {
            double v = 0;
            for (int j = std::max(0, i - n + 1); j <= std::min(39, i); ++j)
                v += x[2 * (i - j) + c] * window[j];
            if (std::abs(v) > limit)
                return 5;
        }
    }
    const int start = std::max(0, std::min(s[0].onset, s[1].onset) - 20);
    const int count = std::min(n - start, int(.003 * fs));
    double low[2][160] = {}, bass[2] = {};
    for (int c = 0; c < 2; ++c)
    {
        for (int i = 0; i < count; ++i)
            for (int j = 0; j < 16; ++j)
                low[c][i + j] += x[2 * (start + i) + c];
        for (double v : low[c])
            bass[c] += v * v;
    }
    const double r = std::sqrt(bass[0]) / std::max(1e-30, std::sqrt(bass[1]));
    const double tilt = s[0].total / s[1].total / std::max(1e-30, r * r);
    if (r > 3.6 || r < 1. / 3.6 || (r > 2 && tilt < .28) || (r < .5 && tilt > 3.57))
        return 6;
    int lag = 0;
    double best = 0;
    for (int d = -40; d <= 40; ++d)
    {
        double dot = 0;
        for (int i = std::max(0, -d); i < count + 15 - std::max(0, d); ++i)
            dot += low[0][i] * low[1][i + d];
        if (std::abs(dot) > std::abs(best))
        {
            best = dot;
            lag = d;
        }
    }
    if (best < 0)
        return 2;
    return side * lag < -1 ? 1 : 0;
}
} // namespace

BlindBrirQualityVerifier::Result BlindBrirQualityVerifier::verify(const double *x, int n, int fs, int side,
                                                                  double *out, bool checkPadding) noexcept
{
    const auto issue = static_cast<Issue>(classify(x, n, fs, side, checkPadding));
    if (!out || out == x || (issue != Swap && issue != Inverted))
        return {issue, 0};
    for (int i = 0; i < n; ++i)
    {
        out[2 * i] = x[2 * i + (issue == Swap)];
        out[2 * i + 1] = issue == Swap ? x[2 * i] : -x[2 * i + 1];
    }
    return {issue, n};
}
} // namespace xtc::diagnostics
