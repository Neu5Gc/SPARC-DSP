#pragma once
namespace xtc::adaptive
{
// Single-owner 48 kHz stream. Copy the calibrated [tap][speaker][input]
// matrix while stopped. Planar outputs must be distinct. Inputs may alias them.
class MultiListener3PersonXtcRenderer final
{
  public:
    static constexpr int taps = 64, maxOutputs = 9;
    bool prepare(const float *fir, int channels) noexcept;
    bool setConfig(const float *fir, int channels) noexcept;
    void reset() noexcept;
    bool process(const float *l, const float *r, float *const *out, int frames) noexcept;

  private:
    int outputs = 0;
    float history[2][taps + 128]{};
    float weights[maxOutputs][2][taps]{};
};
} // namespace xtc::adaptive
