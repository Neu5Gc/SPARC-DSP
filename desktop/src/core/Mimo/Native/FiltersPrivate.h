// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "Design.h"

namespace xtc::mimo::native
{
// Shared by training and independent evaluation. Smoothing is training-only.
Vec directWindowDb (const Dataset&, int p, int i, const Indices& bins, int nfft);

Sections fitEqualizer (const Vec& f, const Vec& desired, const Mat& seatErrors,
                       const Vec& fullFrequencies, const Settings&, Var& report,
                       const Control&);
}
