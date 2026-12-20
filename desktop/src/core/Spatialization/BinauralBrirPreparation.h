// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "BrirSourcePreparation.h"

namespace xtc::spatial
{
// Worker only. Receives the same retained, preprocessed responses as the renderer.
BrirSourcePreparationResult prepareBinauralBrirs(BrirSourcePreparationResult,
                                                const std::function<bool()>&);
}
