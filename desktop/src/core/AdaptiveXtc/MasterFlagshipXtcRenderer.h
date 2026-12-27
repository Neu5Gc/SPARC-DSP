#pragma once
#include "SpeakerProtectionProcessor.h"
namespace xtc::adaptive
{
// 48 kHz. Caller retains the immutable R3-C/C19 bank (including the
// 6–16 kHz pinna constraints) until replacement. No personal data embedded.
class MasterFlagshipXtcRenderer final
{
  public:
    struct Sensor
    {
        double mm, yaw, sigma, flags;
    }; // flags 8 = dropout, 16 = uncertain
    static constexpr int bankSize = 34 * 240 * 4;
    using Bank = float[bankSize];
    bool prepare(const Bank &taps, bool local) noexcept;
    bool setConfig(const Bank &taps, bool local) noexcept;
    void reset() noexcept;
    // 32/64/128 planar frames. Returns sensor boundaries consumed (0 or 1),
    // -1 on invalid arguments. Null observation fades to the covariance anchor.
    int process(const float *l, const float *r, float *lo, float *ro, int n, const Sensor *z) noexcept;

  private:
    static constexpr int T = 240, B = 128, U = 384, K = T * 4;
    // Immutable [33 transported cells + covariance anchor][tap][speaker][input].
    const float *bank = nullptr;
    struct Fir
    {
        float h[2][T][2];
    };
    Fir fir[2];
    float x[2][T + B], fade[U], old[2][B];
    int phase, active, age;
    double history[3], origin, velocity;
    bool first, personal = true;
    SpeakerProtectionProcessor guard;
    float bus[B * 2];

    void select(Sensor z) noexcept;
    void convolve(float *, float *, int, const Fir &) noexcept;
};
} // namespace xtc::adaptive
