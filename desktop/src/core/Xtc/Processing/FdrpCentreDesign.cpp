#include "FdrpCentreDesign.h"

namespace xtc
{
bool isFdrpCentrePlaybackSupported (const DesignedFilterSet& filters) noexcept
{
    return filters.effectiveGenerator == filters.generatorSettings.kind
        && generation::publicStereoSupported (filters.generatorSettings);
}
}
