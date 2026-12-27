#pragma once

#include <array>
#include <cstddef>

namespace xtc::adaptive
{
// Single audio thread. Caller keeps the offline-designed bank resident and
// immutable until the next prepare. No ownership transfer or pose estimation.
class AnchorXtcRenderer final
{
public:
    static constexpr int taps = 768, dryDelay = 200;
    struct Filter { float z[3][2][taps]; }; // speaker L/C/R, input L/R, causal tap
    struct Axis { const float* values; std::size_t count; }; // increasing from zero
    struct Bank
    {
        const Filter* filters;
        std::size_t filterCount; // [pose cell][position RMS][rotation RMS], rotation fastest
        Axis positionMm, rotationDeg;
    };
    struct Config
    {
        std::size_t cell = 0; // caller maps lateral position or yaw to the bank
        float sigma_pos_mm = 0, sigma_rot_deg = 0; // NEES-calibrated RMS, same epoch as cell
        std::array<float, 3> delaySamples { 96, 96, 96 }; // residual only, [48,144]
        bool enabled = true;
    };

    bool prepare (const Bank&, double sampleRate = 48000) noexcept;
    // Latest pose wins at fade boundaries. Invalid input or either axis maximum
    // requests immediate fade to delayed dry. False indicates malformed input.
    bool setConfig (const Config&) noexcept;
    void reset() noexcept; // clear history, return to Off
    bool process (const float* const* input, float* const* output, int samples) noexcept;
    int latencySamples() const noexcept { return dryDelay; }

private:
    static constexpr int block = 128, historySize = 1152;
    void transition (const Config&) noexcept;
    void render (const float* const*, float* const*, int offset, int count) noexcept;

    Bank bank {};
    std::size_t stride = 0;
    Config current {}, target {}, pending {};
    Filter filters[2] {};
    int active = 0, length = 0, phase = 0;
    float fade[1536] {}; // 8 ms through 192 kHz
    float history[2][historySize] {};
};
}
