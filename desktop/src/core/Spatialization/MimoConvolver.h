#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace xtc::spatial
{
/** Sparse rectangular FIR matrix. Channel order is supplied by the caller:
    y[output] = sum(input, convolve(x[input], taps[output,input])).

    prepare() is transactional and belongs on a control/worker thread. Install a
    prepared instance through the owner's existing fade path; this class does
    not provide concurrent configuration or an implicit gain/normalisation.

    Matrices containing only empty or one-tap paths use a prepared zero-latency
    time-domain route and perform no FFTs. Matrices with longer impulses retain
    the partitioned convolution path, adding exactly 256 samples to every path
    (including their one-tap routes). All transforms and history
    are shared by channels, rather than creating an engine for every cell.
    Exact-zero leading partitions store no coefficients and perform no multiply-
    adds, but retain their original delay and the entire required input history.
    Channels without active paths skip transforms; all supplied input samples
    still receive the same finite-value validation. The reported
    resource bound is a capacity guard, not a promise of realtime performance on
    a particular CPU: the owner must budget the work of its installed matrix.

    Dense long matrices automatically prepare a private-history worker. It
    calculates the tail eight partitions ahead, while the callback handles the
    head. No signal latency is added. Late/missing results use the full serial
    calculation; process/reset never wait for a worker. Preparation, replacement,
    disableMulticore and destruction belong on control/lifecycle threads.

    Automatic matrices with >=131072 support may instead use an 8192-tap
    uniform head and 4096-sample nonuniform tail. The tail's existing causal
    offset permits its FFT/MAC/inverse tasks to be spread over the next 4096
    input samples at fixed 64-sample checkpoints. This cooperative path has no
    worker jobs/late fallback, retains every coefficient and the same 256-sample
    transport delay, and is admitted only within the same combined byte limit.
    Explicit uniform serial/spread selection and optional-budget fallback remain
    available; resources/stats identify which path was actually prepared.
    Fixed-bus callers can explicitly select the same calendar at 1024 samples
    with a 2048-tap early head; the automatic threshold/default remain unchanged.
*/
class MimoConvolver final
{
public:
    struct Path
    {
        int input = 0;
        int output = 0;
        std::vector<float> taps;
    };

    struct Resources
    {
        std::size_t allocatedBytes = 0; // owned buffer payload, excludes allocator metadata
        std::size_t complexMultiplyAddsPerPartition = 0;
        int activePaths = 0;
        int longestImpulse = 0; // original last nonzero tap + 1, including zero prefix
        int forwardTransformsPerPartition = 0;
        int inverseTransformsPerPartition = 0;
        int longTailPartitionSize = 0; // zero: original uniform path
        std::size_t longTailComplexMacsPerCycle = 0; // per longTailPartitionSize input samples
        std::size_t longTailMaximumWorkUnitsPerCheckpoint = 0; // FFT=32, MAC-bin-vector=1
    };

    struct ExecutionStats
    {
        std::uint64_t submitted = 0, completed = 0, consumed = 0, fallback = 0;
        int workers = 0;
        int longTailPartitionSize = 0; // cooperative, not another worker
        std::size_t longTailAllocatedBytes = 0;
    };

    static constexpr int maxChannels = 32;
    static constexpr int maxBlockSize = 8192;
    // User-approved capacity for complete prepared BRIR/XTC linear support.
    // Buffer/MAC budgets remain independent and are checked before allocation.
    static constexpr int maxTapsPerPath = 524288;
    static constexpr int partitionSize = 256;
    static constexpr std::size_t maxBufferBytes = 128u * 1024u * 1024u;
    static constexpr std::size_t maxComplexMultiplyAddsPerPartition = 16u * 1024u * 1024u;
    enum class TailPolicy { automatic, uniform, medium };

    MimoConvolver();
    ~MimoConvolver();
    MimoConvolver (MimoConvolver&&) noexcept;
    MimoConvolver& operator= (MimoConvolver&&) noexcept;
    MimoConvolver (const MimoConvolver&) = delete;
    MimoConvolver& operator= (const MimoConvolver&) = delete;

    // Empty/all-zero paths are silent; duplicate cells, invalid indices,
    // nonfinite coefficients and capacity excess are rejected. On failure the
    // previous prepared state (including its stream history) remains intact.
    bool prepare (int inputChannels, int outputChannels, int maximumBlockSize,
                  const std::vector<Path>& paths, std::string& error,
                  bool enableMulticore = true, bool spreadSerialWork = false,
                  TailPolicy tailPolicy = TailPolicy::automatic);
    // spreadSerialWork is an explicit alternative to the private tail worker:
    // known p>=1 products are evaluated at 64-sample checkpoints while collecting
    // a partition. Same FIR/history/256-sample latency; no worker or added delay.
    // medium explicitly opts fixed buses into a 2048-tap uniform early head
    // plus cooperative 1024-sample tail, irrespective of worker selection.
    // Optional admission failure retains the requested uniform worker/spread
    // baseline. uniform forbids both nonuniform tiers (also for internal heads).

    // No allocation/locks. Clears stream state/fault while retaining all FIRs,
    // dimensions, capacity and latency. Must not race process().
    void reset() noexcept;

    // Exact prepared channel counts are required. A null input lane is silence;
    // every output lane must be non-null and non-overlapping. The input array itself
    // may be null for an entirely silent input. In-place/cross-lane aliasing is
    // supported. A zero-size block is a no-op. Blocks may split partitions at
    // any sample. Samples must be finite.
    //
    // Invalid dimensions/pointers/sizes return false without touching buffers
    // or history. Nonfinite input/output latches a fault, silences this valid
    // block and subsequent blocks, and returns false until reset/prepare.
    bool process (const float* const* inputs, int inputChannels,
                  float* const* outputs, int outputChannels, int numSamples) noexcept;

    bool isPrepared() const noexcept;
    bool hasFault() const noexcept;
    int inputCount() const noexcept;
    int outputCount() const noexcept;
    int maximumBlockSize() const noexcept;
    int latencySamples() const noexcept;
    Resources resources() const noexcept;
    // Read on the process owner, or with processing stopped. Counters are lifetime
    // totals for the prepared instance. Serial fallback preserves the full FIR.
    ExecutionStats executionStats() const noexcept;
    // Control/lifecycle only: joins worker, preserves FIR and stream history.
    // Owners can shed optional acceleration to retain their aggregate budget.
    void disableMulticore() noexcept;

private:
    struct State;
    std::unique_ptr<State> state;
};
} // namespace xtc::spatial
