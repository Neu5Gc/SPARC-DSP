#include "AdaptiveStaticFilterRenderer.h"
#include "Xtc/Generation/GeneratorRenderer.h"

namespace xtc::adaptive
{
DesignedFilterSet renderStaticFilterSet (const Design& design)
{
    auto bank = generation::renderBank ({ generation::singlePosition (std::make_shared<Design> (design)) });
    if (bank) return std::move (bank.filters.front());
    DesignedFilterSet rejected;
    rejected.summary = bank.error;
    return rejected;
}
}
