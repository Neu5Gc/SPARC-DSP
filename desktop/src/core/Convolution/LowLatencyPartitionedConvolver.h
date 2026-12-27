#pragma once
#include <array>
#include <cstddef>

namespace xtc::convolution
{
// Zero added delay, single owner. Allocate the instance outside the callback
// stack. prepare/setConfig/reset need exclusive access. No borrowed storage.
class LowLatencyPartitionedConvolver final
{
  public:
    enum class Mode
    {
        nonUniform,
        uniform
    };
    struct Tap
    {
        float ll, lr, rl, rr;
    };
    static constexpr int capacity = 4096;
    bool prepare(double sampleRate, int maximumBlock, Mode mode = Mode::nonUniform) noexcept;
    // Replace the entire filter and clear history. Invalid data preserves state.
    bool setConfig(const Tap *, std::size_t count) noexcept;
    void reset() noexcept;
    bool process(const float *l, const float *r, float *left, float *right, int frames) noexcept;

  private:
    struct Z
    {
        double x, y;
        Z operator+(Z b) const noexcept
        {
            return {x + b.x, y + b.y};
        }
        Z operator-(Z b) const noexcept
        {
            return {x - b.x, y - b.y};
        }
        Z operator*(Z b) const noexcept
        {
            return {x * b.x - y * b.y, x * b.y + y * b.x};
        }
    };
    template <int H, int Start, int Stop> struct Tier
    {
        static constexpr int N = 2 * H, P = (Stop - Start) / H;
        Z tw[N], direct[P][N], mirror[P][N], hist[P][N], time[N], tmp[N], ready[H];
        int rev[N], cur, fill, parts;
        void fft(Z *, bool inverse = false) const noexcept;
        void load(const Tap *, int) noexcept;
        void reset(int offset = 0) noexcept;
        void compute() noexcept;
        Z tick(Z x, bool last = false) noexcept;
    };
    Tier<32, 0, capacity> head;
    Tier<64, 64, 256> mid;
    Tier<256, 256, 1024> late;
    Tier<1024, 1024, capacity> tail;
    int maximum = 0;
    bool uniform = false, configured = false;
};
} // namespace xtc::convolution
