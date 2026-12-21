// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "Design.h"
#include <algorithm>
#include <chrono>
#include <cmath>

namespace xtc::mimo::native::solver
{
using Clock = std::chrono::steady_clock;
inline double elapsed (Clock::time_point start)
{
    return std::chrono::duration<double> (Clock::now() - start).count();
}

// Whiten a real coefficient vector using the complex path response. The
// effort penalty remains in physical units, separate from the normalized cap.
struct Whitening
{
    Mat map, effort;
    double condition = 0.0, error = 0.0;
};
using Maps = std::vector<const Whitening*>;
struct Quadratic
{
    Mat h;
    Vec rhs;
    double constant = 0.0;
    double loss (const Vec& x) const
    {
        return std::max (x.dot (h * x) - 2 * rhs.dot (x) + constant, 0.0);
    }
};

struct Spectrum
{
    Vec values;
    Mat vectors;
    explicit Spectrum (const Mat&);
};

struct Constraint
{
    int seat;
    Spectrum basis;
    Vec rhs, z, dual;
    double constant, limit;
    Constraint (int seatIndex, const Quadratic&, double bound, const Vec& x);
    Vec project (const Vec&) const;
};

void addTemporal (Quadratic&, const Dataset&, const Model&, const Problem&,
                  int p, int j, const Maps&, const Control&);
void refine (const Dataset&, Model&, const Problem&, Mat& coefficients, const Control&);
}
