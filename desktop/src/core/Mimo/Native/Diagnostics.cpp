// SPDX-License-Identifier: AGPL-3.0-only
#include "EvaluationPrivate.h"
#include <algorithm>
#include <cmath>
#include <limits>
#include <numeric>

namespace xtc::mimo::native::evaluation
{
namespace
{
struct Drive
{
    double maximumRow = 0, excess = -std::numeric_limits<double>::infinity(), stopExcess = 0;
    int row = -1, cell = -1, input = -1;
    double rowHz = 0, cellHz = 0;

    void inspect (const Dataset& d, const Settings& s, int i, int j, double hz, double magnitude)
    {
        // A non-finite coefficient cannot appear in the JSON artifact.
        require (std::isfinite (magnitude), "Non-finite realized MIMO response.");
        const auto delta = magnitude - cap (d, s, i, j, hz);
        if (delta > excess || (delta == excess && cell == i && hz < cellHz))
        {
            excess = delta;
            cell = i;
            input = j;
            cellHz = hz;
        }
        if (i != d.primary[j] && hz >= 2 * s.support_high_hz)
            stopExcess = std::max (stopExcess, magnitude - amp (s.helper_stopband_db));
    }

    void sum (int i, double hz, double gain)
    {
        require (std::isfinite (gain), "Non-finite coherent MIMO row sum.");
        if (gain > maximumRow)
        {
            maximumRow = gain;
            row = i;
            rowHz = hz;
        }
    }

    Var report (const Dataset& d, int count) const
    {
        auto result = obj();
        require (cell >= 0, "No MIMO path evaluated.");
        auto worstCell = obj();
        put (worstCell, "frequency_hz", cellHz);
        put (worstCell, "output", d.speakers[cell]);
        put (worstCell, "input", d.inputs[input]);
        Var worstRow;
        if (row >= 0)
        {
            worstRow = obj();
            put (worstRow, "frequency_hz", rowHz);
            put (worstRow, "output", d.speakers[row]);
        }
        put (result, "frequency_bins", count);
        put (result, "maximum_row_gain_linear", maximumRow);
        put (result, "maximum_cell_cap_excess", excess);
        put (result, "maximum_helper_stopband_excess", stopExcess);
        put (result, "worst_cell", worstCell);
        put (result, "worst_row", worstRow);
        put (result, "finite", true); // every bin checked before the report is constructed
        put (result, "continuous_frequency_proof", false);
        return result;
    }
};

Prediction predictPosition (const Dataset& d, const Model& m, int p, int nfft,
                            const Control& control, Drive* drive)
{
    const int count = nfft / 2 + 1;
    Prediction result { CMat (count, d.N), CMat::Zero (count, d.K) };
    for (int i = 0; i < d.N; ++i)
    {
        control.check();
        result.H.col (i) = rfft (d.ir (p, i), nfft);
    }

    if (m.s.fir())
    {
        for (int i = 0; i < d.N; ++i)
        {
            Vec rowSum = Vec::Zero (count);
            for (int j = 0; j < d.K; ++j)
            {
                control.check();
                const CVec path = rfft (m.fir.row (i * d.K + j).transpose(), nfft);
                result.Y.col (j).array() += result.H.col (i).array() * path.array();
                if (drive != nullptr)
                    for (int k = 0; k < count; ++k)
                    {
                        const auto magnitude = std::abs (path[k]);
                        drive->inspect (d, m.s, i, j, double (k) * sr / nfft, magnitude);
                        rowSum[k] += magnitude;
                    }
            }
            if (drive != nullptr)
                for (int k = 0; k < count; ++k)
                    drive->sum (i, double (k) * sr / nfft, rowSum[k]);
        }
    }
    else
    {
        for (int first = 0; first < count; first += 2048)
        {
            control.check();
            const int size = std::min (2048, count - first);
            Indices bins (static_cast<size_t> (size));
            std::iota (bins.begin(), bins.end(), first);
            const CMat filters = matrixResponse (d, m, nfft, bins);
            for (int i = 0; i < d.N; ++i)
                for (int j = 0; j < d.K; ++j)
                    result.Y.col (j).segment (first, size).array()
                        += result.H.col (i).segment (first, size).array() * filters.col (i * d.K + j).array();

            if (drive != nullptr)
                for (int k = 0; k < size; ++k)
                {
                    const double hz = double (first + k) * sr / nfft;
                    for (int i = 0; i < d.N; ++i)
                    {
                        double gain = 0;
                        for (int j = 0; j < d.K; ++j)
                        {
                            const auto magnitude = std::abs (filters (k, i * d.K + j));
                            drive->inspect (d, m.s, i, j, hz, magnitude);
                            gain += magnitude;
                        }
                        drive->sum (i, hz, gain);
                    }
                }
        }
    }
    require (result.H.allFinite() && result.Y.allFinite(), "Non-finite MIMO prediction.");
    return result;
}

double energyChange (double before, double after)
{
    return 10 * std::log10 (std::max (after, 1e-30) / std::max (before, 1e-30));
}

// The imaginary part of the analytic signal is its Hilbert transform. Reuse
// the filtered spectrum and force DC and Nyquist to zero in quadrature.
Vec analyticPower (CVec spectrum, const Vec& signal)
{
    spectrum *= C (0, -1);
    spectrum[0] = spectrum[spectrum.size() - 1] = C {};
    const auto quadrature = irfft (spectrum, static_cast<int> (signal.size()));
    return signal.array().square() + quadrature.array().square();
}

struct Band
{
    double center = 0, delay = 0;
    CVec transfer;
    Vec changes, fractions;

    Band (double hz, const Vec& f, int count)
        : center (hz), changes (count), fractions (count)
    {
        const auto hp = butterworth (hz / std::sqrt (2.), true);
        const auto lp = butterworth (hz * std::sqrt (2.));
        const Sections sections { hp, hp, lp, lp };
        transfer = sosResponse (sections, f);
        Vec around (2);
        around << hz - .01, hz + .01;
        const auto probe = sosResponse (sections, around);
        delay = -std::arg (probe[1] / probe[0]) * sr / (2 * pi * .02);
        require (std::isfinite (delay), "Invalid analysis band group delay.");
    }

    Var summary() const
    {
        auto report = obj();
        put (report, "center_hz", center);
        put (report, "late_80_300_change_median_db", median (changes));
        put (report, "late_80_300_change_worst_db", changes.maxCoeff());
        put (report, "late_fraction_change_median_db", median (fractions));
        return report;
    }
};

Var bandReport (const Dataset& d, int p, int j, double reference, int nfft,
                const CVec& baseline, const Eigen::Ref<const CVec>& prediction, Band& band)
{
    const int primary = d.primary[j];
    const double arrival = d.arrivals (p, primary);
    const double origin = arrival + reference + band.delay;
    const double measured = (d.lengths (p, primary) - arrival) / sr * 1000;
    CVec pre = baseline.cwiseProduct (band.transfer);
    CVec post = prediction.cwiseProduct (band.transfer);
    const Vec before = irfft (pre, nfft), after = irfft (post, nfft);
    const double totalBefore = before.squaredNorm(), totalAfter = after.squaredNorm();
    const double totalChange = energyChange (totalBefore, totalAfter);
    auto windows = list();
    constexpr int edges[] { -80, 0, 20, 80, 300, 500 };
    const auto sample = [origin, nfft] (int t)
    {
        return std::clamp (int (std::nearbyint (origin + t * (sr / 1000.0))), 0, nfft);
    };
    for (int i = 0; i < 5; ++i)
    {
        const int lo = edges[i], hi = edges[i + 1], start = sample (lo), end = sample (hi);
        const double a = before.segment (start, end - start).squaredNorm();
        const double b = after.segment (start, end - start).squaredNorm();
        const double delta = energyChange (a, b);
        auto interval = obj();
        put (interval, "window_ms", list ({ lo, hi }));
        put (interval, "before_energy", a);
        put (interval, "after_energy", b);
        put (interval, "change_db", delta);
        put (interval, "complete_measured_window", origin + lo * (sr / 1000.0) >= 0 && hi <= measured);
        put (interval, "near_digital_floor", a < std::max (totalBefore * 1e-10, 1e-30));
        windows.append (interval);
        if (lo == 80)
        {
            band.changes[p * d.K + j] = delta;
            band.fractions[p * d.K + j] = delta - totalChange;
        }
    }

    const Vec a = analyticPower (std::move (pre), before);
    const Vec b = analyticPower (std::move (post), after);
    const double peak = std::max (a.maxCoeff(), 1e-30);
    auto curves = list();
    for (int t = -40; t <= 500; t += 5)
    {
        const int first = sample (t), length = std::min (nfft - first, sr / 200);
        require (length > 0, "ETC envelope exceeds evaluation FFT support.");
        curves.append (list ({ t, energyChange (peak, a.segment (first, length).mean()),
                                   energyChange (peak, b.segment (first, length).mean()) }));
    }

    auto report = location (d, p, j);
    put (report, "center_hz", band.center);
    put (report, "analysis_group_delay_ms", band.delay / sr * 1000);
    put (report, "origin", "primary arrival + reference + causal analysis center group delay");
    put (report, "arrival_qualified", d.timingQualified);
    put (report, "observed_after_arrival_ms", measured);
    put (report, "windows", windows);
    put (report, "late_80_300_fraction_change_db", band.fractions[p * d.K + j]);
    put (report, "total_energy_change_db", totalChange);
    put (report, "etc_5ms_db_relative_before_peak", curves);
    return report;
}
} // namespace

Prediction predict (const Dataset& d, const Model& m, int p, int nfft, const Control& control)
{
    return predictPosition (d, m, p, nfft, control, nullptr);
}

Diagnostics measure (const Dataset& d, const Model& m, int nfft, const Control& control,
                     const Visitor& visit)
{
    const int count = nfft / 2 + 1;
    const Vec f = Vec::LinSpaced (count, 0., sr * .5);
    std::vector<Band> bands;
    bands.reserve (9);
    for (double hz : { 31.5, 63., 125., 250., 500., 1000., 2000., 4000., 8000. })
    {
        control.check();
        bands.emplace_back (hz, f, d.P * d.K);
    }
    const auto lp = butterworth (m.s.support_high_hz);
    const CVec low = sosResponse ({ lp, lp }, f);
    CVec delay (count);
    for (int k = 0; k < count; ++k)
        delay[k] = phase (f[k], m.delay);

    Drive drive;
    auto reports = list(), late = list();
    for (int p = 0; p < d.P; ++p)
    {
        control.report ("Validation: position " + String (p + 1) + " / " + String (d.P));
        const auto prediction = predictPosition (d, m, p, nfft, control, p == 0 ? &drive : nullptr);
        visit (p, prediction);

        for (int j = 0; j < d.K; ++j)
        {
            const int primary = d.primary[j];
            const CVec baseline = prediction.H.col (primary).cwiseProduct (delay);
            const auto filtered = prediction.Y.col (j);
            const int offset = int (d.arrivals (p, primary)) + m.delay
                             + int (std::nearbyint (m.s.late_start_ms * sr / 1000.));
            const int tail = std::max (0, nfft - offset);
            const double a = irfft (baseline.cwiseProduct (low), nfft).tail (tail).squaredNorm();
            const double b = irfft (filtered.cwiseProduct (low), nfft).tail (tail).squaredNorm();
            auto row = location (d, p, j);
            put (row, "start_after_arrival_ms", m.s.late_start_ms);
            put (row, "absolute_energy_change_db", energyChange (a, b));
            late.append (row);

            for (auto& band : bands)
            {
                control.check();
                reports.append (bandReport (d, p, j, m.delay, nfft, baseline, filtered, band));
            }
        }
    }

    auto summary = list();
    for (const auto& band : bands)
        summary.append (band.summary());
    auto etc = obj();
    put (etc, "bands", summary);
    put (etc, "per_position_input", reports);
    put (etc, "notes", list ({
        "Negative energy change means less predicted energy; it is not a measured T60 reduction.",
        "Same causal fourth-order HP and LP analysis for before/after; center group delay aligns gates approximately, not all frequencies exactly.",
        "5 ms Hilbert-envelope ETC bins use the same before peak; causal signal-square energy is used for window integrals.",
        "Finite recordings and unknown noise floors limit decay claims; Hilbert envelopes have analysis boundary leakage.",
        "Fraction-normalized late energy distinguishes total attenuation from a change in temporal distribution." }));
    return { drive.report (d, count), etc, late };
}
}
