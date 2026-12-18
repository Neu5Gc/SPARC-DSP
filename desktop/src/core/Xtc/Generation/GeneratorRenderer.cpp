#include "GeneratorRenderer.h"
#include "Xtc/Unavailable.h"

namespace xtc::generation
{
DesignGroup singlePosition (std::shared_ptr<adaptive::Design> design)
{
    DesignGroup group;
    group.centre = design;
    group.positions.push_back (std::move (design));
    group.weights.push_back (1.0);
    group.coordinates.push_back (0.0);
    return group;
}

BankResult renderBank (const std::vector<DesignGroup>&, const std::function<bool()>&,
                       const RenderDelayPolicy&)
{
    return { {}, xtcUnavailable };
}

bool alignSharedNeighbourhoodOrigins (std::vector<DesignGroup>&, juce::String& error)
{
    error = xtcUnavailable;
    return false;
}

bool addSharedNeighbourhood (DesignGroup&, const shared_dummy_head::Settings&,
                             const shared_dummy_head::TrackingSettings&, double, juce::String& error)
{
    error = xtcUnavailable;
    return false;
}
}
