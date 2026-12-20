// SPDX-License-Identifier: AGPL-3.0-only
#include "OptimizerPrivate.h"

namespace xtc::mimo::native::solver
{
void addTemporal (Quadratic& seat, const Dataset& d, const Model& m, const Problem& problem,
                  int p, int j, const Maps& maps, const Control& control)
{
    // Only this design criterion runs at a reduced rate. Its frequency bins
    // still correspond to the original 48 kHz FFT and sample delays.
    const auto& grid = problem.time;
    const auto& s = m.s;
    const int primary = d.primary[j], stride = problem.timeStride;
    const int length = m.nfft / stride;
    require (grid.f.size() == length / 2 + 1, "Inconsistent temporal objective grid.");
    const auto lowpass = butterworth (s.support_high_hz);
    const CVec analysis = sosResponse ({ lowpass, lowpass }, grid.f);
    const auto spectrum = [&] (int i, int delay)
    {
        CVec v = grid.H[p].col (i).array() * grid.Q.col (i).array() * analysis.array();
        for (int k = 0; k < v.size(); ++k)
            v[k] *= phase (grid.f[k], delay);
        return v;
    };
    const Vec before = irfft (spectrum (primary, m.delay), length);
    const Vec desired = irfft (grid.T[p].col (j).cwiseProduct (analysis), length);
    const double origin = (d.arrivals (p, primary) + m.delay) / stride;
    const double rate = double (sr) / stride;
    Indices early, late;
    double targetEnergy = 0, baselineEnergy = 0;
    for (int t = 0; t < length; ++t)
    {
        const double ms = (t - origin) / rate * 1000;
        if (ms >= s.early_start_ms && ms < s.early_end_ms)
        {
            targetEnergy += desired[t] * desired[t];
            baselineEnergy += before[t] * before[t];
            if (s.early_weight > 0) early.push_back (t);
        }
        if (ms >= s.late_start_ms && ms < s.late_end_ms && s.late_weight > 0)
            late.push_back (t);
    }
    if (early.empty() && late.empty()) return;
    const double energy = std::max ({ targetEnergy, baselineEnergy * 0.01, 1e-20 });
    const double ew = std::sqrt (s.early_weight / energy);
    const double lw = std::sqrt (s.late_weight / energy);
    Vec y (Eigen::Index (early.size() + late.size()));
    int row = 0;
    for (const int t : early) y[row++] = (desired[t] - before[t]) * ew;
    for (const int t : late) y[row++] = -before[t] * lw;

    Mat design (y.size(), seat.rhs.size());
    int col = 0;
    for (int i = 0; i < d.N; ++i)
    {
        const CVec plant = spectrum (i, m.pathDelays (i, j));
        const Mat& map = maps[i]->map;
        for (int k = 0; k < map.cols(); ++k)
        {
            control.check();
            const CVec response = grid.B * map.col (k).cast<C>();
            const Vec v = irfft (response.cwiseProduct (plant), length);
            row = 0;
            for (const int t : early) design (row++, col) = v[t] * ew;
            for (const int t : late) design (row++, col) = v[t] * lw;
            ++col;
        }
    }
    seat.h.noalias() += design.transpose() * design;
    seat.rhs.noalias() += design.transpose() * y;
    seat.constant += y.squaredNorm();
}

Constraint::Constraint (int seatIndex, const Quadratic& q, double bound, const Vec& x)
    : seat (seatIndex), basis (q.h), rhs (basis.vectors.transpose() * q.rhs),
      dual (Vec::Zero (x.size())), constant (q.constant), limit (bound)
{
    z = project (x);
}

Vec Constraint::project (const Vec& point) const
{
    // Project in the orthonormal eigenbasis of the training-seat loss.
    // No regularizer or widening of the requested sublevel set.
    const Vec v = basis.vectors.transpose() * point;
    const auto loss = [&] (const Vec& candidate)
    {
        return (basis.values.array() * candidate.array().square()).sum()
               - 2 * rhs.dot (candidate) + constant;
    };
    if (loss (v) <= limit) return point;
    const auto projected = [&] (double t) -> Vec
    {
        return (v + t * rhs).array() / (1.0 + t * basis.values.array());
    };
    double lo = 0, hi = 1;
    int step = 0;
    while (step < 60 && loss (projected (hi)) > limit)
    {
        hi *= 2;
        ++step;
    }
    require (step < 60, "Seat protection projection has no bounded feasible point.");
    for (int b = 0; b < 40; ++b)
    {
        const double mid = (lo + hi) / 2;
        if (loss (projected (mid)) > limit) lo = mid;
        else hi = mid;
    }
    return basis.vectors * projected (hi);
}
}
