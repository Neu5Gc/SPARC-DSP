// SPDX-License-Identifier: AGPL-3.0-only
#include "EvaluationPrivate.h"
#include "Spatialization/MimoConvolver.h"
#include "FiltersPrivate.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <exception>
#include <future>
#include <limits>
#include <numeric>
#include <system_error>
#include <thread>

namespace xtc::mimo::native
{
// Evaluate the stored realization. In particular, the FIR already contains
// both direct EQ and the identity path, while the IIR stores these separately.
CMat matrixResponse (const Dataset& d, const Model& m, int nfft, const Indices& bins)
{
    const Vec f = frequencies (bins, nfft);
    CMat result (f.size(), d.N * d.K);
    if (m.s.fir())
    {
        require (m.fir.rows() == result.cols(), "Wrong number of realized FIR paths.");
        for (int path = 0; path < result.cols(); ++path)
        {
            const CVec spectrum = rfft (m.fir.row (path).transpose(), nfft);
            for (int k = 0; k < f.size(); ++k)
                result (k, path) = spectrum[bins[k]];
        }
        return result;
    }

    const auto& den = m.basis.denominators;
    require (m.feed.rows() == d.N && m.feed.cols() == d.K
             && m.parallel.size() == static_cast<size_t> (result.cols()),
             "Inconsistent IIR feedthrough or parallel section count.");
    const CMat direct = directResponse (m, bins, nfft);
    const CVec lowpass = sosResponse (m.basis.lowpassSos, f);
    const auto delayed = [&f] (int samples)
    {
        return CVec (f.unaryExpr ([samples] (double hz) { return phase (hz, samples); }));
    };
    const CVec z = delayed (1), reference = delayed (m.delay);
    using Real = Eigen::ArrayXd;
    const Real zr = z.real(), zi = z.imag();
    const Real z2r = zr * zr - zi * zi, z2i = 2. * zr * zi;

    // Each pole pair is common to all parallel branches. Check that contract
    // before sharing its reciprocal, including for imported realizations.
    std::vector<Real> inverseReal (den.size()), inverseImag (den.size());
    for (size_t section = 0; section < den.size(); ++section)
    {
        const auto& a = den[section];
        const Real re = a[0] + a[1] * zr + a[2] * z2r, im = a[1] * zi + a[2] * z2i;
        const Real norm = re * re + im * im;
        inverseReal[section] = re / norm;
        inverseImag[section] = -im / norm;
    }

    Real sumReal (f.size()), sumImag (f.size()), re (f.size()), im (f.size());
    for (int i = 0; i < d.N; ++i)
        for (int j = 0; j < d.K; ++j)
        {
            const int path = i * d.K + j;
            const auto& sections = m.parallel[path];
            require (sections.size() == den.size(), "Inconsistent parallel IIR section count.");
            sumReal.setConstant (m.feed (i, j));
            sumImag.setZero();
            for (size_t section = 0; section < den.size(); ++section)
            {
                const auto& b = sections[section];
                require (std::equal (b.begin() + 3, b.end(), den[section].begin()),
                         "IIR sections must share their declared denominator.");
                re = b[0] + b[1] * zr + b[2] * z2r;
                im = b[1] * zi + b[2] * z2i;
                sumReal += re * inverseReal[section] - im * inverseImag[section];
                sumImag += re * inverseImag[section] + im * inverseReal[section];
            }
            auto column = result.col (path);
            column.real() = sumReal.matrix();
            column.imag() = sumImag.matrix();
            column.array() *= lowpass.array();
            if (const int delay = m.pathDelays (i, j); delay != 0)
                column.array() *= delayed (delay).array();
            if (d.primary[j] == i)
                column += reference;
            column.array() *= direct.col (i).array();
        }
    return result;
}

namespace evaluation
{
int positionWorkerLimit (int speakers, int inputs, int nfft, int repeatSize, size_t samples, int sections);

namespace
{
// Run independent tasks on a few threads, including this one. The caller's own
// callbacks are used on this thread only; the others see its decision to stop.
// Tasks start in order, so the error reported is the one a loop would meet first.
template <typename Task>
void parallelFor (int count, int workers, const Control& control, const Task& task)
{
    std::atomic<int> next { 0 };
    std::atomic<bool> stopped { false };
    std::vector<std::exception_ptr> errors (static_cast<size_t> (count));
    const auto work = [&] (const Control& local)
    {
        for (int i; (i = next++) < count;)
        {
            try
            {
                local.check();
                task (i, local);
            }
            catch (...)
            {
                errors[static_cast<size_t> (i)] = std::current_exception();
                next = count;
            }
        }
    };
    const auto poll = [&]
    {
        if (! stopped && control.cancelled && control.cancelled())
            stopped = true;
        return stopped.load();
    };
    const Control shared { [&] { return stopped.load(); }, {} };
    const Control own { poll, control.progress };
    std::vector<std::future<void>> threads; // Each joins when destroyed.
    try
    {
        for (int i = 1; i < std::min (workers, count); ++i)
            threads.push_back (std::async (std::launch::async, [&] { work (shared); }));
    }
    catch (const std::system_error&) {} // Continue with the threads there are.
    work (own);
    for (const auto& thread : threads)
        while (thread.wait_for (std::chrono::milliseconds (5)) != std::future_status::ready)
            poll();
    for (const auto& error : errors)
        if (error)
            std::rethrow_exception (error);
}

constexpr size_t workerBudget = 512u * 1024 * 1024;

size_t spectrumBytes (int nfft)
{
    return sizeof (C) * size_t (nfft / 2 + 1);
}

// Leave half of the processors to the application, which may be playing audio.
int processorLimit()
{
    return std::clamp (int (std::thread::hardware_concurrency() / 2), 1, 8);
}

int evaluationSize (const Dataset& d, const Model& m)
{
    int support = static_cast<int> (m.fir.cols());
    if (! m.s.fir())
    {
        support = sr + std::max (0, m.pathDelays.maxCoeff());
        if (m.s.iir_pole_strategy == "adaptive")
            support = std::max (support, int (std::nearbyint (m.s.iir_max_decay_ms * 48 * 3)));
    }
    const auto needed = d.lengths.maxCoeff() + support - 1;
    int nfft = m.nfft;
    require (nfft > 0 && nfft <= 1048576 && needed <= 1048576,
             "Evaluation convolution exceeds its linear FFT budget.");
    while (nfft < needed)
        nfft *= 2;
    return nfft;
}

double poleRadius (double a0, double a1, double a2)
{
    require (a0 != 0, "Invalid IIR denominator.");
    const C delta = std::sqrt (C (a1 * a1 - 4 * a0 * a2, 0));
    const double radius = std::max (std::abs (-a1 + delta), std::abs (-a1 - delta))
                        / (2 * std::abs (a0));
    require (std::isfinite (radius), "Non-finite IIR pole radius.");
    return radius;
}

double maximumRadius (const Model& m)
{
    if (m.s.fir())
        return 0;
    double largest = 0;
    for (const auto& a : m.basis.denominators)
        largest = std::max (largest, poleRadius (a[0], a[1], a[2]));
    const auto scan = [&] (const Sections& sections)
    {
        for (const auto& s : sections)
            largest = std::max (largest, poleRadius (s[3], s[4], s[5]));
    };
    for (const auto& filter : m.direct)
        scan (filter.sos);
    scan (m.basis.lowpassSos);
    return largest;
}

struct DirectMetrics
{
    double minimum = std::numeric_limits<double>::infinity(), maximum = -minimum;
    bool acoustic = true;
    Var positions = list();
};

DirectMetrics evaluateDirect (const Dataset& d, const Model& m, int nfft, const Control& control)
{
    DirectMetrics metrics;
    const Vec full = Vec::LinSpaced (nfft / 2 + 1, 0., sr * .5);
    const auto bins = logBins (m.s.direct_low_hz, std::min (12000., m.s.direct_high_hz), 360, nfft);
    CMat q (bins.size(), m.direct.size());
    for (size_t i = 0; i < m.direct.size(); ++i)
    {
        control.check();
        const auto& filter = m.direct[i];
        const CVec direct = filter.taps.size() == 0 ? sosResponse (filter.sos, full)
                                                    : rfft (filter.taps, nfft);
        require (direct.allFinite(), "Non-finite realized direct EQ.");
        metrics.minimum = std::min (metrics.minimum, db (direct.cwiseAbs().minCoeff()));
        metrics.maximum = std::max (metrics.maximum, db (direct.cwiseAbs().maxCoeff()));
        for (size_t k = 0; k < bins.size(); ++k)
            q (k, i) = direct[bins[k]];
    }
    if (! m.s.direct_enabled)
        return metrics;

    std::vector<Vec> spectra (static_cast<size_t> (d.P * d.N));
    Mat levels (d.P, d.N);
    Vec trainLevels = Vec::Zero (d.N);
    // One real window, a full complex FFT buffer and its half-spectrum.
    const int workers = std::min (processorLimit(), int (workerBudget / (4 * spectrumBytes (nfft))));
    parallelFor (d.P * d.N, workers, control, [&] (int cell, const Control&)
    {
        const int p = cell / d.N, i = cell % d.N;
        auto& spectrum = spectra[static_cast<size_t> (cell)];
        spectrum = directWindowDb (d, p, i, bins, nfft);
        levels (p, i) = median (spectrum);
    });
    for (const int p : d.train)
        trainLevels += levels.row (p).transpose();
    trainLevels /= static_cast<double> (d.train.size());

    for (int p = 0; p < d.P; ++p)
    {
        auto values = list();
        for (int i = 0; i < d.N; ++i)
        {
            const double target = m.targetDb + levels (p, i) - trainLevels[i];
            const auto& spectrum = spectra[p * d.N + i];
            double before = 0, after = 0;
            for (int k = 0; k < spectrum.size(); ++k)
            {
                const double b = spectrum[k] - target;
                const double a = b + db (std::abs (q (k, i)));
                before += b * b;
                after += a * a;
            }
            before = std::sqrt (before / double (spectrum.size()));
            after = std::sqrt (after / double (spectrum.size()));
            metrics.acoustic &= after <= m.s.max_direct_rms_db
                             && after - before <= m.s.max_position_worsening_db;
            auto speaker = obj();
            put (speaker, "speaker", d.speakers[i]);
            put (speaker, "before_rms_db", before);
            put (speaker, "after_rms_db", after);
            values.append (speaker);
        }
        auto row = location (d, p);
        put (row, "speakers", values);
        metrics.positions.append (row);
    }
    return metrics;
}

struct AcousticMetrics
{
    Indices bins;
    Vec f;
    std::vector<CMat> targets;
    Var seats = list();
    double magnitude = 0, angle = 0, worsening = -std::numeric_limits<double>::infinity();

    struct Seat
    {
        Var row;
        double magnitude = 0, angle = 0, worsening = -std::numeric_limits<double>::infinity();
    };

    AcousticMetrics (const Dataset& d, const Model& m, int nfft)
    {
        for (const int k : denseBins (nfft))
        {
            const double hz = double (k) * sr / nfft;
            if (hz >= m.s.correction_low_hz && hz <= .65 * m.s.support_high_hz)
                bins.push_back (k);
        }
        require (! bins.empty(), "Evaluation band has no FFT bins.");
        f = frequencies (bins, nfft);
        targets = targetResponse (d, m, f);
    }

    void add (const Seat& seat)
    {
        magnitude = std::max (magnitude, seat.magnitude);
        angle = std::max (angle, seat.angle);
        worsening = std::max (worsening, seat.worsening);
        seats.append (seat.row);
    }

    Seat inspect (const Dataset& d, const Model& m, int p, const Prediction& response) const
    {
        Seat seat;
        auto inputs = list();
        for (int j = 0; j < d.K; ++j)
        {
            double mag = 0, before = 0, degrees = 0;
            for (int k = 0; k < f.size(); ++k)
            {
                const C t = targets[p] (k, j);
                const C y = response.Y (bins[k], j);
                const C baseline = response.H (bins[k], d.primary[j]) * phase (f[k], m.delay);
                const double targetLevel = db (std::abs (t));
                const double a = db (std::abs (y)) - targetLevel;
                const double b = db (std::abs (baseline)) - targetLevel;
                const double error = std::arg (y * std::conj (t)) * 180 / pi;
                mag += a * a;
                before += b * b;
                degrees += error * error;
            }
            mag = std::sqrt (mag / double (f.size()));
            before = std::sqrt (before / double (f.size()));
            degrees = std::sqrt (degrees / double (f.size()));
            require (std::isfinite (mag) && std::isfinite (before) && std::isfinite (degrees),
                     "Non-finite realized MIMO acoustic errors.");
            seat.magnitude = std::max (seat.magnitude, mag);
            seat.angle = std::max (seat.angle, degrees);
            seat.worsening = std::max (seat.worsening, mag - before);

            auto input = obj();
            put (input, "input", d.inputs[j]);
            put (input, "magnitude_rms_db", mag);
            put (input, "before_rms_db", before);
            put (input, "phase_rms_deg", degrees);
            inputs.append (input);
        }
        seat.row = location (d, p);
        put (seat.row, "inputs", inputs);
        return seat;
    }
};

// Recheck the optimizer criterion with the emitted filter precision. Its
// baseline includes direct EQ; the acoustic and ETC baselines above do not.
struct CriterionGrid
{
    Indices bins;
    Vec frequenciesHz;
    CMat direct;
    std::vector<CMat> target;

    void prepare (const Dataset& d, const Model& m, Indices indices)
    {
        bins = std::move (indices);
        frequenciesHz = frequencies (bins, m.nfft);
        direct = directResponse (m, bins);
        target = targetResponse (d, m, frequenciesHz);
    }
};

struct Objective
{
    CriterionGrid fit, time;
    Vec blend, weights;
    CVec analysis;
    int stride = 0;
    double scale, maximumRatio = 0;
    Var rows = list();

    struct Seat { std::vector<Var> rows; double maximumRatio = 0; };

    Objective (const Dataset& d, const Model& m) : scale (amp (m.targetDb))
    {
        const auto& s = m.s;
        fit.prepare (d, m, fitBins (m.nfft));
        blend.resize (fit.frequenciesHz.size());
        weights.resize (blend.size());
        for (int k = 0; k < blend.size(); ++k)
        {
            const double hz = fit.frequenciesHz[k], half = s.correction_low_hz / 2;
            blend[k] = std::clamp (std::log (s.support_high_hz / std::max (hz, .1))
                                  / std::log (1 / .65), 0., 1.)
                     * std::clamp ((hz - half) / half, 0., 1.);
            weights[k] = hz >= s.correction_low_hz && hz <= s.support_high_hz ? 1. : .3;
        }

        if (s.early_weight == 0 && s.late_weight == 0)
            return;
        const double ratio = sr / std::max (1500., 8 * s.support_high_hz);
        stride = 1 << std::max (0, int (std::floor (std::log2 (ratio))));
        Indices bins (static_cast<size_t> (m.nfft / stride / 2 + 1));
        std::iota (bins.begin(), bins.end(), 0);
        time.prepare (d, m, std::move (bins));
        const auto lp = butterworth (s.support_high_hz);
        analysis = sosResponse ({ lp, lp }, time.frequenciesHz);
    }

    void temporalLoss (const Dataset& d, const Model& m, int p, int j, const Prediction& response,
                       int step, Var& row, double& baselineLoss, double& realizedLoss) const
    {
        const int primary = d.primary[j], length = m.nfft / stride;
        const auto& s = m.s;
        CVec before (analysis.size()), after (analysis.size()), desired (analysis.size());
        for (int k = 0; k < analysis.size(); ++k)
        {
            before[k] = response.H (k * step, primary) / scale * time.direct (k, primary)
                      * phase (time.frequenciesHz[k], m.delay) * analysis[k];
            desired[k] = time.target[p] (k, j) / scale * analysis[k];
            after[k] = response.Y (k * step, j) / scale * analysis[k];
        }
        const Vec b = irfft (before, length), a = irfft (after, length), t = irfft (desired, length);
        const double origin = (d.arrivals (p, primary) + m.delay) / stride;
        const double rate = double (sr) / stride;
        double targetEnergy = 0, baselineEnergy = 0;
        double earlyBefore = 0, earlyAfter = 0, lateBefore = 0, lateAfter = 0;
        for (int k = 0; k < length; ++k)
        {
            const double ms = (k - origin) / rate * 1000;
            if (ms >= s.early_start_ms && ms < s.early_end_ms)
            {
                targetEnergy += t[k] * t[k];
                baselineEnergy += b[k] * b[k];
                earlyBefore += (b[k] - t[k]) * (b[k] - t[k]);
                earlyAfter += (a[k] - t[k]) * (a[k] - t[k]);
            }
            if (ms >= s.late_start_ms && ms < s.late_end_ms)
            {
                lateBefore += b[k] * b[k];
                lateAfter += a[k] * a[k];
            }
        }
        const double energy = std::max ({ targetEnergy, baselineEnergy * .01, 1e-20 });
        earlyBefore /= energy;
        earlyAfter /= energy;
        lateBefore /= energy;
        lateAfter /= energy;
        put (row, "early_before", earlyBefore);
        put (row, "early_after", earlyAfter);
        put (row, "late_before", lateBefore);
        put (row, "late_after", lateAfter);
        baselineLoss += s.early_weight * earlyBefore + s.late_weight * lateBefore;
        realizedLoss += s.early_weight * earlyAfter + s.late_weight * lateAfter;
    }

    void add (const Seat& seat)
    {
        maximumRatio = std::max (maximumRatio, seat.maximumRatio);
        for (const auto& row : seat.rows)
            rows.append (row);
    }

    Seat inspect (const Dataset& d, const Model& m, int p, const Prediction& response, int step) const
    {
        Seat seat;
        for (int j = 0; j < d.K; ++j)
        {
            const int primary = d.primary[j];
            auto row = location (d, p, j);
            double before = 0, after = 0;
            for (int k = 0; k < blend.size(); ++k)
            {
                const int index = fit.bins[k] * step;
                const C baseline = response.H (index, primary) / scale * fit.direct (k, primary)
                                 * phase (fit.frequenciesHz[k], m.delay);
                const C desired = baseline + blend[k] * (fit.target[p] (k, j) / scale - baseline);
                before += std::norm ((baseline - desired) * weights[k]);
                after += std::norm ((response.Y (index, j) / scale - desired) * weights[k]);
            }
            before /= double (blend.size());
            after /= double (blend.size());
            if (stride != 0)
                temporalLoss (d, m, p, j, response, step, row, before, after);
            const double ratio = after / std::max (before, 1e-8);
            require (std::isfinite (ratio) && std::isfinite (before),
                     "Non-finite realized MIMO position loss.");
            if (d.splits[p] == "train")
                seat.maximumRatio = std::max (seat.maximumRatio, ratio);
            put (row, "baseline_loss", before);
            put (row, "realized_loss", after);
            put (row, "loss_ratio", ratio);
            seat.rows.push_back (row);
        }
        return seat;
    }

    Var report (const Settings& s) const
    {
        auto result = obj();
        const double limit = std::pow (10., s.seat_max_regression_db / 10) + s.solver_tolerance;
        put (result, "per_position_input", rows);
        put (result, "maximum_train_loss_ratio", maximumRatio);
        put (result, "protection_enabled", s.seat_protection);
        put (result, "maximum_regression_db", s.seat_max_regression_db);
        put (result, "protection_pass", ! s.seat_protection || maximumRatio <= limit);
        put (result, "design_time_sample_rate", stride == 0 ? Var() : Var (double (sr) / stride));
        put (result, "notes", list ({
            "Hard protection is on this composite modeled loss per training seat/input, relative to the primary path after direct EQ.",
            "Holdout does not enter fitting or protection; its losses are reported separately.",
            "Low-rate Fourier time operator is design-only; full-rate octave ETC remains separate evidence.",
            "Composite loss protection does not imply that every band or every magnitude/phase metric improves." }));
        return result;
    }
};

// The diagnostics of one position do not depend on any other. Only the filters
// are shared, so a dataset with that position alone gives the same rows.
Dataset singlePosition (const Dataset& d, int p)
{
    Dataset one;
    one.P = 1;
    one.N = d.N;
    one.K = d.K;
    one.primary = d.primary;
    for (int i = 0; i < d.N; ++i)
        one.impulses.push_back (d.ir (p, i));
    one.arrivals = d.arrivals.row (p);
    one.directEnds = d.directEnds.row (p);
    one.lengths = d.lengths.row (p);
    one.weights = d.weights.segment (p, 1);
    one.low = d.low;
    one.high = d.high;
    one.positions = { d.positions[p] };
    one.splits = { d.splits[p] };
    one.speakers = d.speakers;
    one.inputs = d.inputs;
    one.timingQualified = d.timingQualified;
    return one;
}

bool needsDesignPrediction (const Dataset& d, const Model& m, int p)
{
    return d.lengths.row (p).maxCoeff() > m.nfft || m.fir.cols() > m.nfft;
}

template <typename Visit>
Diagnostics measurePositions (const Dataset& d, const Model& m, int nfft, const Control& control, const Visit& visit)
{
    int workers = std::min (d.P, processorLimit());
    for (int p = 0; p < d.P; ++p)
    {
        const int repeatSize = needsDesignPrediction (d, m, p) ? m.nfft : 0;
        workers = std::min (workers, positionWorkerLimit (d.N, d.K, nfft, repeatSize,
            size_t (d.lengths.row (p).sum()), int (m.basis.denominators.size())));
    }
    if (workers == 1)
        return measure (d, m, nfft, control, [&] (int p, const Prediction& prediction)
        {
            visit (p, prediction, control);
        });
    std::vector<Diagnostics> parts (static_cast<size_t> (d.P));
    parallelFor (d.P, workers, control, [&] (int p, const Control& local)
    {
        local.report ("Validation: position " + String (p + 1) + " / " + String (d.P));
        const Control position { local.cancelled, {} };
        parts[static_cast<size_t> (p)] = measure (singlePosition (d, p), m, nfft, position,
            [&] (int, const Prediction& prediction) { visit (p, prediction, position); });
    });

    // The filters are the same everywhere; the drive scan of the first position
    // is the one a single pass would report. Everything else is in rows.
    Diagnostics result { parts.front().drive, parts.front().etc, list() };
    auto reports = list();
    for (const auto& part : parts)
    {
        for (const auto& row : *part.late.getArray())
            result.late.append (row);
        for (const auto& row : *part.etc["per_position_input"].getArray())
            reports.append (row);
    }
    put (result.etc, "per_position_input", reports);
    auto& bands = *result.etc["bands"].getArray();
    for (int b = 0; b < bands.size(); ++b)
    {
        Vec changes (d.P * d.K), fractions (d.P * d.K);
        for (int cell = 0; cell < changes.size(); ++cell)
        {
            const auto& row = reports[cell * bands.size() + b];
            require (row["center_hz"] == bands[b]["center_hz"], "Inconsistent band diagnostics.");
            for (const auto& window : *row["windows"].getArray())
                if (int (window["window_ms"][0]) == 80)
                    changes[cell] = window["change_db"];
            fractions[cell] = row["late_80_300_fraction_change_db"];
        }
        put (bands.getReference (b), "late_80_300_change_median_db", median (changes));
        put (bands.getReference (b), "late_80_300_change_worst_db", changes.maxCoeff());
        put (bands.getReference (b), "late_fraction_change_median_db", median (fractions));
    }
    return result;
}
} // namespace

// Budget the concurrent numerical arrays separately from shared data and reports.
// A complex half-spectrum including Nyquist also covers one full real signal.
int positionWorkerLimit (int speakers, int inputs, int nfft, int repeatSize, size_t samples, int sections)
{
    const size_t channels = size_t (speakers + inputs);
    const size_t spectrum = spectrumBytes (nfft);
    // H, Y, nine band transfers, lowpass, delay and the real frequency grid.
    const size_t retained = (channels + 9 + 2) * spectrum + size_t (nfft / 2 + 1) * sizeof (double);
    // IIR matrixResponse works in 2048-bin blocks: paths, direct EQ, complex
    // pole reciprocals and scalar scratch. FIR instead copies at most one row.
    const size_t block = sections == 0 ? 0 : 2048 * sizeof (C)
        * (size_t (speakers) * size_t (inputs) + size_t (speakers + sections + 16));
    // bandReport: baseline, pre/post, two signals, two powers, full complex FFT.
    // Prediction and band analysis run in separate phases.
    size_t scratch = std::max (9 * spectrum, block + 3 * spectrum);
    if (repeatSize > 0)
    {
        const size_t design = spectrumBytes (repeatSize);
        // Retain both predictions. Temporal loss uses three spectra, three
        // signals and an inverse FFT. A FIR row can exceed the design grid.
        const size_t repeatScratch = std::max ({ 8 * design, block + 3 * design, spectrum + 4 * design });
        scratch = std::max (scratch, channels * design + repeatScratch);
    }
    const size_t peak = retained + scratch;
    require (peak <= workerBudget, "MIMO position exceeds the 512 MiB evaluation budget.");
    // Parallel workers copy the unpadded measurements, arrival times, speaker
    // limits, lengths, direct ends, weight, primary indices and band statistics.
    const size_t copy = (samples + 3 * size_t (speakers) + 1 + 2 * 9 * size_t (inputs)) * sizeof (double)
                      + (2 * size_t (speakers) + size_t (inputs)) * sizeof (int);
    return std::max (1, int (workerBudget / (peak + copy)));
}

// App tests link the evaluator without the private Eigen include directory.
void evaluateIdentityForTest (int, int, const std::function<bool()>&, const std::function<void (String)>&);
void evaluateIdentityForTest (int samples, int designSize, const std::function<bool()>& cancelled,
                              const std::function<void (String)>& progress)
{
    Dataset d;
    d.P = d.N = d.K = 1;
    d.primary = { 0 };
    d.train = { 0 }; // Use the unit impulse as its own level reference.
    d.positions = d.speakers = d.inputs = { "reference" };
    d.splits = { "train" };
    d.arrivals = Mat::Constant (1, 1, 128.);
    d.lengths = Eigen::MatrixXi::Constant (1, 1, samples);
    d.impulses.emplace_back (Vec::Unit (samples, 128));
    Model m;
    m.nfft = designSize;
    m.s.direct_enabled = false;
    m.direct.push_back ({ Vec::Ones (1), {} });
    m.fir = Mat::Ones (1, 1);
    put (m.stats, "converged", true);
    evaluate (d, m, { cancelled, progress });
}
} // namespace evaluation

Var evaluate (const Dataset& d, const Model& m, const Control& control)
{
    using namespace evaluation;
    control.report ("Checking the realized MIMO filters");
    const auto& s = m.s;
    const int nfft = evaluationSize (d, m);
    const double radius = maximumRadius (m);
    const auto direct = evaluateDirect (d, m, nfft, control);
    AcousticMetrics acoustic (d, m, nfft);
    Objective objective (d, m);
    // Written by several threads, one element each, and added up in order.
    std::vector<AcousticMetrics::Seat> seats (static_cast<size_t> (d.P));
    std::vector<Objective::Seat> losses (static_cast<size_t> (d.P));
    const auto inspect = [&] (int p, const Prediction& prediction, const Control& local)
    {
        seats[static_cast<size_t> (p)] = acoustic.inspect (d, m, p, prediction);
        auto& loss = losses[static_cast<size_t> (p)];
        // The objective is defined on the design FFT grid. Every design bin
        // exists in a longer zero-padded transform, except when the holdout
        // itself would have been truncated by the original transform.
        if (needsDesignPrediction (d, m, p))
            loss = objective.inspect (d, m, p, predict (d, m, p, m.nfft, local), 1);
        else
            loss = objective.inspect (d, m, p, prediction, nfft / m.nfft);
    };
    const auto measurements = measurePositions (d, m, nfft, control, inspect);
    for (const auto& seat : seats)
        acoustic.add (seat);
    for (const auto& seat : losses)
        objective.add (seat);
    const auto& drive = measurements.drive;
    const double worstRow = drive["maximum_row_gain_linear"];
    const double worstCell = drive["maximum_cell_cap_excess"];
    const bool drivePass = s.source() ? double (drive["maximum_helper_stopband_excess"]) <= 1e-6
                                     : worstRow <= amp (s.max_row_gain_db) + 1e-6 && worstCell <= 1e-6;
    const bool hasHoldout = std::find (d.splits.begin(), d.splits.end(), "holdout") != d.splits.end();
    const auto protection = objective.report (s);
    auto gates = obj();
    bool passed = true;
    const auto gate = [&] (const char* key, bool ok)
    {
        put (gates, key, ok);
        passed &= ok;
    };
    require (m.stats["converged"].isBool(), "Missing MIMO solver convergence evidence.");
    gate ("solver", bool (m.stats["converged"]));
    gate ("realized_drive_grid", drivePass);
    gate ("numeric", bool (drive["finite"]) && radius < 1.);
    gate ("direct_gain_limits", direct.maximum <= s.direct_max_boost_db + .02
                                && direct.minimum >= -s.direct_max_cut_db - .02);
    gate ("direct_acoustic_target", direct.acoustic);
    gate ("acoustic_target", acoustic.magnitude <= s.max_magnitude_rms_db
                             && acoustic.angle <= s.max_phase_rms_deg
                             && acoustic.worsening <= s.max_position_worsening_db);
    gate ("measured_multipoint_qualification", ! s.source() && d.timingQualified
                                              && d.train.size() >= 3 && hasHoldout);
    gate ("realized_seat_protection", bool (protection["protection_pass"]));

    auto policy = obj();
    put (policy, "domain", s.design_domain);
    put (policy, "physical_row_path_helper_caps", ! s.source());
    put (policy, "helper_stopband_start_hz", 2 * s.support_high_hz);
    put (policy, "regularization_retained", true);

    auto report = obj();
    put (report, "format", "sparc-offline-mimo-v1");
    put (report, "backend", s.backend);
    put (report, "source", d.sources);
    put (report, "settings", s.json);
    put (report, "positions", acoustic.seats);
    put (report, "warnings", d.warnings);
    put (report, "solver", m.stats);
    const bool partitioned = s.fir() && !s.source() && m.fir.cols() > 1
        && !m.fir.rightCols (m.fir.cols() - 1).isZero (0.);
    const int buffer = partitioned ? spatial::MimoConvolver::partitionSize : 0;
    // Physical installation with no previous buffering credit is a separate
    // check from offline coefficient qualification. Preserve both results.
    if (! s.source())
        put (gates, "processing_buffer_budget", buffer <= std::round (s.new_runtime_latency_ms * sr / 1000.));
    put (report, "additional_reference_delay_ms", (m.delay + buffer) * 1000. / sr);
    put (report, "reserved_delay_ms", s.reference_delay_ms + s.new_runtime_latency_ms);
    put (report, "processing_latency_samples", buffer);
    put (report, "iir_decay_limit_active", !s.fir() && s.iir_pole_strategy == "adaptive");
    put (report, "evaluation_fft_size", nfft);
    put (report, "evaluation_band_hz", list ({ s.correction_low_hz, .65 * s.support_high_hz }));
    put (report, "target_level_db", m.targetDb);
    put (report, "worst_position_magnitude_rms_db", acoustic.magnitude);
    put (report, "worst_position_phase_rms_deg", acoustic.angle);
    put (report, "worst_position_worsening_db", acoustic.worsening);
    put (report, "maximum_coherent_row_gain_db", db (worstRow));
    put (report, "maximum_cell_cap_excess", worstCell);
    put (report, "drive_full_fft_scan", drive);
    put (report, "constraint_policy", policy);
    put (report, "maximum_pole_radius", radius);
    put (report, "late_energy", measurements.late);
    put (report, "band_etc", measurements.etc);
    put (report, "direct_per_position", direct.positions);
    put (report, "direct_full_grid_gain_db", list ({ direct.minimum, direct.maximum }));
    put (report, "objective", protection);
    put (report, "gates", gates);
    put (report, "physical_acceptance", "not_run");
    put (report, "installed", false);
    put (report, "offline_gates_pass", passed);
    put (report, "status", passed ? "offline_validated_pending_physical_acceptance" : "diagnostic_rejected");
    put (report, "notes", list ({
        "Frequency row sum bounds coherent sinusoids on the evaluated grid; broadband peak and actuator safety need separate checks.",
        "Phase metric is target-relative, not a minimum-phase zero proof.",
        "Late energy is absolute band-limited energy, not T60 or room-wide absorption.",
        "No holdout data is used in fitting, pole selection or automatic target level." }));
    if (s.fir())
    {
        double largest = 0;
        for (int i = 0; i < d.N; ++i)
            largest = std::max (largest, m.fir.middleRows (i * d.K, d.K).cwiseAbs().sum());
        put (report, "fir_samples_per_path", static_cast<int> (m.fir.cols()));
        put (report, "worst_broadband_l1_bound_db", db (largest));
    }
    return report;
}
}
