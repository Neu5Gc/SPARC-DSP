#pragma once
#include "FilterDesignTypes.h"

namespace xtc
{
// Reject requests before any file access.
bool exportXtcFilterWav (const juce::File&, const DesignedFilterSet&, juce::String& error);
}
