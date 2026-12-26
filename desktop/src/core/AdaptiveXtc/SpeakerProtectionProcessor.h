#pragma once
namespace xtc::adaptive
{
class SpeakerProtectionProcessor final
{
  public:
    // Interleaved stereo at 48 kHz. Model displacement in units of Xmax.
    struct Config
    {
        double dc = 1.65, pole = 0.020084, knee = .82, low = .185, release = .000008;
    };
    void prepare(Config next) noexcept;
    void setConfig(Config next) noexcept;
    void reset() noexcept;
    void process(const float *in, float *out, int n) noexcept;

  private:
    Config c;
    double actualV[2]{}, actualX[2]{};
    double v[2]{}, x[2]{}, lp[2]{}, prev[2]{}, target = 1, g = 1, safety = 1;
};
} // namespace xtc::adaptive
