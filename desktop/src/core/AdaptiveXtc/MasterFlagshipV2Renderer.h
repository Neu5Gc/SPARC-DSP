#pragma once
namespace xtc::adaptive
{
// Single owner. Configure while stopped. Copies four calibrated room/pinna
// matrices [anchor, -50 mm, centre, +50 mm][tap][speaker][input].
// Count per matrix is round(192 * rate / 48000). Process 1..128 frames per call.
class MasterFlagshipV2Renderer final
{
  public:
    bool prepare(int rate, const float *taps, int count) noexcept;
    bool setConfig(int rate, const float *taps, int count) noexcept;
    void reset() noexcept;
    bool process(const float *l, const float *r, float *lo, float *ro, float mm, bool valid, int frames=128) noexcept;

  private:
    struct Protection
    {
        struct Config
        {
            double dc = 1.65, pole = 0.020084, knee = .82, low = .185, release = .000008, smooth = .03, recover = .0003;
        };
        Config c;
        double actualV[2]{}, actualX[2]{};
        double v[2]{}, x[2]{}, lp[2]{}, prev[2]{}, target = 1, g = 1, safety = 1;
        void setConfig(Config next) noexcept
        {
            c = next;
        }
        void reset() noexcept
        {
            auto saved = c;
            *this = Protection{};
            c = saved;
        }
        void process(const float *, float *, int) noexcept;
    };
    static constexpr int B = 128, T = 384;
    struct Fir
    {
        float h[2][T][2];
    };
    Fir fir[2];
    float x[2][T + B], fade[B], old[2][B], bus[2 * B];
    float bank[16 * T];
    int length = 0, active = 0;
    bool first = true;
    Protection guard;
    void select(float, bool) noexcept;
    void convolve(float *, float *, int, const Fir &) noexcept;
};
} // namespace xtc::adaptive
