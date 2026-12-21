// SPDX-License-Identifier: AGPL-3.0-only
#include "FiltersPrivate.h"
#include <Eigen/LU>
#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

namespace xtc::mimo::native
{
namespace
{
Sos peaking (double centre, double q, double gain)
{
    const double a = std::pow (10.0, gain / 40.0);
    const double w = 2 * pi * centre / sr;
    const double alpha = std::sin (w) / (2 * q);
    const double scale = 1 + alpha / a;
    const double mid = -2 * std::cos (w) / scale;
    return { (1 + alpha * a) / scale, mid, (1 - alpha * a) / scale,
             1.0, mid, (1 - alpha / a) / scale };
}

// The three coordinates of each peaking section are log(f), log(Q), gain in dB.
Sections makeSections (const Vec& x)
{
    Sections result;
    for (Eigen::Index j = 0; j < x.size(); j += 3)
        result.push_back (peaking (std::exp (x[j]), std::exp (x[j + 1]), x[j + 2]));
    return result;
}

struct Fit
{
    Vec response;
    Mat jacobian;
};

Fit evaluatePeaks (const Vec& x, const CVec& z)
{
    const double factor = 20.0 / std::log (10.0);
    Fit result { Vec::Zero (z.size()), Mat (z.size(), x.size()) };
    for (Eigen::Index j = 0; j < x.size(); j += 3)
    {
        const double w = 2 * pi * std::exp (x[j]) / sr;
        const double q = std::exp (x[j + 1]);
        const double a = std::pow (10.0, x[j + 2] / 40.0);
        const double alpha = std::sin (w) / (2 * q);
        const double baseDerivative = 2 * w * std::sin (w);
        const double alphaDerivative = w * std::cos (w) / (2 * q);
        const double gainDerivative = std::log (10.0) / 40 * a;
        for (Eigen::Index k = 0; k < z.size(); ++k)
        {
            const C z2 = z[k] * z[k];
            const C base = 1.0 - 2 * std::cos (w) * z[k] + z2;
            const C diff = 1.0 - z2;
            const C numerator = base + alpha * a * diff;
            const C denominator = base + alpha / a * diff;
            result.response[k] += db (std::abs (numerator / denominator));
            const auto derivative = [&] (C dBase, double dAlpha, double dGain)
            {
                const C dn = dBase + (a * dAlpha + alpha * dGain) * diff;
                const C dd = dBase + (dAlpha / a - alpha * dGain / (a * a)) * diff;
                return factor * std::real (dn / numerator - dd / denominator);
            };
            result.jacobian (k, j) = derivative (baseDerivative * z[k], alphaDerivative, 0);
            result.jacobian (k, j + 1) = derivative (0, -alpha, 0);
            result.jacobian (k, j + 2) = derivative (0, 0, gainDerivative);
        }
    }
    require (result.response.allFinite() && result.jacobian.allFinite(),
             "Non-finite direct PEQ response or Jacobian");
    return result;
}

bool withinLimits (const Vec& x, const Vec& frequencies, const Settings& s, double margin)
{
    const CVec response = sosResponse (makeSections (x), frequencies);
    return response.allFinite() && db (response.cwiseAbs().maxCoeff()) <= s.direct_max_boost_db - margin
                                && db (response.cwiseAbs().minCoeff()) >= -s.direct_max_cut_db + margin;
}

double worstSeat (const Vec& response, const Mat& seatErrors,
                  Eigen::Index first, Eigen::Index count)
{
    double worst = 0;
    for (Eigen::Index row = 0; row < seatErrors.rows(); ++row)
    {
        const double loss = (seatErrors.row (row).segment (first, count).transpose()
                           + response.segment (first, count)).squaredNorm() / double (count);
        worst = std::max (worst, loss);
    }
    return worst;
}

Sections refine (const Vec& initial, const Vec& f, const Vec& desired,
                 const Mat& seatErrors, const Vec& full, const Settings& s,
                 Var& report, const Control& control)
{
    report = obj();
    if (initial.size() == 0)
    {
        put (report, "steps", 0);
        return {};
    }
    const auto first = std::lower_bound (f.data(), f.data() + f.size(), s.direct_low_hz);
    const auto end = std::upper_bound (first, f.data() + f.size(), std::min (12000.0, s.direct_high_hz));
    require (first < end, "No direct PEQ evaluation band");
    CVec z (f.size());
    for (Eigen::Index k = 0; k < f.size(); ++k) z[k] = phase (f[k], 1);

    Vec x = initial;
    Fit fit = evaluatePeaks (x, z);
    const double seatLimit = worstSeat (fit.response, seatErrors, first - f.data(), end - first);
    const double initialCost = (fit.response - desired).squaredNorm() / double (f.size());
    double best = initialCost, damping = 0.01;
    int accepted = 0;
    for (int step = 0; step < 35; ++step)
    {
        control.check();
        Mat normal = (fit.jacobian.transpose() * fit.jacobian) / double (f.size());
        for (Eigen::Index j = 0; j < normal.rows(); ++j)
            normal (j, j) += damping * std::max (normal (j, j), 0.01);
        const Vec rhs = -(fit.jacobian.transpose() * (fit.response - desired)) / double (f.size());
        Vec delta = normal.partialPivLu().solve (rhs);
        require (delta.allFinite(), "Direct PEQ step failed");
        for (Eigen::Index j = 0; j < delta.size(); j += 3)
        {
            delta[j] = std::clamp (delta[j], -0.25, 0.25);
            delta[j + 1] = std::clamp (delta[j + 1], -0.4, 0.4);
            delta[j + 2] = std::clamp (delta[j + 2], -2.0, 2.0);
        }
        bool improved = false;
        for (double scale : { 1.0, 0.5, 0.25, 0.125, 0.0625 })
        {
            Vec trial = x + scale * delta;
            Vec checkF (f.size() + trial.size() / 3);
            checkF.head (f.size()) = f;
            for (Eigen::Index j = 0; j < trial.size(); j += 3)
            {
                trial[j] = std::clamp (trial[j], std::log (s.direct_low_hz / 2), std::log (s.direct_high_hz));
                trial[j + 1] = std::clamp (trial[j + 1], std::log (0.3), std::log (8.0));
                trial[j + 2] = std::clamp (trial[j + 2], -12.0, 12.0);
                checkF[f.size() + j / 3] = std::exp (trial[j]);
            }
            Fit next = evaluatePeaks (trial, z);
            const double cost = (next.response - desired).squaredNorm() / double (f.size());
            if (cost >= best - 1e-9
                || worstSeat (next.response, seatErrors, first - f.data(), end - first) > seatLimit + 1e-8
                || ! withinLimits (trial, checkF, s, 0.01)) continue;
            x = std::move (trial);
            fit = std::move (next);
            best = cost;
            ++accepted;
            damping = std::max (damping / 2, 1e-6);
            improved = true;
            break;
        }
        if (! improved) damping *= 8;
        if (damping > 1e6 || delta.cwiseAbs().maxCoeff() < 1e-5) break;
    }

    // Peaks between the optimization bins can violate the aggregate limits.
    // Fall back to the original greedy design without adding any makeup gain.
    control.check();
    const bool fallback = ! withinLimits (x, full, s, 0);
    put (report, "steps", accepted);
    put (report, "initial_gain_fit_mse_db2", initialCost);
    put (report, "final_gain_fit_mse_db2", fallback ? initialCost : best);
    put (report, "full_grid_seed_fallback", fallback);
    put (report, "worst_train_seed_mse_db2", seatLimit);
    return makeSections (fallback ? initial : x);
}
} // namespace

Sections fitEqualizer (const Vec& f, const Vec& desired, const Mat& seatErrors,
                       const Vec& fullFrequencies, const Settings& s, Var& report,
                       const Control& control)
{
    Sections sections;
    Vec parameters (3 * s.direct_iir_sections);
    Vec achieved = Vec::Zero (f.size());
    for (int j = 0; j < s.direct_iir_sections; ++j)
    {
        control.check();
        const Vec residual = desired - achieved;
        Eigen::Index centre = -1;
        for (Eigen::Index k = 0; k < f.size(); ++k)
        {
            if (f[k] < s.direct_low_hz / 2 || f[k] > s.direct_high_hz) continue;
            if (centre < 0 || std::abs (residual[k]) > std::abs (residual[centre]))
                centre = k;
        }
        require (centre >= 0, "No direct PEQ candidates");
        const double gain = std::clamp (residual[centre], -6.0, 6.0);
        double bestCost = std::numeric_limits<double>::infinity();
        Sos best {};
        double bestQ = 0;
        Vec bestResponse;
        for (const double q : { 0.5, 1.0, 2.0, 4.0 })
        {
            const Sos section = peaking (f[centre], q, gain);
            const CVec response = sosResponse ({ section }, f);
            Vec trial = achieved;
            for (Eigen::Index k = 0; k < f.size(); ++k)
                trial[k] += db (std::abs (response[k]));
            const double cost = (trial - desired).squaredNorm() / double (f.size());
            if (cost < bestCost)
            {
                bestCost = cost;
                best = section;
                bestQ = q;
                bestResponse = std::move (trial);
            }
        }
        if (residual.squaredNorm() / double (f.size()) <= bestCost) break;
        sections.push_back (best);
        achieved = std::move (bestResponse);
        parameters[3 * j] = std::log (f[centre]);
        parameters[3 * j + 1] = std::log (bestQ);
        parameters[3 * j + 2] = gain;
    }
    if (! s.direct_peq_refine) return sections;

    const Vec initial = parameters.head (3 * Eigen::Index (sections.size()));
    return refine (initial, f, desired, seatErrors, fullFrequencies, s, report, control);
}
} // namespace xtc::mimo::native
