#pragma once
#include "RoutingModel.h"

namespace xtc
{
struct RewEqImportResult
{
    bool success = false;
    juce::String error;
    ChannelDspConfig config;
    int importedBandCount = 0;
    bool importedPreamp = false;
};

// Common REW Generic / Equalizer APO text. Unsupported commands and malformed
// filters reject the entire input. No filter is silently dropped or truncated.
RewEqImportResult importRewEqText (const juce::String& text);
RewEqImportResult importRewEqFile (const juce::File& file);
// Exports preamp and every enabled/disabled PEQ band, not TR or channel delay.
juce::String exportPeqText (const ChannelDspConfig& config);
} // namespace xtc
