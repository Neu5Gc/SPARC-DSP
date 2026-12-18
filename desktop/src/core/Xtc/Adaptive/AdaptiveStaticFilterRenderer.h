#pragma once
#include "AdaptiveXtcTypes.h"
#include "Xtc/Design/FilterDesignTypes.h"

namespace xtc::adaptive
{
// Kept for legacy consumers that represent failure with an invalid set.
DesignedFilterSet renderStaticFilterSet (const Design&);
}
