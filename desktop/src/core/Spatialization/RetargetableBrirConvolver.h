#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace xtc::spatial
{
/** Precomputed stereo BRIRs indexed independently by source state and listener
    state. These integer keys carry no inferred geometry: the bank designer owns
    coordinates, HRTF modelling and coverage. Same-sized source/listener grids
    are NOT assumed to represent the same physical change.

    A source key is attached to each input partition at emission; a listener key
    is applied to the complete retained excitation history at output generation.
    Turning after a source stops therefore retargets its remaining tail. This is
    not a new convolver started empty, and never replays the original stream.

    One non-reentrant process owner serializes process, reset, other mutable
    APIs and mutable-state inspection (stats/hasFault). For a fully prepared live
    decoder only, exactly one publishLiveFilters producer may run concurrently
    with that owner. Preparation, moves, destruction and generation-source
    replacement require both owners to be quiescent. Prepared storage/layout
    stays fixed; publisher input filters stay alive and immutable for the call.
    Immutable resource/latency inspection still requires a stable state lifetime.
    process/setters/reset allocate/free nothing, do no I/O and take no locks;
    live coefficient FFT preparation belongs to the publishing producer.
*/
class RetargetableBrirConvolver final
{
public:
    struct Response { std::array<std::vector<float>, 2> ears; };
    struct Bank
    {
        int sourceStates = 1, listenerStates = 1;
        // Exactly sourceStates * listenerStates, source-major order. Coefficients
        // must already be causal and at the owner's sample rate; no SRC/trim/EQ.
        std::vector<Response> responses;
    };
    struct Resources
    {
        std::size_t allocatedBytes = 0;
        std::size_t maximumComplexMacsPerPartition = 0; // includes two-head fade
        int partitions = 0, longestImpulse = 0;
        bool contiguousBank = false;
        int complexSimdLanes = 1; // prepared dispatch: scalar / SSE2 / OS-enabled AVX
        int tailPartitionSize = 0,tailPartitions = 0;
        std::size_t tailAllocatedBytes = 0;
    };
    struct Stats
    {
        std::uint64_t partitions = 0, listenerTransitions = 0;
        std::uint64_t requestedGeneration=0,committedGeneration=0,appliedGeneration=0;
        // committed: input boundary chosen; applied: its128-sample output fade
        // has been computed (the normal transport still precedes audibility).
        std::uint64_t lastPoseCommitSample=0,maximumObservedReadyToCommitSamples=0;
        int tailPartitionSize=0,maximumReadyToCommitSamples=0,readyClockUncertaintySamples=64;
        int tailPartitions=0;
        std::size_t tailAllocatedBytes=0;
        bool captured=false;
    };
    // Explicit offline inspection on the process thread, no clocks/allocations.
    // Restore the previous pointer before the target leaves scope. A null target
    // is the normal playback default; no cross-thread target access occurs.
    static Stats* exchangeThreadStatsTarget(Stats*)noexcept;
    static constexpr int partitionSize = 256;
    static constexpr int maximumInputs = 32;
    static constexpr int maximumBlockSize = 8192;
    static constexpr int maximumTaps = 524288;
    static constexpr int maximumBankEntries = 4096;
    // Separate experimental bank budget; existing MimoConvolver limits unchanged.
    static constexpr std::size_t maximumBytes = 512u * 1024u * 1024u;
    static constexpr std::size_t maximumComplexMacs = 32u * 1024u * 1024u;

    RetargetableBrirConvolver();
    ~RetargetableBrirConvolver();
    RetargetableBrirConvolver(RetargetableBrirConvolver&&) noexcept;
    RetargetableBrirConvolver& operator=(RetargetableBrirConvolver&&) noexcept;
    RetargetableBrirConvolver(const RetargetableBrirConvolver&) = delete;
    RetargetableBrirConvolver& operator=(const RetargetableBrirConvolver&) = delete;

    // Storage and work of a bank with these dimensions; prepare() uses the same numbers.
    static Resources requirement(int inputs, int sourceStates, int listenerStates, int longest, bool shortPartitions=false) noexcept;
    // Transactional: invalid/oversized bank leaves old filters/history intact.
    bool prepare(int inputs, int maximumCallback, const Bank&, std::string& error,bool shortPartitions=false,bool optimizeLayout=true);
    // optimizeLayout=false retains the original addressing/SSE2 MAC order for
    // offline parity/timing. Selection changes storage/loads only, not FIR,
    // accumulation order, source keys, latency or listener adoption/fade.
    // Live short-decoder variant (128-sample partitions/latency/fade). One fixed
    // source key per input; three owned coefficient slots separate control-thread
    // FFT work from processing, allowing current + ready + writing snapshots.
    // A producer keeps its complete latest batch and retries on slot pressure.
    // Complete preparation before either owner starts. The serialized process/
    // reset owner may overlap exactly one publisher; no concurrent preparation,
    // move, destruction, layout mutation or generation-source replacement.
    // Long optimized live banks may split after tap1024 into 512-sample tails
    // with two coefficient slots and backpressure while adoption is pending.
    // A new bank is committed only after BOTH old/new tails and its previous
    // overlap are valid. Ready-to-commit audio progress is bounded by1024 samples
    // (reported separately from unchanged128 transport/fade); stale generations
    // never commit. Generic/short banks and optimizeLayout=false remain uniform.
    bool prepareLive(int maximumCallback, const std::vector<Response>& inputFilters, std::string& error,bool optimizeLayout=true);
    // Control/worker only; false means capacity/invalid input/no free slot.
    // Latest ready snapshot coalesces. Audio adopts it at a partition boundary,
    // retains excitation history and releases the old slot after rendering.
    bool publishLiveFilters(const std::vector<Response>& inputFilters, std::uint64_t generation=0) noexcept;
    // Set before starting either owner; do not replace until both are quiescent.
    // The atomic source outlives all accesses. Atomic generation-value updates
    // are allowed; do not reuse generations while work is outstanding. Ready
    // eligibility is checked at audio adoption, not at callback completion.
    void setLiveGenerationSource(const std::atomic<std::uint64_t>*) noexcept;
    // Control-thread observations with a stable prepared state. Unlike stats(),
    // these can be read during playback. Serialize with process/reset when
    // matching both generations to one request at a callback boundary.
    std::uint64_t committedLiveGeneration() const noexcept;
    std::uint64_t appliedLiveGeneration() const noexcept;
    // Adopted at the START of the next input partition. A mid-partition request
    // never changes the emission tags of samples already stored in that partition.
    // Live mode accepts only sourceState == input; still process-owner only.
    bool setSourceState(int input, int sourceState) noexcept;
    // Latest request is latched at the next input-partition start, allowing
    // old-history tail work to be spread across that partition's callbacks.
    // Old/new outputs use identical history and crossfade linearly over 256
    // samples. Multiple requests before that boundary coalesce. No history reset.
    // Source/listener state interpolation beyond this transition is designer work.
    // Live mode rejects direct listener-slot selection; use publishLiveFilters.
    bool setListenerState(int listenerState) noexcept;
    // Process-owner only, between process calls; may overlap the live publisher
    // under the fixed-state contract above. Clears excitation history, overlap,
    // pending output, faults and counters; retains capacity/requested filters
    // and eligible ready publication. Does not cancel or advance generations.
    // A tiered decoder immediately retains its eligible completed ready/candidate
    // bank as the zero-history configuration; a writing slot is never adopted.
    void reset() noexcept;

    // Exactly prepared input count, two output lanes; null input lanes are zero.
    // Callbacks may split partitions arbitrarily. Adds a fixed 256 sample delay;
    // listener updates settle within at most 768 samples from a process-boundary
    // request. Output time here excludes that declared transport delay.
    // Exact in-place/cross-lane aliases supported; partial buffer overlaps rejected.
    // Invalid arguments leave output/history unchanged. Nonfinite samples latch a
    // fault, silence the entire valid callback, and require reset or prepare.
    bool process(const float* const* inputs, int inputCount,
                 float* const* outputs, int samples) noexcept;
    bool isPrepared() const noexcept;
    bool hasFault() const noexcept;
    int latencySamples()const noexcept;
    Resources resources() const noexcept;
    Stats stats() const noexcept;

private:
    struct State;
    std::unique_ptr<State> state;
};
}
