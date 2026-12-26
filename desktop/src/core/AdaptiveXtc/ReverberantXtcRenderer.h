#pragma once

#include <atomic>
#include <cstddef>

namespace xtc::adaptive
{
// 48 kHz stereo. Early-reflection selection and ERB fitting are offline.
// A room calibration supplies a causal [tap][speaker][input] float matrix.
class ReverberantXtcRenderer final
{
public:
    static constexpr int taps = 1024, delay = 256, block = 128, interval = 384;
    static constexpr double driveLimit = 1.32;
    int latencySamples() const noexcept { return delay; }

    class Bank final
    {
    public:
        // Offline only. Count is in floats. The result owns the coefficients.
        // driveBound bounds the frozen matrix spectral norm, not PCM peaks.
        static Bank certify(const float* matrix, std::size_t count) noexcept;
        explicit operator bool() const noexcept { return length != 0; }
        double driveBound() const noexcept { return upper; }

    private:
        friend class ReverberantXtcRenderer;
        float h[2][2][taps - delay] {};
        int length = 0;
        double upper = 0;
    };

    // Stop producer and consumer for these calls. Prepare drops all banks.
    // Reset clears the input history and adopts the last valid publication.
    bool prepare(double sampleRate, int maxBlockSize = block) noexcept;
    void reset() noexcept;

    // Single producer. Invalid updates leave the current publication intact.
    // One consumer takes the latest bank every 8 ms. First bank is immediate,
    // later changes use a raised-cosine fade over the next 384 samples.
    bool setConfig(const Bank& bank) noexcept;
    // Planar, in-place allowed. False leaves outputs untouched (invalid call,
    // no preparation or no bank). The two output buffers must be disjoint.
    bool process(const float* left, const float* right, float* outLeft, float* outRight,
                 int frames = block) noexcept;

private:
    static_assert(std::atomic<int>::is_always_lock_free);
    static constexpr int dirty = 4;
    void receive(bool immediate) noexcept;
    void convolve(const Bank&, float* left, float* right, int frames) const noexcept;

    // Producer, mailbox and the two audio endpoints each own one page.
    Bank pages[4];
    int writer = 0;
    std::atomic<int> mailbox {1};
    int current = 2, next = 3;
    int maximum = 0, phase = 0;
    bool fading = false, vectorized = false;
    float fade[interval] {};
    float history[2][taps + block] {};
};
} // namespace xtc::adaptive
