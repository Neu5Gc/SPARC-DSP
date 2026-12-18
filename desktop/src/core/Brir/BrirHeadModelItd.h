#pragma once
#include "BrirData.h"

namespace xtc
{
// Offline, immutable-source post-measurement timing correction. ITD signs are
// FLR-FLL and FRL-FRR. This is direct-arrival peak timing, not phase equalisation.
struct HeadModelItdReport
{
    bool applied = false;
    bool estimatesAvailable = false;
    std::array<double, 2> beforeUs {}, targetUs {}, afterUs {}, shiftSamples {};
    juce::String reason;
    juce::String describe() const;
};

struct HeadModelItdResult
{
    std::shared_ptr<BrirData> measurement;
    HeadModelItdReport report;
};

// Reference must be the freshly generated audited Geometry+5128 model, never
// an arbitrary loaded/measured BRIR: its known free-field precursor is not a
// room-reflection confidence fault. Peak selection stays identical.
HeadModelItdResult correctBrirItdToHeadModel (const BrirData& source,
                                             const BrirData& reference);
} // namespace xtc
