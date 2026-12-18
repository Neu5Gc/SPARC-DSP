#pragma once

#include "GeneratorRenderer.h"

namespace xtc::generation
{
BankResult renderResearchBank (const std::vector<DesignGroup>&, const std::function<bool()>& cancelled);
}
