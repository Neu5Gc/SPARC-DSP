#pragma once

#include "MeasurementResultSet.h"

#include <optional>

namespace xtc::measurements
{
struct MeasurementSetExportMetadata
{
    // Zero-based SPARC hardware output index. Negative means no timing reference.
    int timingReferenceOutputIndex = -1;
    // Entered acoustic distance for timingReferenceOutputIndex, in metres.
    std::optional<double> timingReferenceDistanceMetres;
};

class MeasurementSetExporter
{
public:
    /** Writes selected paths as 32-bit IEEE-float WAV and a matching v2 JSON sidecar. */
    static bool exportSelected (const MeasurementResultSet&,
                                const juce::File& wavTarget,
                                juce::String& error,
                                MeasurementSetExportMetadata metadata = {});
};
} // namespace xtc::measurements
