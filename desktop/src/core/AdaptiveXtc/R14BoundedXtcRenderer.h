#pragma once

#include <atomic>
#include <cstddef>

namespace xtc::adaptive
{
// 48 kHz planar stereo -> L,C,R, optionally followed by +/-65 and +/-110 degrees.
// prepare/reset require both threads stopped. One producer calls setConfig and
// one consumer calls process. Neither waits for the other or owns the bank.
class R14BoundedXtcRenderer final
{
public:
    static constexpr int taps = 960, block = 128, interval = 384, delay = 200;
    static constexpr int dimensions = 10, maxOutputs = 7;
    // Frozen-time spectral norm of the full matrix, not a PCM peak limiter.
    static constexpr double driveLimit = 1.97;
    int latencySamples() const noexcept { return delay; }

    // Non-owning certificate. Keep both arrays immutable and resident until
    // the last renderer using this bank has stopped. Counts are in floats.
    class Bank final
    {
    public:
        // Offline loader only. Returns an empty bank on invalid shape, NaN or
        // excess drive. Layout [cell][10], [cell][speaker][input][tap].
        static Bank certify(const float* keys, std::size_t keyCount,
                            const float* filters, std::size_t filterCount, int outputs);
        explicit operator bool() const noexcept { return cells != 0; }
        double driveBound() const noexcept { return upper; }
        int outputCount() const noexcept { return speakers; }

    private:
        friend class R14BoundedXtcRenderer;
        const float* keys = nullptr;
        const float* filters = nullptr;
        int cells = 0, speakers = 0;
        double upper = 0;
    };

    struct Config
    {
        float key[dimensions] {};
        bool enabled = true;
        // yaw, pitch, roll, x, y, z, sigma_mm, sigma_deg, flags, predicted_yaw
        static Config sensor(const float* row) noexcept;
    };

    // Failed preparation detaches the previous bank. Reset retains the bank
    // and clears history, pending publications and both fade endpoints.
    bool prepare(Bank next, double sampleRate = 48000, int frames = block) noexcept;
    void reset() noexcept;
    // Publish every 8 ms. Last update wins. Invalid keys publish delayed dry
    // and return false, explicit disable publishes delayed dry and returns true.
    bool setConfig(const Config&) noexcept;
    // Exactly two inputs and bank.outputCount() distinct output buffers.
    bool process(const float* const* input, float* const* output, int frames = block) noexcept;

private:
    void convolve(const float* h, float* y) const noexcept;

    static_assert(std::atomic<int>::is_always_lock_free);
    static constexpr int dirty = 4, maxCoefficients = maxOutputs * 2 * taps;
    Bank bank {};
    int coefficients = 0;
    // Separate the producer and consumer cursors with the exchange buffers.
    std::atomic<int> mailbox {2};
    float fade[interval];
    int writePage = 0;
    float pages[3][maxCoefficients];
    int readPage = 1;
    int current = 0, phase = 0, missed = 0;
    float endpoints[2][maxCoefficients];
    float history[2][taps+block];
};
} // namespace xtc::adaptive
