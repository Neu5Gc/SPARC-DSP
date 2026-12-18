#pragma once
#include <algorithm>
#include <cmath>

namespace xtc::avr
{
// Receiver bursts are not clock drift. Two slow poles reject the 32 ms JOC
// delivery cadence before the buffer servo changes the common PCM/metadata clock.
// Prepared for 48 kHz, with a bounded +/-1000 ppm correction and a 30 s servo.
class DriftClock
{
public:
    void reset() noexcept { first = second = 0; }
    double advance(double buffered, double target, int samples) noexcept
    {
        const double alpha = -std::expm1(-double(samples) / (48000.0 * 2.0));
        first += alpha * (buffered - target - first);
        second += alpha * (first - second);
        return 1.0 + std::clamp(second / (48000.0 * 30.0), -0.001, 0.001);
    }
private:
    double first = 0, second = 0;
};
}
