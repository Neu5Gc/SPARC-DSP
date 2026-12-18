#pragma once

#include "MimoPluginHost.h"
#include "Spatialization/MimoConvolver.h"

#include <cstddef>
#include <memory>
#include <string>
#include <vector>

namespace xtc::spatial
{
/** One prepared transition between numbered 1-32-channel buses.

    The owner prepares a replacement off the audio thread and publishes it through
    its existing fade/latency-alignment path. prepare() is transactional but must
    not race process(); it does not itself provide a crossfade or synchronization.
    Routing-only cells and both sides of a plugin are independent sparse FIR
    matrices. An empty cell is silent; a one-tap matrix has zero FIR latency.
*/
class PreparedBusStage final
{
public:
    using Path = MimoConvolver::Path;
    enum class Mode { bypass, routingOnly, plugin };

    struct Design
    {
        Mode mode = Mode::bypass;
        int inputChannels = 0;
        int outputChannels = 0;
        int pluginInputChannels = 0;
        int pluginOutputChannels = 0;
        // Inactive-mode paths may be supplied; only the active mode's paths run.
        // The caller owns persisted edits; the prepared stage discards tap lists.
        std::vector<Path> routes;       // input -> output, routingOnly
        std::vector<Path> beforePlugin; // input -> plugin input
        std::vector<Path> afterPlugin;  // plugin output -> output
    };

    struct Diagnostics
    {
        Mode mode = Mode::bypass;
        int inputChannels = 0, outputChannels = 0, maximumBlockSize = 0;
        int pluginInputChannels = 0, pluginOutputChannels = 0;
        int latencySamples = 0, pluginLatencySamples = 0;
        std::size_t allocatedBufferBytes = 0; // approximate payload, excludes allocator metadata
        MimoConvolver::Resources firstMatrix, secondMatrix;
        bool fault = false;
    };

    static constexpr std::size_t maxStageBufferBytes = MimoConvolver::maxBufferBytes;

    PreparedBusStage();
    ~PreparedBusStage();
    PreparedBusStage (PreparedBusStage&&) noexcept;
    PreparedBusStage& operator= (PreparedBusStage&&) noexcept;
    PreparedBusStage (const PreparedBusStage&) = delete;
    PreparedBusStage& operator= (const PreparedBusStage&) = delete;

    // The optional host must already have been prepared on a control/worker
    // thread for exactly the requested plugin port counts and block capacity.
    // Plugin loading, parameter/state changes and ownership publication are the
    // caller's responsibility. On failure, the installed stream/history is kept.
    bool prepare (Design design, int maximumBlockSize,
                  std::unique_ptr<MimoPluginHost> preparedPlugin,
                  std::string& error);

    // Clears history and fault while keeping the prepared design. Do not race
    // process(). The plugin's own reset is delegated to MimoPluginHost.
    void reset() noexcept;
    // Control thread only; retain FIR/history while releasing optional workers.
    void disableMulticore() noexcept;

    // Exact prepared dimensions are required. Null input lanes mean silence;
    // output lanes must be non-null and non-overlapping. Cross-lane input/output
    // aliasing is supported through a prepared copy. Invalid calls latch a fault
    // without touching outputs; valid calls after a fault output silence until
    // reset(). A zero-size block is a no-op. No stage-owned allocations, locks,
    // file I/O or resizing occur in process().
    bool process (const float* const* inputs, int inputChannels,
                  float* const* outputs, int outputChannels, int samples) noexcept;

    bool isPrepared() const noexcept;
    bool hasFault() const noexcept;
    int inputCount() const noexcept;
    int outputCount() const noexcept;
    int maximumBlockSize() const noexcept;
    int latencySamples() const noexcept;
    MimoPluginHost* pluginHost() const noexcept;
    Diagnostics diagnostics() const noexcept;

private:
    struct State;
    std::unique_ptr<State> state;
    bool invalidCallFault = false;
};
} // namespace xtc::spatial
