#pragma once

#include "SpatialLayout.h"
#include <complex>

namespace xtc::spatial
{
// Fixed 48 kHz, one hop of lookahead. Serialize all calls on a single owner.
// Coefficients are compiled on configuration changes, never in process().
class DualPathUpmixer final
{
public:
    static constexpr int blockSize = 128;
    static constexpr int latencySamples = blockSize;
    static constexpr int maxSpeakers = 24;

    // Supply 3..24 full-range channels. Optional positive weights have one entry
    // per layout slot. Only the center and outer feeds use them. LFE is ignored.
    // A successful change clears history. Invalid requests preserve the old setup.
    bool prepare (double sampleRate, const SpatialLayout&, const float* weights = nullptr) noexcept;
    bool setConfig (const SpatialLayout&, const float* weights = nullptr) noexcept;
    void reset () noexcept;

    // Write exactly one hop to each planar slot in layout order. LFE is silent.
    // Output needs (channels - 1) * stride + blockSize floats.
    bool process (const float* left, const float* right, float* output, int stride = blockSize) noexcept;

private:
    static constexpr int H = blockSize;
    static constexpr int N = 2 * H;
    static constexpr int W = 12;
    using Frame = std::array<std::complex<float>, N>;
    struct Row
    {
        int tap[5];
        float w[5], gain, phase;
    };
    struct History
    {
        float mid[H], side[H], previous[H], overlap[H], ring[1024];
        float mPast[W], sPast[W];
        float diffuse, midEnergy, sideEnergy;
        int head;
    };
    History history{};
    Row row[maxSpeakers]{};
    int n = 0, idx[maxSpeakers]{}, lfe[maximumVirtualChannels]{}, lfeCount = 0;
    float fir[6][W + 1]{}, flat[6]{}, win[N]{};
    Frame tw{};

    void fft (Frame&, bool inverse = false) const noexcept;
    void prepareFront (const float* projection) noexcept;
    void front (const float* m, const float* s, float mix, float* fl, float* fr, float* center) noexcept;
};
} // namespace xtc::spatial
