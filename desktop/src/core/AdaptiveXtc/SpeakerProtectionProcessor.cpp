#include "SpeakerProtectionProcessor.h"
#include <algorithm>
#include <cmath>
namespace xtc::adaptive
{
using std::max;
using std::min;
void SpeakerProtectionProcessor::setConfig(Config next) noexcept
{
    c = next;
}
void SpeakerProtectionProcessor::reset() noexcept
{
    auto saved = c;
    *this = SpeakerProtectionProcessor{};
    c = saved;
}
void SpeakerProtectionProcessor::prepare(Config next) noexcept
{
    setConfig(next);
    reset();
}
void SpeakerProtectionProcessor::process(const float *in, float *out, int n) noexcept
{
    if (!in || !out) return;
    for (int i = 0; i < n; i++, in += 2, out += 2)
    {
        // Sanitize before updating recursive state, including in-place processing.
        const double sample[2] { std::isfinite(in[0]) ? in[0] : 0.f,
                                 std::isfinite(in[1]) ? in[1] : 0.f };
        double displacement = 0, risk = 0;
        for (int j = 0; j < 2; j++)
        {
            v[j] += c.pole * (sample[j] - v[j]);
            x[j] += c.pole * (v[j] - x[j]);
            lp[j] += c.low * (sample[j] - lp[j]);
            displacement = max(displacement, std::abs(x[j]) * c.dc);
            risk = max(risk, max(displacement / c.knee, std::abs(lp[j])));
        }
        double u = min(1., max(0., (risk - .24) / .40));
        target =
            min(target + c.release * (1 - target), min(1 - .215 * u * u * (3 - 2 * u), .87 / max(.87, displacement)));
        g += .03 * (target - g);
        double y[2], peak = .976;
        for (int j = 0; j < 2; j++)
        {
            y[j] = sample[j] + (g - 1) * lp[j];
            peak = max(peak, max(std::abs(y[j]), std::abs(1.5 * y[j] - .5 * prev[j])));
            prev[j] = y[j];
        }
        safety = min(safety + .0003 * (1 - safety), .976 / peak);
        // q = (x + v)/2. Bound its next step; x follows q by convex averaging.
        for (int j = 0; j < 2; j++)
        {
            const double a = c.pole, b = 1 - a, d = c.dc * a;
            const double zero = .5 * b * ((1 + a) * actualV[j] + actualX[j]);
            const double slope = .5 * (1 + a) * d;
            double w = y[j] * safety;
            const double pred = zero + slope * w;
            if (std::abs(pred) > .955)
            {
                double excess = std::abs(pred) - .955;
                w -= std::copysign(excess * excess / (.035 + excess) / slope, pred);
                w = std::clamp(w, -.976, .976);
            }
            out[j] = float(w);
            actualV[j] = b * actualV[j] + d * out[j];
            actualX[j] = b * actualX[j] + a * actualV[j];
        }
    }
}
} // namespace xtc::adaptive
