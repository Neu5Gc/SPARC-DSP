#pragma once
#include <functional>
#include "GeneratorMath.h"
#include "Xtc/Adaptive/AdaptiveStaticFilterRenderer.h"
#include "Xtc/SharedDummyHead/SharedTrackingModel.h"

namespace xtc::generation
{
// One measured point per filter. Multiple tracking points form a bank
// of independent groups with a shared scale, frequency grid and delay.
struct DesignGroup
{
    std::shared_ptr<adaptive::Design> centre;
    std::vector<std::shared_ptr<adaptive::Design>> positions;
    std::vector<double> weights;
    std::vector<double> coordinates;
    double sharedGuardSamples=-1.0;
    std::vector<std::shared_ptr<BrirData>> unconditionedPositions;
};
struct BankResult
{
    std::vector<DesignedFilterSet> filters;
    juce::String error;
    explicit operator bool() const noexcept { return error.isEmpty() && !filters.empty(); }
};
struct RenderDelayPolicy
{
    int maximumSamples = 1920;
    bool automatic = true;
    int minimumSamples = 0;
};
BankResult renderBank (const std::vector<DesignGroup>&, const std::function<bool()>& cancelled = {},
                       const RenderDelayPolicy& = {});
bool alignSharedNeighbourhoodOrigins(std::vector<DesignGroup>&, juce::String& error);
DesignGroup singlePosition (std::shared_ptr<adaptive::Design>);
bool addSharedNeighbourhood (DesignGroup&, const shared_dummy_head::Settings&,
    const shared_dummy_head::TrackingSettings&, double centreCoordinate, juce::String& error);
} // namespace xtc::generation
