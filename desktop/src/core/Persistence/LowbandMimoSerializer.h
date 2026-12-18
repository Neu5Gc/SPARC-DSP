#pragma once

#include "Routing/LowbandMimoCorrection.h"
#include <juce_core/juce_core.h>

namespace xtc
{
// .sparcmimo: 56-byte LE header, bounded UTF8 JSON, bounded typed binary payload.
// Header: SPMIMO01, u32 version1, u32 metadataBytes, u64 payloadBytes, SHA256
// of header[0:24] + metadata + payload. Decode/hash the same bytes, off callback.
// Parsing succeeds for diagnostic_rejected inspection; ordinary runtime prepare
// independently rejects ineligible status. Failure leaves the old result intact.
bool decodeLowbandMimoArtifact (const void* bytes, std::size_t length,
                               std::shared_ptr<const LowbandMimoArtifact>& result,
                               juce::String& error);
bool loadLowbandMimoArtifact (const juce::File&,
                             std::shared_ptr<const LowbandMimoArtifact>& result,
                             juce::String& error);
} // namespace xtc
