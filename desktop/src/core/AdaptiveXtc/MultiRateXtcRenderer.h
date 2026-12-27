#pragma once
namespace xtc::adaptive
{
class MultiRateXtcRenderer final
{
  public:
    // Copy a rate-specific 4 ms Master bank, tap-major LL, LR, RL, RR,
    // at a stopped block boundary. Failure keeps the live bank.
    static constexpr int N = 384, B = 32;
    static constexpr int taps(int rate) noexcept
    {
        return rate == 44100 ? 176 : rate == 48000 ? 192 : rate == 88200 ? 353 : rate == 96000 ? 384 : 0;
    }
    bool prepare(int rate, const float *bank, int count) noexcept;
    void reset() noexcept;
    // Exactly B interleaved stereo frames. In-place supported.
    bool process(const float *in, float *out) noexcept;

  private:
    float h[N][4]{}, x[2][N + B]{};
    int n = 0;
};
} // namespace xtc::adaptive
