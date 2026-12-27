#pragma once

#include <atomic>
#include <cstddef>

namespace xtc::adaptive
{
// R2 and R3-C, 48 kHz planar stereo. The minimum-phase initialization and constrained
// FIR fit belong to offline calibration. No measurement data is embedded here.
class BeatBacchXtcRenderer final
{
public:
    static constexpr int taps = 1024, delay = 256, activeTaps = 192;
    static constexpr int maxAlignment = 512, interval = 384, block = 128;
    static constexpr double driveLimit = 1.97;

    class Bank final
    {
    public:
        // Offline only. Supply an unshifted [tap][speaker][input] R2 matrix
        // (count in floats) and ipsilateral peak positions in samples. Reject
        // non-causal, truncated, non-finite and excessive-drive matrices.
        // The result owns its coefficients and does not borrow the input.
        static Bank certify(const float* matrix, std::size_t count,
                            int leftPeak = 0, int rightPeak = 0) noexcept;
        // Compact causal [192][speaker][input] from tools/beat_bacch_r3.py.
        // R3 starts at sample zero. Certification checks structure and drive,
        // not the acoustic result (which requires the calibration scene).
        static Bank certifyR3(const float* matrix, std::size_t count) noexcept;
        static constexpr double r3Limit = 1.32;
        explicit operator bool() const noexcept { return upper > 0; }
        float coefficient(int speaker, int tap, int input) const noexcept { return h[speaker][tap][input]; }
        double driveBound() const noexcept { return upper; }
        int leftLatency() const noexcept { return onset[0]; }
        int rightLatency() const noexcept { return onset[1]; }

    private:
        friend class BeatBacchXtcRenderer;
        float h[2][activeTaps][2] {};
        int onset[2] {delay, delay};
        double upper = 0;
        bool identity = false;
    };

    // Stop both threads for prepare/reset. Prepare detaches the old bank.
    // Reset clears history and adopts the most recently published bank.
    bool prepare(double sampleRate, int maxBlockSize) noexcept;
    void reset() noexcept;

    // One producer. Invalid banks leave the latest publication intact.
    // One audio consumer. First bank starts immediately, subsequent changes
    // crossfade over 8 ms at 8 ms boundaries. Intermediate updates coalesce.
    bool setConfig(const Bank& bank) noexcept;
    // In-place supported. False leaves outputs untouched (invalid arguments,
    // no preparation, or no bank yet). Frames may be smaller than the maximum.
    bool process(const float* left, const float* right, float* outLeft, float* outRight,
                 int frames = block) noexcept;

private:
    static constexpr int historySize = delay + maxAlignment + activeTaps;
    static constexpr int dirty = 4;
    static_assert(std::atomic<int>::is_always_lock_free);
    void receive(bool immediate) noexcept;
    void convolve(const Bank&, int speaker, float* output, int frames) const noexcept;

    // Four disjoint owners: producer, mailbox, audio source, audio destination.
    Bank pages[4];
    std::atomic<int> mailbox {1};
    int writer = 0, current = 2, next = 3;
    int maximum = 0, phase = 0;
    bool fading = false, vectorized = false;
    float fade[interval] {};
    float history[2][historySize + block] {};
};
} // namespace xtc::adaptive
