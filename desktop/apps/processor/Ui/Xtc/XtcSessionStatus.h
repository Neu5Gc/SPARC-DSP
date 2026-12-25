#pragma once

#include "JuceIncludes.h"
#include <cstdint>
#include <optional>

namespace xtc
{
// What the accepted speaker scene does with the XTC filter.
enum class XtcPlayback
{
    notUsed,  // The playback mode has no speaker XTC.
    playing,
    retained, // The scene still plays its previous filter while the new one is prepared.
    muted     // The scene needs a filter that is missing or not taken over yet.
};
// Message-thread presentation snapshot of the existing XTC owner. This is not
// an audio callback snapshot or a new job/installation controller. "Installed"
// means the last committed UI artifact; an in-progress fade retains that artifact
// until its completion is observed by the existing control path.
struct XtcSessionStatus
{
    bool hasInstalledFilters = false;
    bool hasGeneratedProposal = false;
    bool hasDesignInput = false;
    bool preparing = false; // A worker is in flight, including superseded work.
    bool queued = false;    // Latest design or prepared installation is waiting.
    bool transitioning = false;
    bool waitingForBypass = false;
    bool needsUpdate = false; // Existing invalidation flags, not coefficient comparison.
    bool bypassed = true;
    XtcPlayback playback = XtcPlayback::notUsed;
    juce::String mutedReason; // Why it is silent and what to do. Empty unless muted.
    bool trackingMode = false;
    bool restoredArtifacts = false;
    int generatedTrackingCells = 0;
    int installedFilterLength = 0;
    double installedSampleRate = 0.0;
    int installedDesignDelaySamples = 0;
    std::uint64_t draftGeneration = 0;
    std::uint64_t inputRevision = 0;
    std::optional<std::uint64_t> installedGeneration; // Only retained for tracking banks.
    std::optional<std::uint64_t> generatedBankGeneration;
    std::optional<int> installedTrackingCell; // Committed cell, even while bypassed.
    std::optional<int> audibleTrackingCell;   // Empty while XTC/global/test bypass is active.
    std::optional<int> pendingTrackingCell;
    juce::String modeName;           // Selected/draft mode.
    juce::String sourceName;         // Selected source type, not a file basename.
    juce::String installedModeName;  // Never inferred from the selected mode.
    juce::String installedSourceName;
    juce::String stateText;
    juce::String detail;
};
} // namespace xtc
