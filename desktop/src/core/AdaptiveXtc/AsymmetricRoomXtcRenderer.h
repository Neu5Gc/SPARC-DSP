#pragma once
namespace xtc::adaptive
{
// Single-owner 48 kHz stream. Copy the calibrated [tap][speaker][input]
// matrix while stopped. Planar outputs must be distinct. Inputs may alias them.
class AsymmetricRoomXtcRenderer final
{
  public:
    static constexpr int taps = 256, maxOutputs = 2;
    bool prepare(const float *fir) noexcept;
    bool setConfig(const float *fir) noexcept;
    void reset() noexcept;
    bool process(const float *l, const float *r, float *lo, float *ro, int frames) noexcept;

  private:
    int outputs = 0;
    float history[2][taps + 128]{};
    float weights[maxOutputs][2][taps]{};
};
} // namespace xtc::adaptive
