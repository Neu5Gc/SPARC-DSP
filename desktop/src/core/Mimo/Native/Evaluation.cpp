// SPDX-License-Identifier: AGPL-3.0-only
#include "EvaluationPrivate.h"
#include "Spatialization/MimoConvolver.h"
#include "FiltersPrivate.h"
#include <algorithm>
#include <cmath>
#include <limits>
#include <numeric>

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
    CVec z (f.size());
    for (int k = 0; k < f.size(); ++k)
        z[k] = phase (f[k], 1);

    // Each pole pair is common to all parallel branches. Check that contract
    // before sharing its reciprocal, including for imported realizations.
    CMat inverse (f.size(), den.size());
    for (size_t section = 0; section < den.size(); ++section)
    {
        const auto& a = den[section];
        for (int k = 0; k < f.size(); ++k)
            inverse (k, section) = 1. / (a[0] + a[1] * z[k] + a[2] * z[k] * z[k]);
    }

    for (int i = 0; i < d.N; ++i)
        for (int j = 0; j < d.K; ++j)
        {
            const int path = i * d.K + j;
            const auto& sections = m.parallel[path];
            require (sections.size() == den.size(), "Inconsistent parallel IIR section count.");
            auto column = result.col (path);
            column.setConstant (m.feed (i, j));
            for (size_t section = 0; section < den.size(); ++section)
            {
                const auto& b = sections[section];
                require (std::equal (b.begin() + 3, b.end(), den[section].begin()),
                         "IIR sections must share their declared denominator.");
                for (int k = 0; k < f.size(); ++k)
                    column[k] += (b[0] + b[1] * z[k] + b[2] * z[k] * z[k]) * inverse (k, section);
            }
            for (int k = 0; k < f.size(); ++k)
            {
                column[k] *= lowpass[k] * phase (f[k], m.pathDelays (i, j));
                if (d.primary[j] == i)
                    column[k] += phase (f[k], m.delay);
                column[k] *= direct (k, i);
            }
        }
    return result;
}

namespace evaluation
{
namespace
{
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
    for (const auto& filter : m.direct)
    {
        control.check();
        const CVec direct = filter.taps.size() == 0 ? sosResponse (filter.sos, full)
                                                    : rfft (filter.taps, nfft);
        require (direct.allFinite(), "Non-finite realized direct EQ.");
        metrics.minimum = std::min (metrics.minimum, db (direct.cwiseAbs().minCoeff()));
        metrics.maximum = std::max (metrics.maximum, db (direct.cwiseAbs().maxCoeff()));
    }
    if (! m.s.direct_enabled)
        return metrics;

    const auto bins = logBins (m.s.direct_low_hz, std::min (12000., m.s.direct_high_hz), 360, nfft);
    const CMat q = directResponse (m, bins, nfft);
    std::vector<Vec> spectra;
    Mat levels (d.P, d.N);
    Vec trainLevels = Vec::Zero (d.N);
    for (int p = 0; p < d.P; ++p)
        for (int i = 0; i < d.N; ++i)
        {
            control.check();
            spectra.push_back (directWindowDb (d, p, i, bins, nfft));
            levels (p, i) = median (spectra.back());
        }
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

    void add (const Dataset& d, const Model& m, int p, const Prediction& response)
    {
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
            magnitude = std::max (magnitude, mag);
            angle = std::max (angle, degrees);
            worsening = std::max (worsening, mag - before);

            auto input = obj();
            put (input, "input", d.inputs[j]);
            put (input, "magnitude_rms_db", mag);
            put (input, "before_rms_db", before);
            put (input, "phase_rms_deg", degrees);
            inputs.append (input);
        }
        auto row = location (d, p);
        put (row, "inputs", inputs);
        seats.append (row);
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

    void add (const Dataset& d, const Model& m, int p, const Prediction& response, int step)
    {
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
                maximumRatio = std::max (maximumRatio, ratio);
            put (row, "baseline_loss", before);
            put (row, "realized_loss", after);
            put (row, "loss_ratio", ratio);
            rows.append (row);
        }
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
} // namespace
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
    const auto measurements = measure (d, m, nfft, control, [&] (int p, const Prediction& prediction)
    {
        acoustic.add (d, m, p, prediction);
        // The objective is defined on the design FFT grid. Every design bin
        // exists in a longer zero-padded transform, except when the holdout
        // itself would have been truncated by the original transform.
        if (d.lengths.row (p).maxCoeff() > m.nfft || m.fir.cols() > m.nfft)
            objective.add (d, m, p, predict (d, m, p, m.nfft, control), 1);
        else
            objective.add (d, m, p, prediction, nfft / m.nfft);
    });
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
