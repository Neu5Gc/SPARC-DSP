#pragma once
#include "Xtc/Design/FilterDesignTypes.h"

namespace xtc
{
// AudioEngine and StaticStftProcessor also consult this check for restored FIRs.
bool isFdrpCentrePlaybackSupported (const DesignedFilterSet&) noexcept;
}
