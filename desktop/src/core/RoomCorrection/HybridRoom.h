#pragma once
#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdint>
#include <array>
namespace xtc::room::hybrid
{
using C = std::complex<double>;
constexpr double tau = 6.283185307179586, fs = 48000;
struct SOS
{
    double b = 1, c = 0, d = 0, e = 0, f = 0, u = 0, v = 0;
    double tick(double x) noexcept
    {
        double y = b * x + u;
        u = c * x - e * y + v;
        v = d * x - f * y;
        return y;
    }
    C h(C z) const
    {
        return (b + z * (c + d * z)) / (1. + z * (e + f * z));
    }
};
inline SOS cross(int hz, bool lp)
{
    double k = tan(tau * hz / (2 * fs)), a = 1 / (1 + sqrt(2.) * k + k * k), b = lp ? k * k * a : a;
    return {b, lp ? 2 * b : -2 * b, b, 2 * (k * k - 1) * a, (1 - sqrt(2.) * k + k * k) * a};
}
using Eq = std::array<SOS, 6>;
struct Plan
{
    int hz = 80, delay = 0;
    double split = .5, sign = 1, support[2][2]{};
    Eq eq[2]{};
};
struct Engine
{
    Plan p;
    SOS hp[2][2], lp[2][2];
    double ring[2][512]{};
    int head = 0;
    bool setConfig(const Plan &q) noexcept
    {
        if (q.hz < 60 || q.hz > 120 || q.delay < 0 || q.delay > 192 || !(q.split >= 0 && q.split <= 1) ||
            fabs(q.sign) != 1)
            return false;
        for (auto &row : q.support)
            for (double w : row)
                if (!(fabs(w) <= 1))
                    return false;
        for (auto &row : q.eq)
            for (auto &s : row)
            {
                if (!(fabs(s.b) <= 4 && fabs(s.c) <= 4 && fabs(s.d) <= 4 && fabs(s.f) < 1 && fabs(s.e) < 1 + s.f &&
                      s.u == 0 && s.v == 0))
                    return false;
            }
        prepare(q);
        return true;
    }

  private:
    void prepare(const Plan &q) noexcept
    {
        *this = {};
        p = q;
        for (auto &row : hp)
            for (auto &s : row)
                s = cross(q.hz, false);
        for (auto &row : lp)
            for (auto &s : row)
                s = cross(q.hz, true);
    }

  public:
    void reset() noexcept
    {
        auto q = p;
        for (auto &row : q.eq)
            for (auto &s : row)
                s.u = s.v = 0;
        prepare(q);
    }
    void process(const float *in, float *out, int frames) noexcept
    {
        for (int n = 0; n < frames; ++n, in += 2, out += 4)
        {
            double a = 0, b = 0;
            for (int i = 0; i < 2; ++i)
            {
                double x = std::isfinite(in[i]) ? in[i] : 0, y = x;
                for (auto &s : hp[i])
                    y = s.tick(y);
                for (auto &s : p.eq[i])
                    y = s.tick(y);
                out[i] = float(std::clamp(y, -3.e38, 3.e38));
                for (auto &s : lp[i])
                    x = s.tick(x);
                ring[i][head] = x;
                a += (1 - p.split) * x;
                int r = (head + 512 - p.delay) & 511;
                b +=
                    (p.split * p.sign + p.support[i][0]) * ring[i][r] + p.support[i][1] * ring[i][(r + 320) & 511];
            }
            out[2] = float(std::clamp(a, -3.e38, 3.e38));
            out[3] = float(std::clamp(b, -3.e38, 3.e38));
            head = (head + 1) & 511;
        }
    }
};
} // namespace xtc::room::hybrid
