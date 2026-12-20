// SPDX-License-Identifier: AGPL-3.0-only
#include "OptimizerPrivate.h"
#include <Eigen/LU>
#include <limits>

namespace xtc::mimo::native::solver
{
namespace
{
struct Fit
{
    const Settings& settings;
    const Vec& weights;
    double margin, phaseLimit;
    Mat stopGram;
    CMat basis; // in-band response of whitened primary coordinates
    CMat fixed, plant; // per-seat target-relative response and primary contribution
    Vec magnitudeBounds;

    struct Evaluation
    {
        double loss = 0, stationarity = 0;
        Vec gradient, constraints;
        Mat hessian;
    };

    Evaluation evaluate (const Vec& x, const Vec& multipliers, double rho, bool derivatives) const
    {
        // Each PH-R multiplier enforces an RMS bound for one seat and
        // quantity. Trial steps must see exactly the same augmented objective.
        Evaluation e;
        const int seats = int (weights.size()), count = int (basis.rows());
        const double magScale = 20 / std::log (10.0) / settings.max_magnitude_rms_db;
        e.constraints.resize (2 * seats);
        const Vec stop = stopGram * x;
        e.loss = 0.5 * (settings.regularization * x.squaredNorm() + x.dot (stop));
        const CVec own = basis * x.cast<C>();
        const Vec penalty = settings.regularization * x + stop;
        Vec acoustic;
        Mat jm, jp;
        if (derivatives)
        {
            e.gradient = penalty;
            acoustic = Vec::Zero (x.size());
            e.hessian = stopGram;
            e.hessian.diagonal().array() += settings.regularization;
            jm.resize (count, x.size());
            jp.resize (count, x.size());
        }
        Vec mag (count), angle (count);
        for (int seat = 0; seat < seats; ++seat)
        {
            const double w = std::sqrt (weights[seat] / count);
            for (int b = 0; b < count; ++b)
            {
                const C z = fixed (b, seat) + plant (b, seat) * own[b];
                const double magnitude = std::abs (z);
                mag[b] = w * magScale * std::log (std::max (magnitude, 1e-12));
                angle[b] = w * std::arg (z) / phaseLimit;
                if (derivatives)
                {
                    const C ratio = plant (b, seat) / (magnitude > 1e-12 ? z : C (1e-12, 0));
                    // d/dx log |z| = Re(z'/z), d/dx arg z = Im(z'/z).
                    const auto row = basis.row (b) * ratio;
                    jm.row (b) = (w * magScale) * row.real();
                    jp.row (b) = (w / phaseLimit) * row.imag();
                }
            }
            for (int kind = 0; kind < 2; ++kind)
            {
                const int k = kind * seats + seat;
                const auto& residual = kind == 0 ? mag : angle;
                const double bound = kind == 0 ? magnitudeBounds[seat] * margin / settings.max_magnitude_rms_db : margin;
                const double norm = weights[seat] * bound * bound;
                const double energy = residual.squaredNorm();
                const double violation = energy / norm - 1.0;
                e.constraints[k] = violation;
                const double active = std::max (0.0, multipliers[k] + rho * violation);
                e.loss += 0.5 * (energy + (active*active - multipliers[k]*multipliers[k]) / rho);
                if (!derivatives) continue;
                const auto& jac = kind == 0 ? jm : jp;
                const Vec g = jac.transpose() * residual;
                acoustic += g;
                e.gradient += g;
                const Mat gram = jac.transpose() * jac;
                e.hessian += gram;
                if (active > 0)
                {
                    const Vec dg = (2 / norm) * g;
                    e.gradient += active * dg;
                    e.hessian += (2 * active / norm) * gram;
                    e.hessian.noalias() += rho * dg * dg.transpose();
                }
            }
        }
        if (derivatives)
        {
            const double scale = std::max ({ 1.0, acoustic.cwiseAbs().maxCoeff(), penalty.cwiseAbs().maxCoeff() });
            e.stationarity = e.gradient.cwiseAbs().maxCoeff() / scale;
            require (std::isfinite (e.loss) && e.gradient.allFinite() && e.hessian.allFinite()
                     && e.constraints.allFinite() && std::isfinite (e.stationarity), "Non-finite acoustic objective.");
        }
        return e;
    }

    double score (const CMat& relative) const
    {
        double worst = 0;
        for (int seat = 0; seat < relative.cols(); ++seat)
        {
            double magnitude = 0, angle = 0;
            for (int b = 0; b < relative.rows(); ++b)
            {
                const C z = relative (b, seat);
                const double level = db (std::abs (z));
                magnitude += level * level;
                angle += std::arg (z) * std::arg (z);
            }
            const double count = double (relative.rows());
            worst = std::max ({ worst, std::sqrt (magnitude / count) / magnitudeBounds[seat],
                                std::sqrt (angle / count) / phaseLimit });
        }
        return worst;
    }
};

struct Result
{
    Vec x;
    Fit::Evaluation evaluation;
    double initial = 0, rho = 10.0, excess = 0, complementarity = 0;
    int iterations = 0, outer = 0;
    bool converged = false;
    String reason = "acoustic feasibility not established";
};

Result minimize (const Fit& fit, Vec seed, const Control& control)
{
    Result result;
    const auto& s = fit.settings;
    Vec multipliers = Vec::Zero (2 * fit.weights.size());
    auto& x = result.x;
    auto& rho = result.rho;
    x = std::move (seed);
    const auto loss = [&] (const Vec& value)
    {
        return fit.evaluate (value, multipliers, rho, false).loss;
    };
    if (loss (Vec::Zero (x.size())) < loss (x)) x.setZero();
    result.initial = loss (x);
    double previous = std::numeric_limits<double>::infinity();
    auto& e = result.evaluation;
    const auto refresh = [&]
    {
        e = fit.evaluate (x, multipliers, rho, true);
        result.excess = std::max (0.0, e.constraints.maxCoeff());
        result.complementarity = multipliers.cwiseProduct (e.constraints).cwiseAbs().maxCoeff();
        return std::max ({ e.stationarity, result.excess, result.complementarity }) <= s.solver_tolerance;
    };
    while (result.iterations < s.iterations && result.outer < 8)
    {
        ++result.outer;
        for (int i = 0; i < 100 && result.iterations < s.iterations; ++i)
        {
            control.check();
            ++result.iterations;
            e = fit.evaluate (x, multipliers, rho, true);
            if (e.stationarity <= s.solver_tolerance) break;
            const Vec step = e.hessian.partialPivLu().solve (-e.gradient);
            const double slope = e.gradient.dot (step);
            bool accepted = false;
            double alpha = 1.0;
            for (int line = 0; line < 32; ++line)
            {
                control.check();
                const Vec trial = x + alpha * step;
                const double trialLoss = loss (trial);
                if (std::isfinite (trialLoss) && trialLoss <= e.loss + 1e-4 * alpha * slope)
                {
                    x = trial;
                    accepted = true;
                    break;
                }
                alpha *= 0.5;
            }
            if (!accepted)
            {
                result.reason = "line search retained previous candidate";
                break;
            }
        }
        if (refresh())
        {
            result.converged = true;
            result.reason = "feasibility, complementarity and gradient stationarity";
            break;
        }
        multipliers = (multipliers + rho * e.constraints).cwiseMax (0.0);
        if (result.excess > 0.5 * previous) rho = std::min (1e6, rho * 10);
        previous = result.excess;
    }
    // The final penalty/multiplier update may have changed stationarity.
    result.converged = refresh() && result.converged;
    return result;
}

Var report (int j, const Fit& fit, const Result& result, double before, double after, bool selected)
{
    auto entry = obj();
    put (entry, "input", j);
    put (entry, "converged", result.converged);
    put (entry, "selected", selected);
    put (entry, "iterations", result.iterations);
    put (entry, "stationarity_scaled", result.evaluation.stationarity);
    put (entry, "initial_objective", result.initial);
    put (entry, "objective", result.evaluation.loss);
    put (entry, "reason", result.reason);
    put (entry, "acoustic_relative_excess", result.excess);
    put (entry, "complementarity", result.complementarity);
    put (entry, "outer_iterations", result.outer);
    put (entry, "final_penalty", result.rho);
    const auto& violations = result.evaluation.constraints;
    juce::Array<Var> magnitude, limits, phaseRms;
    const int count = int (fit.weights.size());
    for (int seat = 0; seat < count; ++seat)
    {
        const double bound = fit.magnitudeBounds[seat];
        magnitude.add (std::sqrt (std::max (0.0, 1 + violations[seat])) * bound * fit.margin);
        limits.add (bound);
        phaseRms.add (std::sqrt (std::max (0.0, 1 + violations[seat + count]))
                      * fit.settings.max_phase_rms_deg * fit.margin);
    }
    put (entry, "magnitude_rms_db", magnitude);
    put (entry, "training_magnitude_limits_db", limits);
    put (entry, "phase_rms_deg", phaseRms);
    put (entry, "training_gate_ratio_before", before);
    put (entry, "training_gate_ratio_after", after);
    put (entry, "rank", int (fit.basis.cols()));
    return entry;
}
}

void refine (const Dataset& d, Model& model, const Problem& problem, Mat& coefficients,
             const Control& control)
{
    const auto started = Clock::now();
    const auto& grid = problem.dense;
    const auto& s = model.s;
    const int first = int ((grid.f.array() < s.correction_low_hz).count());
    const int count = int ((grid.f.array() <= 0.65 * s.support_high_hz).count()) - first;
    if (count <= 0) return;
    const int seats = int (d.train.size());
    const double margin = 0.9999 / std::sqrt (1 + s.solver_tolerance);
    const double phaseLimit = s.max_phase_rms_deg * pi / 180.0;
    Vec stopWeight (grid.f.size());
    for (int k = 0; k < grid.f.size(); ++k)
    {
        const double f = grid.f[k];
        const double blend = std::clamp (std::log (s.support_high_hz / std::max (f, 0.1)) / std::log (1/0.65), 0.0, 1.0)
                             * std::clamp ((f - s.correction_low_hz/2) / (s.correction_low_hz/2), 0.0, 1.0);
        stopWeight[k] = 0.3 * (1 - blend) / std::sqrt (double (grid.f.size()));
    }
    juce::Array<Var> reports;
    auto& stats = model.stats;
    int selectedCount = 0, iterations = 0;
    double worst = 0;
    const auto bandBasis = grid.B.middleRows (first, count);
    for (int j = 0; j < d.K; ++j)
    {
        control.report ("Source acoustic refinement " + String (j+1) + "/" + String (d.K));
        const int primary = d.primary[j], path = primary*d.K+j;
        const CMat effort = grid.B.array().colwise() * grid.Q.col (primary).array();
        const Spectrum spectrum ((effort.adjoint() * effort).real() / double (grid.f.size()));
        const double threshold = std::max (1e-18, spectrum.values.maxCoeff() * 1e-9);
        const int rank = int ((spectrum.values.array() > threshold).count());
        if (rank == 0)
        {
            auto entry = obj();
            put (entry, "input", j);
            put (entry, "converged", false);
            put (entry, "reason", "empty effort rank");
            reports.add (entry);
            continue;
        }
        const Vec roots = spectrum.values.tail (rank).cwiseSqrt();
        const auto directions = spectrum.vectors.rightCols (rank);
        const Mat mapping = directions * roots.cwiseInverse().asDiagonal();
        const Vec seed = roots.cwiseProduct (directions.transpose() * coefficients.row (path).transpose());
        Fit fit { s, problem.weights, margin, phaseLimit, {}, {}, {}, {}, {} };
        fit.basis = bandBasis * mapping.cast<C>();
        const CMat stopped = effort.array().colwise() * stopWeight.cast<C>().array();
        const CMat stop = stopped * mapping.cast<C>();
        fit.stopGram = (stop.adjoint() * stop).real();
        fit.magnitudeBounds.resize (seats);
        fit.fixed.resize (count, seats);
        fit.plant.resize (count, seats);
        // Keep all off-diagonal responses fixed. Only the primary correction
        // is removed from the baseline and parameterized by the fit.
        CMat old (count, d.N);
        for (int i = 0; i < d.N; ++i)
        {
            const CVec correction = bandBasis * coefficients.row (i*d.K+j).transpose().cast<C>();
            for (int b = 0; b < count; ++b)
            {
                const int k = b + first;
                old (b, i) = correction[b] * grid.Q (k, i) * phase (grid.f[k], model.pathDelays (i,j));
                if (i == primary)
                    old (b, i) += grid.Q (k, i) * phase (grid.f[k], model.delay);
            }
        }
        const CVec original = bandBasis * coefficients.row (path).transpose().cast<C>();
        CMat previous (count, seats);
        for (int seat = 0; seat < seats; ++seat)
        {
            control.check();
            const int p = d.train[seat];
            double energy = 0;
            for (int b = 0; b < count; ++b)
            {
                const int k = b + first;
                const C target = grid.T[p] (k, j);
                const C h = grid.H[p] (k, primary);
                const C own = h * grid.Q (k, primary) * phase (grid.f[k], model.pathDelays (primary,j));
                const C output = (grid.H[p].row (k).array() * old.row (b).array()).sum();
                previous (b, seat) = output / target;
                fit.fixed (b, seat) = (output - own * original[b]) / target;
                fit.plant (b, seat) = own / target;
                const double level = db (std::abs (h * phase (grid.f[k], model.delay) / target));
                energy += level * level;
            }
            fit.magnitudeBounds[seat] = std::max (1e-12, std::min (s.max_magnitude_rms_db,
                std::sqrt (energy / count) + s.max_position_worsening_db));
        }
        const Result result = minimize (fit, seed, control);
        const Vec candidate = mapping * result.x;
        const CVec own = bandBasis * candidate.cast<C>();
        const CMat updated = fit.fixed.array() + (fit.plant.array().colwise() * own.array());
        const double before = fit.score (previous), after = fit.score (updated);
        const bool use = result.converged && bool (stats["converged"]) && candidate.allFinite()
                         && updated.allFinite() && after <= 1.0 && after < before;
        if (use)
        {
            coefficients.row (path) = candidate.transpose();
            ++selectedCount;
            worst = std::max (worst, result.evaluation.stationarity);
        }
        iterations += result.iterations;
        reports.add (report (j, fit, result, before, after, use));
    }
    if (selectedCount > 0)
    {
        // Snapshot before adding the nonlinear report. juce::var copies
        // DynamicObjects by reference, which would otherwise create a cycle.
        const auto initial = stats.clone();
        put (stats, "initial_linear_admm", initial);
        put (stats, "selected_solver", "source acoustic Gauss-Newton / retained linear ADMM columns");
        put (stats, "history_scope", "initial linear ADMM; nonlinear convergence is recorded per source column");
        put (stats, "iterations", int (initial["iterations"]) + iterations);
        if (selectedCount != d.K)
            worst = std::max (worst, double (initial["stationarity_relative"]));
        put (stats, "stationarity_relative", worst);
        // Selection requires convergence of both the seed and the refined column.
    }
    auto info = obj();
    put (info, "method", "fixed full-matrix helpers + primary causal acoustic RMS constraints / PH-R augmented Lagrangian / Gauss-Newton Armijo");
    put (info, "training_only", true);
    put (info, "reference_delay_unchanged", true);
    put (info, "regularization", s.regularization);
    put (info, "helpers_preserved", true);
    put (info, "constraint_planning_margin", margin);
    put (info, "outside_band_identity_weight", 0.3);
    put (info, "stationarity_tolerance", s.solver_tolerance);
    put (info, "elapsed_seconds", elapsed (started));
    put (info, "columns", reports);
    put (stats, "source_acoustic_refinement", info);
}
}
