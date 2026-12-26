#pragma once

#include "SharedDummyHeadTypes.h"

namespace xtc::shared_dummy_head
{
LoadResult loadBuiltInSofaSource();
LoadResult loadBuiltInSofaSource (const juce::File& executableDirectory, const juce::File& workingDirectory);
}
