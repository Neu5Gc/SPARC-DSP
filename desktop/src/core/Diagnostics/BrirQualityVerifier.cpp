#include "BrirQualityVerifier.h"
#include <algorithm>
#include <cmath>
#include <cstring>
namespace xtc::diagnostics
{
namespace
{
using Issue = BrirQualityVerifier::Issue;
struct Stats
{
    double mean = 0, lo = 0, hi = 0, ss = 0, peak = 0;
    int nl = 0, nh = 0, index = 0, rail = 0;
};
static bool measure(const double *p, int n, Stats *s) noexcept
{
    for (int c = 0; c < 2; c++)
    {
        auto &t = s[c];
        t.lo = t.hi = p[c];
        for (int i = 0; i < n; i++)
        {
            double v = p[2 * i + c];
            if (!std::isfinite(v) || std::abs(v) > 1e12)
                return false;
            t.mean += v;
            if (v < t.lo)
            {
                t.lo = v;
                t.nl = 0;
            }
            if (v > t.hi)
            {
                t.hi = v;
                t.nh = 0;
            }
            t.nl += v == t.lo;
            t.nh += v == t.hi;
            t.rail += std::abs(v) >= .99999;
        }
        t.mean /= n;
        for (int i = 0; i < n; i++)
        {
            double v = std::abs(p[2 * i + c] - t.mean);
            t.ss += v * v;
            if (v > t.peak)
            {
                t.peak = v;
                t.index = i;
            }
        }
    }
    return true;
}
static Issue check(const double *x, int n, const double *r, int m, double *out, int &written) noexcept
{
    Stats a[2], b[2];
    if (!x || n < 64 || n > 100000000 || !measure(x, n, a))
        return Issue::Invalid;
    for (auto &t : a)
        if (t.hi - t.lo < 1e-7)
            return Issue::DC;
    if (!r)
    {
        for (auto &t : a)
            if (t.rail >= 2)
                return Issue::Clip;
        for (auto &t : a)
            if (std::abs(t.mean) > .08 * std::max(-t.lo, t.hi))
                return Issue::DC;
        return Issue::Unknown;
    }
    if (m < 64 || m > 100000000 || !measure(r, m, b))
        return Issue::Invalid;
    for (auto &t : b)
        if (t.hi - t.lo < 1e-7)
            return Issue::Invalid;
    if (n != m)
    {
        if (n > m && out)
        {
            int k = 2 * (n - m);
            for (int i = 0; i < k; i++)
                if (std::abs(x[i]) > 1e-7)
                    return Issue::Delay;
            if (check(x + k, m, r, m, nullptr, written) == Issue::Clean)
            {
                std::copy_n(x + k, 2 * m, out);
                written = m;
            }
        }
        return Issue::Delay;
    }
    double corr[2]{}, cross[2]{}, g[2]{};
    for (int c = 0; c < 2; c++)
    {
        for (int i = 0; i < n; i++)
        {
            double v = r[2 * i + c] - b[c].mean;
            corr[c] += (x[2 * i + c] - a[c].mean) * v;
            cross[c] += (x[2 * i + 1 - c] - a[1 - c].mean) * v;
        }
        corr[c] /= std::sqrt(a[c].ss * b[c].ss);
        cross[c] /= std::sqrt(a[1 - c].ss * b[c].ss);
        g[c] = std::sqrt(a[c].ss / b[c].ss);
    }
    double low = std::min(corr[0], corr[1]);
    bool swap = std::min(cross[0], cross[1]) > .995 && cross[0] + cross[1] > corr[0] + corr[1] + .08;
    if (swap || (low < -.995 && std::max(corr[0], corr[1]) > .995))
    {
        if (out)
        {
            for (int i = 0; i < 2 * n; i++)
                out[i] = swap ? x[i ^ 1] : (corr[i % 2] < 0 ? -x[i] : x[i]);
            if (check(out, n, r, m, nullptr, written) == Issue::Clean)
                written = n;
        }
        return swap ? Issue::Swap : Issue::Inverted;
    }
    for (int c = 0; c < 2; c++)
        if ((std::max(a[c].nh, a[c].nl) >= 2 || a[c].hi == -a[c].lo) && corr[c] < .9999999)
            return Issue::Clip;
    // Common trigger jitter, including lost edge samples. No actual trimming.
    if (low < .999 && std::min(g[0], g[1]) > .9 * std::max(g[0], g[1]))
    {
        for (int d : {-2, -1, 1, 2})
        {
            bool match = true;
            for (int c = 0; c < 2 && match; c++)
            {
                double e = 0;
                for (int i = 0; i < n; i++)
                {
                    int j = i - d;
                    double v = x[2 * i + c] - (j >= 0 && j < n ? r[2 * j + c] * g[c] : 0.);
                    e += v * v;
                    if (e >= .025 * .025 * a[c].ss)
                    {
                        match = false;
                        break;
                    }
                }
            }
            if (match)
                return Issue::Clean;
        }
    }
    if (low < .8)
        for (int c = 0; c < 2; c++)
        {
            int d = a[c].index - b[c].index;
            if (std::abs(d) < 8 || n - std::abs(d) < 32)
                continue;
            double xx = 0, rr = 0, xr = 0;
            for (int i = std::max(0, d); i < n + std::min(0, d); i++)
            {
                double u = x[2 * i + c] - a[c].mean, v = r[2 * (i - d) + c] - b[c].mean;
                xx += u * u;
                rr += v * v;
                xr += u * v;
            }
            if (xr > .95 * std::sqrt(xx * rr))
                return Issue::Delay;
        }
    // Single attenuated direct-path peak, intact remainder and opposite ear.
    for (int c = 0; c < 2; c++)
    {
        int j = 0;
        for (int i = 1; i < n; i++)
            if (std::abs(r[2 * i + c]) > std::abs(r[2 * j + c]))
                j = i;
        double v = x[2 * j + c], ratio = v / r[2 * j + c], other = g[1 - c];
        if (std::abs(v) == std::max(-a[c].lo, a[c].hi) && ratio > 0 && ratio < .90 * other)
        {
            double e = 0;
            for (int i = 0; i < n; i++)
                if (i != j)
                {
                    double d = x[2 * i + c] - r[2 * i + c] * other;
                    e += d * d;
                }
            if (e < .03 * .03 * b[c].ss * other * other)
                return Issue::Clip;
        }
    }
    if (std::min(g[0], g[1]) < .48 * std::max(g[0], g[1]) && low > .65)
        return Issue::Fit;
    if (low < .999)
    {
        int c = corr[0] <= corr[1] ? 0 : 1;
        double total = 0, peak = 0, block = 0;
        for (int i = 0; i < n; i++)
        {
            double v = x[2 * i + c] - a[c].mean - (r[2 * i + c] - b[c].mean) * g[c] * corr[c];
            block += v * v;
            if (i % 16 == 15 || i == n - 1)
            {
                total += block;
                peak = std::max(peak, block);
                block = 0;
            }
        }
        return peak > .3 * total ? Issue::Burst : Issue::Noise;
    }
    double dc[2] = {a[0].mean - b[0].mean * g[0], a[1].mean - b[1].mean * g[1]};
    if (std::abs(dc[0]) > .003 * a[0].peak || std::abs(dc[1]) > .003 * a[1].peak)
    {
        if (out)
        {
            for (int i = 0; i < 2 * n; i++)
                out[i] = x[i] - dc[i % 2];
            written = n;
        }
        return Issue::DC;
    }
    return Issue::Clean;
}
} // namespace
BrirQualityVerifier::Result BrirQualityVerifier::verify(const double *x, int n, const double *r, int m,
                                                        double *out) noexcept
{
    int written = 0;
    const auto issue = out && (out == x || out == r) ? Invalid : check(x, n, r, m, out, written);
    static constexpr const char *messages[] = {"측정 파일의 길이와 값을 확인해 주세요.",
                                               "비교할 정상 측정 파일을 선택해 주세요.",
                                               "측정에 이상이 없습니다.",
                                               "좌우 연결을 확인해 주세요.",
                                               "한쪽 극성이 반대입니다. 케이블을 확인해 주세요.",
                                               "녹음 음량을 낮추고 다시 측정해 주세요.",
                                               "주변을 조용하게 한 뒤 다시 측정해 주세요.",
                                               "순간 소음이 들어갔습니다. 다시 측정해 주세요.",
                                               "양쪽 마이크의 위치와 밀착 상태를 확인해 주세요.",
                                               "녹음 시작 시점과 길이를 확인해 주세요.",
                                               "무음 또는 직류 성분이 감지됐습니다. 입력을 확인해 주세요."};
    return {issue, written, written ? "자동 보정했습니다. 보정된 소리를 확인해 주세요." : messages[issue + 2]};
}
} // namespace xtc::diagnostics
