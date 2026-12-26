#pragma once
namespace xtc::spatial
{
// 48 kHz mono to interleaved stereo. HRIR and room paths are copied.
class FrontalExternalizationProcessor final
{
  public:
    using Hrir = float[560]; // 280 consecutive taps per ear
    struct Config
    {
        float gains[48]{};
        int delays[48]{};
        float shelf = 0, samplesPerDegree = .21f;
    }; // 24 paths per ear
    bool prepare(const Hrir &ir) noexcept;
    bool setConfig(const Config &config) noexcept;
    void reset() noexcept;
    // Provide smooth yaw in degrees per sample and disjoint output.
    bool process(const float *x, const float *yaw, float *y, int n) noexcept;

  private:
    bool ready = false;
    float h[2][280], buf[408], ring[2][2048], last[2], out[2], ringDry[2];
    int pos;
    Config room;
};
} // namespace xtc::spatial
