#include "ResearchGenerator.h"
#include "Xtc/Unavailable.h"

namespace xtc::generation
{
BankResult renderResearchBank (const std::vector<DesignGroup>&, const std::function<bool()>&)
{
    return { {}, xtcUnavailable };
}
}
