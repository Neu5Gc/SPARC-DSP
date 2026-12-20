#pragma once
#include "SpatialGraph.h"
#include "Measurements/RoomCorrectionWorkspace.h"

namespace xtc::spatial
{
enum class IrExportStage
{
    installedHeadphone, renderedBrir, rawAttachments, timePrepared,
    sourceMimo, preparedSource, preparedBrir, roomMeasurements, appliedRoomFilters
};
struct IrExportSnapshot
{
    std::shared_ptr<const SpatialGraph> graph;
    bool spatialEnabled = false;
    std::optional<measurements::RoomCorrectionWorkspace::Snapshot> room;
    std::optional<measurements::RoomCorrectionWorkspace::Snapshot> appliedRoom;
    juce::String appliedRoomRevision;
    // UI catalogue hints avoid copying complete measurement arrays on activation.
    // Worker export still requires the owning optional snapshots above.
    bool roomMeasurementsAvailable = false, appliedRoomAvailable = false;
};
struct IrExportChoice
{
    IrExportStage stage;
    juce::String title, description, unavailable;
    bool available() const noexcept { return unavailable.isEmpty(); }
};
// Control-thread catalogue: no file I/O, DSP, source verification or large copies.
std::vector<IrExportChoice> irExportChoices(const IrExportSnapshot&);
// Worker-only. Snapshot owns the accepted graph; no live pose, runtime history,
// draft controls or device state are modified. A new directory is mandatory.
bool exportIrSnapshot(const IrExportSnapshot&, IrExportStage, const juce::File& newDirectory,
                      juce::String& error, const std::function<bool()>& cancel = {});
}
