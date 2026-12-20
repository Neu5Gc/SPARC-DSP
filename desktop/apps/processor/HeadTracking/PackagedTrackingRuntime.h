// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "JuceIncludes.h"
#include <functional>

namespace xtc::head_tracking
{
juce::File trackingRuntimeRoot();
bool verifyPackagedTrackingRuntime (const juce::File&, juce::String& error);

// Worker only. The UI initiates installation explicitly. Startup never downloads.
namespace installer
{
using Stop = std::function<bool()>;
using Progress = std::function<void(int)>;
using Fetch = std::function<bool(const juce::String&, const juce::File&, juce::int64,
                                 const Stop&, const Progress&)>;
bool fetchReleaseAsset (const juce::String&, const juce::File&, juce::int64,
                        const Stop&, const Progress&);
juce::Result install (const juce::File& destination, const Stop&, const Progress&,
                      const Fetch& = fetchReleaseAsset);
}
}
