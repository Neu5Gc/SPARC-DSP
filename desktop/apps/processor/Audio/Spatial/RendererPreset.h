#pragma once
#include "Spatialization/SpatialConfiguration.h"
#include <functional>

namespace xtc::spatial
{
// Offline package boundary. Loading/hash/PCM validation belongs to a worker.
struct RendererPreset
{
    juce::String id, label, description;
    std::vector<BrirAssignment> responses;
    int taps = 0;
};
struct RendererPackage
{
    juce::File manifest;
    juce::String hash, title, provenance, error;
    std::vector<RendererPreset> presets;
    explicit operator bool() const { return error.isEmpty() && !presets.empty(); }
};
RendererPackage loadRendererPackage(const juce::File&, const std::function<bool()>& cancelled = {});

enum class RendererInput { existing = 1, stereoBed = 2, monoObject = 3 };
// Pure, transactional draft transform. No device, state-store or audio access.
// Fixed BED / static object only; movement remains in the research Scene path.
bool configureRendererPreset(const SpatialConfiguration& original, const RendererPreset&,
    RendererInput, const std::string& objectDirection, bool retainHeadphoneEq,
    SpatialConfiguration& result, juce::String& error);
}
