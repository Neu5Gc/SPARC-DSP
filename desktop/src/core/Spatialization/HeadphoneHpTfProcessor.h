#pragma once
namespace xtc::spatial
{
class HeadphoneHpTfProcessor final
{
  public:
    // 48 kHz interleaved stereo. Supply the minimum-phase bank designed off-thread.
    // Each pair contains left/right coefficients. SOS order is b0,b1,b2,a1,a2.
    struct Profile
    {
        double sos[9][5][2]{}, taps[80][2]{};
    };
    void prepare(const Profile &p) noexcept;
    void reset() noexcept;
    // Retry after the current 8 ms transition if busy.
    bool setConfig(const Profile &p) noexcept;
    void process(const double *in, double *out, int frames) noexcept;

  private:
    struct Path
    {
        Profile profile{};
        double state[9][2][2]{}, history[160][2]{};
        int cursor = 0;
        double tick(double x, int channel) noexcept;
    };
    Path paths[2]{};
    int active = 0, fade = 384;
    static constexpr int fadeFrames = 384;
};
} // namespace xtc::spatial
