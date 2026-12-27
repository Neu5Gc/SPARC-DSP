#include "../FiniteAudio.h"
#include "VocalLockUpmixer.h"
#include <algorithm>
#include <cmath>
namespace xtc::spatial
{
static constexpr double sos[9][6] = {
    {0.019697446286629408, -0.039394892573258816, 0.019697446286629408, 1.0, -0.971483168561024, 0.2370587343271599},
    {1.0, -2.0, 1.0, 1.0, -0.9828754738835016, 0.25156536836814636},
    {1.0, -2.0, 1.0, 1.0, -1.00611380293871, 0.2811563884282211},
    {1.0, -2.0, 1.0, 1.0, -1.0421341889441054, 0.32702371229324684},
    {1.0, -2.0, 1.0, 1.0, -1.0924130738036149, 0.3910473986323672},
    {1.0, -2.0, 1.0, 1.0, -1.1590558085643148, 0.47590834093493434},
    {1.0, -2.0, 1.0, 1.0, -1.2449140427941376, 0.5852377477688498},
    {1.0, -2.0, 1.0, 1.0, -1.3537224412351818, 0.7237912338359513},
    {1.0, -2.0, 1.0, 1.0, -1.4902249124811808, 0.897609555940518}};
static constexpr double tenor[6][6] = {{9.347494921389178e-11, 1.8694989842778355e-10, 9.347494921389178e-11, 1.0,
                                        -1.9506756741837523, 0.9529355771093927},
                                       {1.0, 2.0, 1.0, 1.0, -1.955499308388008, 0.9590862173437162},
                                       {1.0, 2.0, 1.0, 1.0, -1.9641331804988316, 0.9653500412282487},
                                       {1.0, -2.0, 1.0, 1.0, -1.9800950271917828, 0.9808700154140404},
                                       {1.0, -2.0, 1.0, 1.0, -1.9793923153710802, 0.9838726403814512},
                                       {1.0, -2.0, 1.0, 1.0, -1.9932906959037442, 0.9939230229568239}};
double VocalLockUpmixer::sideBand(double v) noexcept
{
    for (int t = 0; t < 6; ++t)
    {
        const auto b = tenor[t];
        auto z = midState[t];
        double y = b[0] * v + z[0];
        z[0] = b[1] * v - b[4] * y + z[1];
        z[1] = b[2] * v - b[5] * y;
        v = y;
    }
    return v;
}
void VocalLockUpmixer::reset() noexcept
{
    double saved = amount;
    *this = VocalLockUpmixer{};
    amount = saved;
}
void VocalLockUpmixer::process(const float *in, float *out, int n) noexcept
{

    const auto smooth = [](double &s, double x, double k) { return s += k * (x - s); };
    for (int i = 0; i < n; ++i, in += 2, out += 12)
    {
        const float sample[]{finiteSample(in[0]), finiteSample(in[1])};
        double h[2], power = 0, total = 0, dot = 0;
        for (int c = 0; c < 2; ++c)
        {
            double v = sample[c];
            total += v * v;
            smooth(low[c], v, .036);
            for (int t = 0; t < 9; ++t)
            {
                const auto b = sos[t];
                auto s = state[c][t];
                double y = b[0] * v + s[0];
                s[0] = b[1] * v - b[4] * y + s[1];
                s[1] = b[2] * v - b[5] * y;
                v = y;
            }
            h[c] = v;
            power += v * v;
            dot += lag[j][c] * v;
            lag[j][c] = v;
        }
        if (++j == 31)
            j = 0;
        smooth(slow, power, .00042);
        smooth(full, total, .00042);
        double g = air.mask(h[0], h[1]) * std::min(1., std::sqrt(.25 * full / (slow + 1e-14))) *
                   std::min(1., 500 * slow / (full + 1e-14));
        double a = std::min(1., 1.8 * slow / (smooth(fast, power, .03) + 1e-14));
        a *= a;
        {
            double rho = std::abs(smooth(predict, dot, .001)) / (smooth(ref, power, .001) + 1e-14);
            g *= std::clamp(2 - 3 * rho, 0., 1.);
        }
        double base = g * smooth(ramp, std::min(1., 4 * a), .004);
        double side = .025 * (low[0] - low[1]) * base;
        double fill = .49 * sideBand(.5 * (double(sample[0]) - sample[1])) * g;
        double center = .15 * (low[0] + low[1]) * g;
        out[2] = float(center);
        out[3] = 0;
        for (int c = 0; c < 2; ++c)
        {
            double v[4], mean = 0;
            for (int b = 0; b < 4; ++b)
            {
                int k = 2 * b + c;
                double u = delay[d][c];
                for (int t = 0; t < 4; ++t)
                    u = ap[k][t].tick(u, 59 + (97 * k + 137 * t + 23 * k * t) % 431, t % 2 ? -.56 : .47);
                v[b] = u * (b % 2 ? -1 : 1) * .57;
                mean += v[b] * .25;
            }
            delay[d][c] = h[c] * g * a + (c ? -fill : fill);
            double bias = amount * (c ? -side : side);
            for (int b = 0; b < 4; ++b)
                out[4 + c + 2 * b] = float(amount * (v[b] - mean) * 1.1547005383792515 + bias);
            out[c] = float(sample[c] - center * .7071067811865475 - 2 * bias);
        }
        if (++d == 576)
            d = 0;
    }
}
} // namespace xtc::spatial
