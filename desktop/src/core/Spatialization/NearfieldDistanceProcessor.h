#pragma once

namespace xtc::spatial
{
// Distance insert for nominal, unity-level 2 m binaural sources (e.g. Fine32).
// Single audio-thread owner. All histories are inline, shared coefficients are
// immutable. Allow headroom for 1/r gain and summation. No output limiter.
class NearfieldDistanceProcessor final
{
public:
    static constexpr int sampleRateHz = 48000;
    static constexpr int blockSize = 128;
    static constexpr int sourceCapacity = 16;
    static constexpr int latencySamples = 5; // nominal direct path, plus ear corrections

    struct Config
    {
        double distanceMetres = 2.0; // [0.3, 3.0]
        double leftCosine = 0.0;   // [-1, 1], source direction dot listener's left axis
    };

    // Fixed 48 kHz / 128-frame contract. Success clears all slot assignments.
    // Invalid prepare, setConfig or process calls leave the previous state intact.
    bool prepare (double sampleRate, int maxBlockSize, int maxSources) noexcept;
    bool setConfig (int source, Config config) noexcept;
    void reset() noexcept; // flush histories, retain configured targets

    // inputs has maxSources interleaved L/R pointers. A null slot supplies silence
    // and drains its tail. Configure each connected slot before the first block.
    // Overwrites 2 * blockSize floats per output. Optional direct and early stems
    // exclude the shared late field. Use separate buffers for the three outputs.
    bool process (const float* const* inputs, float* output,
                  float* direct = nullptr, float* early = nullptr) noexcept;

private:
    struct Echo
    {
        unsigned delay;
        float first, second;
    };
    struct Target
    {
        float weight[2][5], tap[2][7], air;
        Echo echo[2];
    };
    struct Voice
    {
        Target previous, target;
        float low[2][4], airHistory[2][2], history[2][512];
        bool configured, started;
    };
    struct Bus
    {
        float direct[blockSize][2], early[blockSize][2], send[blockSize][2];
    };

    void accumulate (Voice&, const float*, Bus&) const noexcept;
    void mixRoom (const Bus&, float*) noexcept;

    Voice voices[sourceCapacity]{};
    float poles[4]{}, feedback[8]{}, drive[8]{}, room[8][2048]{};
    unsigned position = 0;
    int slots = 0;
};
} // namespace xtc::spatial
