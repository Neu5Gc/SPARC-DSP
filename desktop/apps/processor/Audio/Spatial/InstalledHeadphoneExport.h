#pragma once
#include "SpatialGraph.h"

namespace xtc::spatial
{
// Worker-only rendering of the installed Scene basis (or BUS1) -> ear transfer. No source files,
// plugin, current draft, live convolver history or downstream hardware are read.
struct InstalledHeadphoneImpulse
{
    std::array<std::vector<float>, 2> ears;
    int removedTransportSamples = 0;
    int finiteSupportSamples = 0;
    int renderedEqTailSamples = 0;
    juce::String error;
    explicit operator bool() const noexcept { return error.isEmpty() && !ears[0].empty(); }
};
InstalledHeadphoneImpulse renderInstalledHeadphoneImpulse (const SpatialGraphDesign&,
    std::array<int, 2> outputEars, int virtualInput, const std::function<bool()>& cancel = {},
    bool neutralPose = false, bool includeHeadphoneEq = true);
bool exportInstalledHeadphoneFilters (const SpatialGraphDesign&, std::array<int, 2> outputEars,
    bool bypassedAtCapture, const juce::File& newDirectory, juce::String& error,
    const std::function<bool()>& cancel = {}, bool neutralPose = false,
    bool includeHeadphoneEq = true);
// Explicit neutralPose exports the immutable Scene outputs authored at rotation
// and translation (0,0,0). It never samples the live tracking runtime. The strict
// default continues to reject tracked exports for older callers.
// A nonlinear Mono stage (or an active request missing its stage) is always
// rejected before rendering/creating a directory, including neutral-pose exports.
}
