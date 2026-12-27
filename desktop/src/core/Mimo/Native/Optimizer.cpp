// SPDX-License-Identifier: AGPL-3.0-only
#include "OptimizerPrivate.h"
#include <Eigen/Eigenvalues>
#include <limits>

namespace xtc::mimo::native::solver
{
Spectrum::Spectrum (const Mat& h)
{
    require (h.allFinite(), "Non-finite solver matrix.");
    Eigen::SelfAdjointEigenSolver<Mat> eigen (h);
    require (eigen.info() == Eigen::Success, "MIMO symmetric eigensolver failed.");
    vectors = eigen.eigenvectors();
    values = eigen.eigenvalues().cwiseMax (0.0);
}

namespace
{
struct Column
{
    Maps maps;
    Indices offsets { 0 };
    Vec rhs, x;
    std::vector<Quadratic> seats;
    std::vector<Constraint> constraints;
    Mat vectors;
    Vec values;
};

Mat realGram (const CMat& a)
{
    // Real unknowns share both the real and imaginary residuals.
    Mat h = a.real().transpose() * a.real();
    h.noalias() += a.imag().transpose() * a.imag();
    return h;
}

Whitening whiten (const CMat& physical, const Vec& caps)
{
    CMat normalized = physical;
    normalized.array().colwise() /= caps.cast<C>().array();
    const double count = double (physical.rows());
    const Mat gram = realGram (normalized) / count;
    const Spectrum eig (gram);
    const double threshold = std::max (1e-18, eig.values.maxCoeff() * 1e-9);
    const int rank = int ((eig.values.array() > threshold).count());
    require (rank > 0, "MIMO path has zero effective rank.");
    Whitening w;
    w.map = eig.vectors.rightCols (rank) * eig.values.tail (rank).array().rsqrt().matrix().asDiagonal();
    w.effort = w.map.transpose() * (realGram (physical) / count) * w.map;
    w.condition = eig.values.maxCoeff() / eig.values.tail (rank).minCoeff();
    w.error = (w.map.transpose() * gram * w.map - Mat::Identity (rank, rank)).cwiseAbs().maxCoeff();
    return w;
}

CVec delayed (const Grid& g, int i, int delay)
{
    CVec v = g.Q.col (i);
    if (delay != 0)
        for (int k = 0; k < v.size(); ++k)
            v[k] *= phase (g.f[k], delay);
    return v;
}

CMat mappedBasis (const Grid& g, const Model& m, int j, const Maps& maps)
{
    int size = 0;
    for (const auto* w : maps) size += int (w->map.cols());
    CMat design (g.f.size(), size);
    int offset = 0;
    for (int i = 0; i < int (maps.size()); ++i)
    {
        const Mat& map = maps[i]->map;
        auto block = design.middleCols (offset, map.cols());
        block.noalias() = g.B * map.cast<C>();
        block.array().colwise() *= delayed (g, i, m.pathDelays (i, j)).array();
        offset += int (map.cols());
    }
    return design;
}

Quadratic makeSeat (const Dataset& d, const Model& m, const Problem& problem, int p, int j,
                    const Maps& maps, const CMat& mapped, const Control& control)
{
    control.check();
    const auto& grid = problem.fit;
    const int primary = d.primary[j];
    const Vec weights = problem.fweight / std::sqrt (double (grid.f.size()));
    CMat a = mapped;
    int offset = 0;
    for (int i = 0; i < d.N; ++i)
    {
        const CVec gain = grid.H[p].col (i).array() * weights.cast<C>().array();
        a.middleCols (offset, maps[i]->map.cols()).array().colwise() *= gain.array();
        offset += int (maps[i]->map.cols());
    }
    const CVec baseline = grid.H[p].col (primary).cwiseProduct (delayed (grid, primary, m.delay));
    const CVec y = (grid.T[p].col (j) - baseline).array() * (problem.blend.array() * weights.array()).cast<C>();
    Quadratic q;
    q.h = realGram (a);
    q.rhs = (a.adjoint() * y).real();
    q.constant = y.squaredNorm();
    if (m.s.early_weight || m.s.late_weight)
        addTemporal (q, d, m, problem, p, j, maps, control);
    if (m.s.seat_normalize)
    {
        const double scale = std::max (q.constant, 1e-8);
        q.h /= scale;
        q.rhs /= scale;
        q.constant /= scale;
    }
    return q;
}

// A cell is stored in column i*K+j. Never materialize the tensor of
// frequency x speaker x input x coefficient for consensus projections.
struct Drive
{
    const Dataset& d;
    const Grid& grid;
    Mat caps;
    CMat base, gain;
    double rowLimit;
    int firstStop;
    bool source;

    Drive (const Dataset& dataset, const Model& m, const Grid& g)
        : d (dataset), grid (g), caps (g.f.size(), d.N*d.K),
          base (CMat::Zero (caps.rows(), caps.cols())), gain (base),
          rowLimit (m.s.source() ? std::numeric_limits<double>::infinity() : 0.97 * amp (m.s.max_row_gain_db)),
          firstStop (int ((grid.f.array() < 2 * m.s.support_high_hz).count())), source (m.s.source())
    {
        for (int i = 0; i < d.N; ++i)
            for (int j = 0; j < d.K; ++j)
            {
                const int col = i*d.K+j;
                for (int k = 0; k < g.f.size(); ++k)
                    caps (k, col) = 0.97 * cap (d, m.s, i, j, g.f[k]);
                const auto scale = caps.col (col).cast<C>();
                gain.col (col) = delayed (g, i, m.pathDelays (i, j)).cwiseQuotient (scale);
                if (i == d.primary[j])
                    base.col (col) = delayed (g, i, m.delay).cwiseQuotient (scale);
            }
    }

    bool constrained (int i, int j, int k) const
    {
        return !source || (k >= firstStop && i != d.primary[j]);
    }

    void project (CMat& value) const
    {
        // Euclidean projection onto unit disks and each weighted row L1 ball.
        // Source paths are unconstrained except for high-frequency helpers.
        std::array<double, 24> magnitude {}, radius {};
        for (int i = 0; i < d.N; ++i)
            for (int k = source ? firstStop : 0; k < value.rows(); ++k)
            {
                const int offset = i*d.K;
                double sum = 0;
                for (int j = 0; j < d.K; ++j)
                {
                    magnitude[j] = std::abs (value (k, offset+j));
                    radius[j] = constrained (i,j,k) ? std::min (1.0, magnitude[j]) : magnitude[j];
                    sum += caps (k, offset+j) * radius[j];
                }
                if (sum > rowLimit)
                {
                    double lo = 0, hi = 0;
                    for (int j = 0; j < d.K; ++j)
                        hi = std::max (hi, magnitude[j] / caps (k, offset+j));
                    for (int b = 0; b < 36; ++b)
                    {
                        const double mid = (lo + hi) / 2;
                        double test = 0;
                        for (int j = 0; j < d.K; ++j)
                        {
                            const double w = caps (k, offset+j);
                            test += w * std::clamp (magnitude[j] - mid*w, 0.0, 1.0);
                        }
                        if (test > rowLimit) lo = mid;
                        else hi = mid;
                    }
                    for (int j = 0; j < d.K; ++j)
                        radius[j] = std::clamp (magnitude[j] - hi*caps (k, offset+j), 0.0, 1.0);
                }
                for (int j = 0; j < d.K; ++j)
                    value (k, offset+j) *= radius[j] / std::max (magnitude[j], 1e-300);
            }
    }

    void feasibility (const CMat& realized, bool& pathOk, bool& rowOk) const
    {
        pathOk = rowOk = true;
        for (int i = 0; i < d.N; ++i)
            for (int k = 0; k < realized.rows(); ++k)
            {
                double sum = 0;
                for (int j = 0; j < d.K; ++j)
                {
                    const int col = i*d.K+j;
                    const double drive = std::abs (realized (k,col)) * caps (k,col);
                    if (constrained (i,j,k) && drive - caps (k,col)/0.97 > 1e-8)
                        pathOk = false;
                    sum += drive;
                }
                require (std::isfinite (sum), "Non-finite realized MIMO drive.");
                if (sum > rowLimit / 0.97 + 1e-8) rowOk = false;
            }
    }

    template<class Expression>
    Vec adjoint (int j, const Column& col, const Expression& values) const
    {
        Vec result (col.rhs.size());
        for (int i = 0; i < d.N; ++i)
        {
            const int index = i*d.K+j;
            const CVec path = gain.col (index).conjugate().cwiseProduct (values.col (index));
            const Vec physical = (grid.B.adjoint() * path).real() / double (path.size());
            const Mat& map = col.maps[i]->map;
            result.segment (col.offsets[i], map.cols()).noalias() = map.transpose() * physical;
        }
        return result;
    }
};

void configure (Column& column, const Dataset& d, const Model& m, const Problem& problem,
                const Drive& drive, int j, std::vector<Whitening>& cache, juce::Array<Var>& conditioning,
                const Control& control)
{
    const auto& g = problem.dense;
    for (int i = 0; i < d.N; ++i)
    {
        control.check();
        // Helper limits depend on the output but not which other input feeds it.
        auto& w = cache[2*i + int (d.primary[j] == i)];
        if (w.map.size() == 0)
        {
            const CMat physical = g.B.array().colwise() * g.Q.col (i).array();
            w = whiten (physical, drive.caps.col (i*d.K+j));
        }
        column.maps.push_back (&w);
        column.offsets.push_back (column.offsets.back() + int (w.map.cols()));
        auto entry = obj();
        put (entry, "output", i);
        put (entry, "input", j);
        put (entry, "rank", int (w.map.cols()));
        put (entry, "basis_count", int (w.map.rows()));
        put (entry, "retained_condition", w.condition);
        put (entry, "whitening_error", w.error);
        conditioning.add (entry);
    }
    const int size = column.offsets.back();
    Mat h = Mat::Zero (size, size);
    column.rhs = Vec::Zero (size);
    const CMat mapped = mappedBasis (problem.fit, m, j, column.maps);
    for (int seat = 0; seat < int (d.train.size()); ++seat)
    {
        auto q = makeSeat (d, m, problem, d.train[seat], j, column.maps, mapped, control);
        h.noalias() += problem.weights[seat] * q.h;
        column.rhs.noalias() += problem.weights[seat] * q.rhs;
        if (m.s.seat_protection)
            column.seats.push_back (std::move (q));
    }
    for (int i = 0; i < d.N; ++i)
    {
        const auto& effort = column.maps[i]->effort;
        const int start = column.offsets[i];
        h.block (start, start, effort.rows(), effort.cols()).noalias() += m.s.regularization * effort;
    }
    // Penalize primary correction energy preceding the baked direct arrival.
    // Keep the direct pulse and helper timing unchanged. Build the causal
    // prefix in the same normalized, whitened coordinates as the fit.
    if (m.s.fir() && !m.s.source() && m.delay > 0)
    {
        const int i = d.primary[j];
        const auto& map = column.maps[i]->map;
        Mat prefix = Mat::Zero (m.delay, map.rows());
        const auto& lp = m.basis.lowpassTaps;
        const auto& eq = m.direct[i].taps;
        const Vec impulse = convolve (lp.head (std::min (m.delay, int (lp.size()))),
                                      eq.head (std::min (m.delay, int (eq.size()))));
        for (int b = 0; b < map.rows(); ++b)
        {
            const int start = m.pathDelays(i,j) + b*m.basis.stride;
            if (start >= m.delay) break;
            const int count = std::min (m.delay-start, int (impulse.size()));
            prefix.col (b).segment (start, count) = impulse.head (count) / problem.norm[b];
        }
        const Mat early = prefix * map;
        const int offset = column.offsets[i];
        const double weight = m.s.direct_enabled && m.s.direct_low_hz < 500 ? 1.5 : 1.0;
        h.block (offset, offset, map.cols(), map.cols()).noalias() += weight * early.transpose() * early;
    }
    Spectrum eig (h);
    column.vectors = std::move (eig.vectors);
    column.values = std::move (eig.values);
}

// Activate only violated seats after the current consensus problem converges.
// Always check every seat again before reporting a successful solution.
double seatExcess (std::vector<Column>& columns, const Settings& s, bool activate,
                   const Control& control)
{
    double worst = 0;
    for (auto& col : columns)
        for (int seat = 0; seat < int (col.seats.size()); ++seat)
        {
            control.check();
            const auto& q = col.seats[seat];
            const double limit = q.constant * std::pow (10.0, s.seat_max_regression_db / 10);
            const double excess = (q.loss (col.x) - limit) / std::max (q.constant, 1e-8);
            require (std::isfinite (excess), "Non-finite modeled seat loss.");
            worst = std::max (worst, excess);
            if (activate && excess > s.solver_tolerance
                && std::none_of (col.constraints.begin(), col.constraints.end(),
                                 [seat] (const Constraint& item) { return item.seat == seat; }))
                col.constraints.emplace_back (seat, q, limit, col.x);
        }
    return worst;
}

void appendLosses (juce::Array<Var>& losses, const Column& col, int j, const Dataset& d, const Model& m,
                   const Problem& problem, const Mat& coefficients, const Control& control)
{
    // Without protection the memory budget excludes per-seat Hessians.
    // Re-evaluate at the fitted coefficient vector using one column per path.
    std::vector<Whitening> paths (size_t (d.N));
    Maps maps;
    CMat mapped;
    if (!m.s.seat_protection)
    {
        for (int i = 0; i < d.N; ++i)
        {
            paths[i].map = coefficients.row (i*d.K+j).transpose();
            maps.push_back (&paths[i]);
        }
        mapped = mappedBasis (problem.fit, m, j, maps);
    }
    for (int seat = 0; seat < int (d.train.size()); ++seat)
    {
        control.check();
        const auto ratio = [] (const Quadratic& q, const Vec& x)
        {
            return q.loss (x) / std::max (q.constant, 1e-8);
        };
        const double loss = m.s.seat_protection
            ? ratio (col.seats[seat], col.x)
            : ratio (makeSeat (d, m, problem, d.train[seat], j, maps, mapped, control), Vec::Ones (d.N));
        auto row = obj();
        put (row, "position_index", d.train[seat]);
        put (row, "input_index", j);
        put (row, "loss_ratio", loss);
        losses.add (row);
    }
}

Mat linearSolve (const Dataset& d, Model& m, const Problem& problem, const Control& control)
{
    const auto start = Clock::now();
    const Settings& s = m.s;
    const auto& dense = problem.dense;
    require (d.K >= 1 && d.K <= d.N && d.N <= 24 && !d.train.empty(), "Invalid MIMO dimensions.");
    Drive drive (d, m, dense);
    std::vector<Column> columns (size_t (d.K));
    std::vector<Whitening> cache (size_t (2*d.N));
    juce::Array<Var> conditioning, history;
    for (int j = 0; j < d.K; ++j)
        configure (columns[j], d, m, problem, drive, j, cache, conditioning, control);
    const double setupSeconds = elapsed (start);
    CMat projected = drive.base;
    drive.project (projected);
    CMat dual = CMat::Zero (drive.base.rows(), drive.base.cols()), realized, old;
    Mat coefficients (d.N*d.K, dense.B.cols());
    double rho = s.admm_rho, primal = 0, dualError = 0, stationarity = 0, excess = 0;
    int iterations = 0, rhoUpdates = 0;
    bool capOk = false, rowOk = false, seatOk = false, converged = false;
    while (iterations < s.iterations)
    {
        ++iterations;
        realized = drive.base;
        for (int j = 0; j < d.K; ++j)
        {
            control.check();
            auto& col = columns[j];
            Vec rhs = col.rhs + rho * drive.adjoint (j, col, projected - dual - drive.base);
            for (const auto& seat : col.constraints)
                rhs += rho * (seat.z - seat.dual);
            const double shift = rho * (1.0 + double (col.constraints.size()));
            const Vec rotated = col.vectors.transpose() * rhs;
            col.x.noalias() = col.vectors * (rotated.array() / (col.values.array() + shift)).matrix();
            for (int i = 0; i < d.N; ++i)
            {
                const int index = i*d.K+j;
                const Mat& map = col.maps[i]->map;
                const Vec c = map * col.x.segment (col.offsets[i], map.cols());
                coefficients.row (index) = c.transpose();
                const CVec correction = dense.B * c.cast<C>();
                realized.col (index).array() += correction.array() * drive.gain.col (index).array();
            }
        }
        old.swap (projected);
        projected = 1.7 * realized - 0.7 * old + dual;
        drive.project (projected);
        dual += 1.7 * realized - 0.7 * old - projected;
        const bool check = iterations == 1 || iterations % 5 == 0 || iterations == s.iterations;
        primal = check ? (realized - projected).cwiseAbs().maxCoeff() : 0.0;
        dualError = stationarity = excess = 0;
        for (int j = 0; j < d.K; ++j)
        {
            const auto& col = columns[j];
            if (!check && col.constraints.empty()) continue;
            Vec delta = Vec::Zero (col.x.size()), seatDual = Vec::Zero (col.x.size());
            for (auto& constraint : columns[j].constraints)
            {
                control.check();
                const Vec relaxed = 1.7 * col.x - 0.7 * constraint.z;
                const Vec candidate = constraint.project (relaxed + constraint.dual);
                constraint.dual += relaxed - candidate;
                delta += candidate - constraint.z;
                constraint.z = candidate;
                if (!check) continue;
                seatDual += constraint.dual;
                primal = std::max (primal, (col.x - candidate).cwiseAbs().maxCoeff());
                const auto& q = col.seats[constraint.seat];
                excess = std::max (excess, (q.loss (col.x) - constraint.limit) / std::max (q.constant, 1e-8));
            }
            if (!check) continue;
            const Vec change = rho * (drive.adjoint (j, col, projected - old) + delta);
            dualError = std::max (dualError, change.cwiseAbs().maxCoeff());
            const Vec hx = col.vectors * col.values.cwiseProduct (col.vectors.transpose() * col.x);
            const Vec du = rho * (drive.adjoint (j, col, dual) + seatDual);
            const double scale = std::max ({ hx.norm(), col.rhs.norm(), du.norm(), 1e-20 });
            const double residual = (hx - col.rhs + du).norm() / scale;
            require (std::isfinite (residual) && change.allFinite(), "Non-finite MIMO optimality residual.");
            stationarity = std::max (stationarity, residual);
        }
        if (!check) continue;
        drive.feasibility (realized, capOk, rowOk);
        seatOk = excess <= s.solver_tolerance;
        converged = std::max ({ primal, dualError, stationarity }) <= s.solver_tolerance
                    && capOk && rowOk && seatOk;
        if (converged && s.seat_protection)
        {
            excess = std::max (excess, seatExcess (columns, s, true, control));
            seatOk = excess <= s.solver_tolerance;
            converged = seatOk;
        }
        if (iterations == 1 || iterations % 10 == 0 || converged || iterations == s.iterations)
        {
            auto row = obj();
            put (row, "iteration", iterations);
            put (row, "primal_max", primal);
            put (row, "dual_adjoint_max", dualError);
            put (row, "stationarity_relative", stationarity);
            put (row, "seat_relative_excess", excess);
            put (row, "rho", rho);
            history.add (row);
        }
        if (iterations == 1 || iterations % 100 == 0 || converged || iterations == s.iterations)
            control.report ("MIMO ADMM " + String (iterations) + "/" + String (s.iterations));
        if (converged) break;
        if (iterations % 25 == 0)
        {
            double adjusted = rho;
            if (primal > 5 * dualError) adjusted = std::min (rho * 2, 1000.0);
            else if (dualError > 5 * primal) adjusted = std::max (rho / 2, 0.001);
            if (adjusted != rho)
            {
                const double scale = rho / adjusted;
                dual *= scale;
                for (auto& col : columns)
                    for (auto& seat : col.constraints) seat.dual *= scale;
                rho = adjusted;
                ++rhoUpdates;
            }
        }
    }
    if (s.seat_protection)
    {
        excess = seatExcess (columns, s, false, control);
        seatOk = excess <= s.solver_tolerance;
        converged = converged && seatOk;
    }
    auto& stats = m.stats;
    put (stats, "iterations", iterations);
    put (stats, "primal_max", primal);
    put (stats, "dual_max", dualError);
    put (stats, "stationarity_relative", stationarity);
    put (stats, "converged", converged);
    put (stats, "design_grid_path_feasible", capOk);
    put (stats, "design_grid_row_feasible", rowOk);
    put (stats, "history", history);
    put (stats, "conditioning", conditioning);
    put (stats, "rho_updates", rhoUpdates);
    put (stats, "final_rho", rho);
    put (stats, "setup_seconds", setupSeconds);
    put (stats, "seat_relative_excess", excess);
    put (stats, "seat_protection_feasible", seatOk);
    put (stats, "whitening_cache_entries", int (std::count_if (cache.begin(), cache.end(),
        [] (const Whitening& w) { return w.map.size() != 0; })));
    put (stats, "convergence_check_interval", 5);
    juce::Array<Var> active, losses, variables;
    juce::int64 bytes = 0;
    for (int j = 0; j < d.K; ++j)
    {
        const auto& col = columns[j];
        active.add (int (col.constraints.size()));
        variables.add (int (col.rhs.size()));
        appendLosses (losses, col, j, d, m, problem, coefficients, control);
        bytes += 8 * col.vectors.size();
        for (const auto& seat : col.constraints)
            bytes += 8 * seat.basis.vectors.size();
    }
    put (stats, "active_seat_constraints_per_input", active);
    put (stats, "modeled_seat_losses", losses);
    put (stats, "optimization_seconds", elapsed (start));
    put (stats, "effective_variables_per_input", variables);
    put (stats, "factor_storage_bytes", bytes);
    return coefficients;
}
}

Mat run (const Dataset& d, Model& m, const Problem& problem, const Control& control)
{
    Mat coefficients = linearSolve (d, m, problem, control);
    if (m.s.source() && !m.s.early_weight && !m.s.late_weight && !m.s.seat_protection)
        refine (d, m, problem, coefficients, control);
    return coefficients;
}
}

namespace xtc::mimo::native
{
Mat optimize (const Dataset& d, Model& m, const Problem& problem, const Control& control)
{
    auto result = solver::run (d, m, problem, control);
    // Whitening requires a positive stopband floor. A disabled support path
    // must also be silent in the realized coefficients before evaluation.
    if (!m.s.source())
        for (int i = 0; i < d.helperGainDb.size(); ++i)
            if (d.helperGainDb[i] < -36.)
                for (int j = 0; j < d.K; ++j)
                    if (d.primary[j] != i) result.row (i*d.K+j).setZero();
    return result;
}
}
