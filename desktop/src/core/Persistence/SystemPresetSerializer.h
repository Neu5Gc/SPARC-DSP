#pragma once

#include "Measurements/RoomCorrectionWorkspace.h"
#include "Routing/RoutingModel.h"
#include "Routing/PlaybackOutputState.h"
#include "Spatialization/SpatialConfiguration.h"
#include "Xtc/Design/FilterDesignTypes.h"
#include <optional>
#include <atomic>
#include <memory>
#include <utility>

namespace xtc::persistence
{
/** Owns one newly extracted child until its paths enter installed/persisted
    state. Share with every worker reading staged files. Promotion deliberately
    retains the files across snapshot destruction and application restarts. */
class SystemPresetAssetLease final
{
public:
    ~SystemPresetAssetLease();
    void retainForPersistence() noexcept { retained.store (true); }

private:
    friend class SystemPresetSerializer;
    SystemPresetAssetLease (juce::File root, juce::File child)
        : assetRoot (std::move (root)), directory (std::move (child)) {}
    const juce::File assetRoot, directory;
    std::atomic<bool> retained { false };
};

/** One installed static filter, or one ordered tracking bank cell. Coordinates
    and IDs are preserved; settings never substitute for the installed taps. */
struct SystemPresetXtcArtifact
{
    juce::String id;
    double coordinate = 0.0;
    DesignedFilterSet filters;
};

struct SystemPresetXtcState
{
    juce::String mode = "off";
    bool enabled = false;
    double runtimeGainDb = 0.0;
    juce::var settings { new juce::DynamicObject() };
    juce::var provenance { new juce::DynamicObject() };
    std::vector<SystemPresetXtcArtifact> artifacts;
};

struct SystemPresetSnapshot
{
    juce::String name;
    RoutingState routing;
    measurements::RoomCorrectionWorkspace::Snapshot roomCorrection;
    std::optional<measurements::RoomCorrectionWorkspace::Snapshot> appliedRoomCorrection;
    std::optional<measurements::RoomCorrectionWorkspace::Snapshot> verificationRoomCorrection;
    juce::String expectedOutputTopologyIdentifier;
    SystemPresetXtcState xtc;
    std::optional<spatial::SpatialConfiguration> spatial;
    // Authoring state is independent of the exact last-good playback graph.
    std::optional<spatial::SpatialConfiguration> spatialDraft;
    bool resumeSpatialPreparation = false;
    juce::MemoryBlock spatialGraphArchive; // Exact processor graph; root validates/rebinds its configuration.
    juce::File spatialGraphFile; // Load result, within the extracted asset child.
    juce::File xtcMeasurementFile;
    juce::File xtcTrackingMeasurementFile; // Exact source .sparcbrir; root validates its bundle before installation.
    juce::var metadata { new juce::DynamicObject() };
    std::optional<PlaybackOutputState> playbackOutputs;
    std::shared_ptr<SystemPresetAssetLease> extractedAssets; // Present only for staged loads; not serialized.
};

/** Control/worker-thread only. Versioned portable archive with verified binary
    assets; does not design filters or touch the running audio engine. */
class SystemPresetSerializer
{
public:
    enum class AssetLifetime { callerManaged, staged };
    /** Overwrite permission must come from the target selection, before any async work. */
    static bool save (const juce::File& target, const SystemPresetSnapshot&,
                      juce::String& error, bool allowOverwrite = false);

    /** On success, routing/spatial convolution and measurement/graph paths point into a unique child of
        assetDirectory. By default the caller owns that child's lifetime, including
        after snapshot destruction. Staged loads instead share extractedAssets;
        abandoned assets are removed when the last owner retires. Promote before
        releasing a snapshot whose paths have entered installed/persisted state.
        On failure, snapshot is unchanged and no partial asset child remains. */
    static bool load (const juce::File& source, const juce::File& assetDirectory,
                      SystemPresetSnapshot&, juce::String& error,
                      AssetLifetime = AssetLifetime::callerManaged);
};
}
