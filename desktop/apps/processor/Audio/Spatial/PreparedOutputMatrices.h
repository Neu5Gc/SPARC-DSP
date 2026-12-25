#pragma once

#include "PreparedBusStage.h"
#include "Spatialization/SpatialConfiguration.h"

#include <functional>
#include <memory>
#include <string>

namespace xtc::spatial
{
juce::String matrixFirFileError(const juce::AudioFormatReader*,int channel);
juce::String matrixFirStageError(const std::string&);

// Immutable effective coefficients (including cell gain), retained for exact
// archives. Restoring these never rereads the original FIR files.
struct OutputMatrixFilters
{
    std::vector<MimoConvolver::Path> c, d;
};
/** Prepared BUS1 -> BUS2 (C) and BUS2 -> hardware (D) matrices.

    A replacement is built on a worker/control thread and published by its owner.
    This object neither synchronizes publication nor fades between versions.
    process() has no file access, allocation, lock or buffer resize. In this
    version both stages are routing-only; a VST3 requires a separate bus stage.
*/
class PreparedOutputMatrices final
{
public:
    PreparedOutputMatrices();
    ~PreparedOutputMatrices();
    PreparedOutputMatrices (PreparedOutputMatrices&&) noexcept;
    PreparedOutputMatrices& operator= (PreparedOutputMatrices&&) noexcept;
    PreparedOutputMatrices (const PreparedOutputMatrices&) = delete;
    PreparedOutputMatrices& operator= (const PreparedOutputMatrices&) = delete;

    // 48 kHz WAV FIRs are decoded on this thread. A failed preparation keeps
    // the previous prepared graph and its stream history intact.
    bool prepare (const SpatialConfiguration& configuration, int hardwareOutputs,
                  int maximumBlockSize, juce::String& error,
                  const std::function<bool()>& cancelled = {},
                  std::shared_ptr<const OutputMatrixFilters> exactFilters = {});

    static bool validateFilters (const SpatialConfiguration&, int hardwareOutputs,
                                 const OutputMatrixFilters&, juce::String& error);
    std::shared_ptr<const OutputMatrixFilters> filters() const noexcept;
    const SpatialConfiguration& configuration() const noexcept;

    // feeds contains exactly 32 slots; each slot may be null (silence).
    // Only the first samples in output() are valid for the current callback.
    // Invalid calls latch a fault; reset() clears the fault and stream state.
    bool process (const float* const* feeds, int samples) noexcept;
    const juce::AudioBuffer<float>& output() const noexcept;
    int latencySamples() const noexcept;
    int warmupSamples() const noexcept;
    int outputCount() const noexcept;
    int maximumBlockSize() const noexcept;
    bool hasFault() const noexcept;
    bool isPrepared() const noexcept;
    void reset() noexcept;

private:
    struct State;
    std::unique_ptr<State> state;
    juce::AudioBuffer<float> emptyOutput;
    bool invalidCallFault = false;
};
} // namespace xtc::spatial
