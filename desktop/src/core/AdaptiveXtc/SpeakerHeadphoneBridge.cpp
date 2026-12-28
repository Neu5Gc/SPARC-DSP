#include "SpeakerHeadphoneBridge.h"
#include <algorithm>
#include <cmath>
#include <cstring>
namespace xtc::adaptive
{

bool SpeakerHeadphoneBridge::prepare(int rate, const Coefficients &coefficients) noexcept
{
    if (rate != 48000)
        return false;
    for (double v : coefficients)
        if (!std::isfinite(v))
            return false;
    for (int i = 0; i < 18; i += 3)
        if (std::abs(coefficients[i + 2]) >= 1 || std::abs(coefficients[i + 1]) >= std::abs(coefficients[i]))
            return false;
    auto p = coefficients;
    for (int i = 0; i <= 384; i++)
        fade[i] = .5 - .5 * std::cos(i * 3.141592653589793 / 384);
    for (auto &ear : eq)
        for (auto &section : ear)
            for (double &c : section)
                c = *p++;
    reset();
    return true;
}
void SpeakerHeadphoneBridge::reset() noexcept
{
    for (auto &ear : state)
        for (double &s : ear)
            s = 0;
    for (auto &path : k)
        for (auto &f : path)
            f = K{};
    for (auto &path : ring)
        std::fill_n(path, 19200, 0.);
    pos = phase = 0;
    ready = hp = false;
    sum[0] = sum[1] = 0;
    target = gain = 1;
}

void SpeakerHeadphoneBridge::process(const float (*x)[4], float (*out)[2], int n) noexcept
{
    if (!x || !out)
        return;
    for (int i = 0; i < n; i++)
    {
        double speaker[2], h[2], energy[2]{};
        for (int j = 0; j < 2; j++)
        {
            speaker[j] = std::isfinite(x[i][j]) ? x[i][j] : 0.f;
            double u = std::isfinite(x[i][2 + j]) ? x[i][2 + j] : 0.f;
            for (int t = 0; t < 3; t++)
            {
                auto c = eq[j][t];
                double y = c[0] * u + state[j][t];
                state[j][t] = c[1] * u - c[2] * y;
                u = y;
            }
            h[j] = u;
            energy[0] += k[0][j].energy(speaker[j]);
            energy[1] += k[1][j].energy(u);
        }
        for (int j = 0; j < 2; j++)
        {
            sum[j] += energy[j] - ring[j][pos];
            ring[j][pos] = energy[j];
        }
        if (++pos == 19200)
        {
            pos = 0;
            ready = true;
        }
        if (ready && pos % 480 == 0 && std::min(sum[0], sum[1]) > .0023)
            target = std::clamp(std::sqrt(sum[0] / sum[1]), .5, 2.);
        gain += (target - gain) / 2400;
        phase = hp ? std::min(384, phase + 1) : std::max(0, phase - 1);
        for (int j = 0; j < 2; j++)
            out[i][j] = float((1 - fade[phase]) * speaker[j] + fade[phase] * gain * h[j]);
    }
}

} // namespace xtc::adaptive
