#pragma once
#include <array>
#include <cstddef>
#include <cstdint>

namespace xtc::spatial
{

// Immutable, non-owning Fine32 data. Validate on the control thread and keep
// the arrays alive and unchanged while any renderer is using them.
class VirtualRoomBank final
{
public:
    struct Cell
    {
        std::uint16_t h[2][384]; // binary16, reversed, delay removed
        float delay[2];          // samples, including lookahead
    };
    struct Stencil
    {
        std::uint16_t id[4];
        float weight[4];
    };
    using DistanceTable = float[37][65][5]; // inverse range, left cosine, residual weights
    // Optional reversed L/R FIRs and send, indexed by pitch, yaw, depth and channel.
    using BalanceTable = float[7][36][4][11][385];

    bool initialise(const int* ringSizes, int rows, const Cell* cells, std::size_t cellCount,
                    const Stencil* map, std::size_t mapCount, const float (&halfband)[65],
                    const DistanceTable& distance, const BalanceTable* balance = nullptr) noexcept;

private:
    friend class DynamicVirtualRoomProcessor;
    int rows = 0, offset[242]{};
    float centre = 0, odd[32]{};
    const Cell* cells = nullptr;
    const Stencil* map = nullptr;
    const DistanceTable* distance = nullptr;
    const BalanceTable* balance = nullptr;
};

// Single audio thread. Fixed storage (allocate the instance outside a small
// callback stack). No locks, ownership transfers, file I/O or heap allocations.
class DynamicVirtualRoomProcessor final
{
public:
    static constexpr int sampleRateHz = 48000, blockSize = 128, sourceCapacity = 11, sharedBuses = 8;
    struct Sensor
    {
        double yaw = 0, pitch = 0;         // degrees, positive left/up
        double yawRate = 0, pitchRate = 0; // degrees/s, NaN for gyro dropout
        bool valid = true;                 // absolute observation available
    };
    struct Config
    {
        std::array<Sensor, 5> sensors{}; // boundaries 0,32,64,96,128; share endpoints
        double distanceMetres = 2;       // common virtual depth, clamped to [0.3,3]
    };

    // Call prepare, setBank, then setConfig once per block followed by process.
    // Replacing the bank clears history. Its backing arrays must outlive use.
    bool prepare(double sampleRate, int maxBlockSize, int maxSources) noexcept;
    bool setBank(const VirtualRoomBank& bank) noexcept;
    bool setConfig(const Config& config) noexcept;
    void reset() noexcept; // retain bank, require a fresh pose
    // First maxSources slots of FL FR C SL SR BL BR TFL TFR TBL TBR.
    // Each mono pointer has 128 samples; null slots drain tails. Writes 128
    // interleaved LR frames. Allow headroom for near-field gain (no limiter).
    bool process(const float* const* inputs, float* stereo) noexcept;

private:
    static constexpr int C = sourceCapacity, B = blockSize, N = C + sharedBuses, D = 4096, T = 384;
    struct Pose
    {
        double az = 0, el = 0;
    };
    struct Vec
    {
        double x, y, z;
    };
    struct Tap
    {
        int source, bus;
        float delay, gain;
    };
    struct Tracker
    {
        Pose p{}, velocity{};
        int missing = 0;
        bool ready = false;
        Pose step(Sensor s) noexcept;
    };
    struct Wall
    {
        struct Section
        {
            float z1 = 0, z2 = 0;
            float tick(float, float, float, float, float, float) noexcept;
        } hp, lp1, lp2;
        float tick(float) noexcept;
    };
    struct Fdn
    {
        int pos[8]{};
        float gain[8]{}, lp[8]{}, line[8][1800]{};
        void tick(float, float (*)[B], int) noexcept;
    };
    struct Fine32
    {
        struct Edge
        {
            float h[2][T], d[2];
        };
        Edge edge[2]{};
        Pose velocity{};
        float input[2][T + B]{}, history[2][256]{};
        unsigned pos = 0;
        bool primed = false;
        void lookup(const VirtualRoomBank&, Edge&, Pose, int, int lanes) const noexcept;
        void fetch(const VirtualRoomBank&, Edge&, Pose, Pose, int lanes) noexcept;
        float delayed(const VirtualRoomBank&, int, float, int lanes) const noexcept;
        void render(const VirtualRoomBank&, const Pose*, const float (*)[B], float*, int lanes) noexcept;
    };
    struct Voice
    {
        struct Target
        {
            float weight[2][5], tap[2][7], air;
        };
        Target from{}, to{};
        float low[2][4]{}, z[2][2]{}, history[2][16]{};
        unsigned pos = 0;
        bool primed = false;
        void setTarget(const VirtualRoomBank::DistanceTable&, double, double) noexcept;
        void process(float*, const float*) noexcept;
    };
    struct Balance
    {
        static constexpr int L = 192;
        float coef[2][C][2 * L + 1]{}, hist[C][2][B + L]{};
        int now = 0;
        bool ready = false;
        void update(const VirtualRoomBank::BalanceTable&, Pose, double) noexcept;
        float send(int, int) const noexcept;
        void apply(float*, int, int lanes) noexcept;
    };
    struct Diffuser
    {
        float memory[2][7][68][N]{};
        int cursor[2][7]{};
        void process(const float (*)[B], float (*)[2][B]) noexcept;
    };
    struct Carrier
    {
        double w = 0, phase = 0, angle[2]{}, level[2]{}, mix = 0;
        int stable = 0;
        void process(const float (*)[B], int, float*) noexcept;
    };

    void buildRoom() noexcept;
    void reflect() noexcept;
    VirtualRoomBank bank{};
    int sources = 0, head = 0;
    int lanes = 0;
    bool configured = false, positioned = false;
    float poles[4]{}, previousSend = 0, roomSend = 0;
    Vec directions[N]{};
    Tap taps[C * 24]{};
    Tracker tracker{};
    Pose poses[5]{};
    Wall wall[C]{};
    Fdn fdn{};
    Fine32 fine[N]{};
    Voice voice[C]{};
    Balance balance{};
    Diffuser diffuser{};
    Carrier carrier{};
    float history[C][D + B]{}, bus[N][B]{}, paired[N][2][B]{};
};
} // namespace xtc::spatial
