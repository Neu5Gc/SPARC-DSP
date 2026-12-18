#include "AdaptiveStaticFilterRenderer.h"
#include "Xtc/Unavailable.h"

namespace xtc::adaptive
{
DesignedFilterSet renderStaticFilterSet (const Design&)
{
    DesignedFilterSet rejected;
    rejected.summary = xtcUnavailable;
    return rejected;
}
}
