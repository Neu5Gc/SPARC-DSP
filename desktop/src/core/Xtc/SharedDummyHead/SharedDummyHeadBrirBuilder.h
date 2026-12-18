#pragma once

#include "Brir/BrirData.h"
#include "SharedDummyHeadTypes.h"

namespace xtc::shared_dummy_head
{
BuildResult buildSharedDummyHeadBrir (Settings settings);
BuildResult buildSharedDummyHeadBrir (std::shared_ptr<const SofaSource> source, Settings settings);
TimingInfo describeSharedDummyHeadTiming (Settings settings);
TimingInfo describeSharedDummyHeadTiming (std::shared_ptr<const SofaSource> source, Settings settings);
juce::String describeSharedDummyHeadSettings (const Settings& settings);
}
