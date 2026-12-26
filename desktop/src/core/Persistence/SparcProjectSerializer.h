#pragma once

#include "Measurements/RoomCorrectionWorkspace.h"

#include <cstdint>

namespace xtc::persistence
{
namespace detail
{
inline constexpr int maximumProjectArchiveEntries = 258;
inline constexpr std::int64_t maximumProjectArchiveEntryBytes =
    64ll * 1024ll * 1024ll;
inline constexpr std::int64_t maximumProjectArchiveTotalBytes =
    512ll * 1024ll * 1024ll;

/** Shared save/load budget accounting. It deliberately operates on byte
    counts so safety-limit regression tests need not allocate huge assets. */
struct ProjectArchiveBudget
{
    bool tryAddEntry (std::int64_t bytes) noexcept
    {
        if (bytes < 0
            || bytes > maximumProjectArchiveEntryBytes
            || entryCount >= maximumProjectArchiveEntries
            || totalBytes > maximumProjectArchiveTotalBytes - bytes)
            return false;

        ++entryCount;
        totalBytes += bytes;
        return true;
    }

    int entryCount = 0;
    std::int64_t totalBytes = 0;
};
} // namespace detail

/** Synchronous, validating persistence for a Room Correction workspace. */
class SparcProjectSerializer
{
  public:
    static bool saveRoomCorrectionWorkspace (const juce::File &target,
                                             const measurements::RoomCorrectionWorkspace::Snapshot &snapshot,
                                             juce::String &error, bool allowOverwrite = false);

    /** Does not modify snapshot if validation fails. */
    static bool loadRoomCorrectionWorkspace (const juce::File &source,
                                             measurements::RoomCorrectionWorkspace::Snapshot &snapshot,
                                             juce::String &error);
};
} // namespace xtc::persistence
