#pragma once
#include <algorithm>
#include <cmath>
namespace xtc::spatial
{
class VocalLockUpmixer final
{
  public:
    // 48 kHz stereo to distinct interleaved FL FR C LFE SL SR BL BR TFL TFR TBL TBR.
    struct Config
    {
        double ambience = 1.;
    };
    void setConfig(Config c) noexcept
    {
        if (std::isfinite(c.ambience)) amount = std::clamp(c.ambience, 0., 1.);
    }
    void prepare(Config c) noexcept
    {
        setConfig(c);
        reset();
    }
    void reset() noexcept;
    void process(const float *in, float *out, int n) noexcept;

  private:
    double amount = 1.;
    struct AP
    {
        double line[512]{};
        int pos{};
        double tick(double x, int d, double a) noexcept
        {
            double y = line[pos] - a * x;
            line[pos] = x + a * y;
            if (++pos == d)
                pos = 0;
            return y;
        }
    };
    struct Covariance
    {
        double p = 0, q = 0, z = 0;
        double mask(double l, double r) noexcept
        {
            p += .001 * (l * l - p);
            q += .001 * (r * r - q);
            z += .001 * (l * r - z);
            double u = std::clamp(8 * (std::sqrt(p * q) - std::abs(z)) / (p + q + 1e-14), 0., 1.);
            return u * u * (3 - 2 * u);
        }
    };
    AP ap[8][4]{};
    double sideBand(double v) noexcept;
    double midState[6][2]{};
    double state[2][9][2]{}, low[2]{}, lag[31][2]{}, delay[576][2]{};
    int d = 0, j = 0;
    double slow = 0, full = 0, fast = 0, predict = 0, ref = 0, ramp = 0;
    Covariance air;
};
} // namespace xtc::spatial
