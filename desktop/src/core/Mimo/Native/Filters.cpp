// SPDX-License-Identifier: AGPL-3.0-only
#include "FiltersPrivate.h"
#include <algorithm>
#include <cmath>
#include <utility>

namespace xtc::mimo::native
{
Sos butterworth (double fc, bool highpass)
{
    const double w = 2 * pi * fc / sr;
    const double c = std::cos (w);
    const double alpha = std::sin (w) / std::sqrt (2.0);
    const double denominator = 1 + alpha;
    const double b0 = (highpass ? 1 + c : 1 - c) * 0.5 / denominator;
    return { b0, highpass ? -2 * b0 : 2 * b0, b0,
             1.0, -2 * c / denominator, (1 - alpha) / denominator };
}

CVec sosResponse (const Sections& sections, const Vec& f)
{
    CVec response = CVec::Ones (f.size());
    if (sections.empty()) return response;
    for (Eigen::Index k = 0; k < f.size(); ++k)
    {
        const C z = phase (f[k], 1);
        for (const Sos& s : sections)
            response[k] *= (s[0] + s[1] * z + s[2] * z * z)
                         / (s[3] + s[4] * z + s[5] * z * z);
    }
    return response;
}

Vec directWindowDb (const Dataset& data, int p, int i, const Indices& bins, int nfft)
{
    const double arrival = data.arrivals (p, i);
    const int end = data.directEnds (p, i);
    const auto& impulse = data.ir (p, i);
    require (arrival >= 0 && arrival < end && end <= impulse.size(), "Invalid direct window");
    Vec window = Vec::Zero (end);
    for (int k = std::max (0, int (std::floor (arrival)) - 32); k < end; ++k)
    {
        const double t = k - arrival;
        window[k] = impulse[k] * (0.5 + 0.5 * std::cos (pi * t / (t < 0 ? 32.0 : end - arrival)));
    }
    const CVec spectrum = rfft (window, nfft);
    Vec values (bins.size());
    for (size_t k = 0; k < bins.size(); ++k) values[k] = db (std::abs (spectrum[bins[k]]));
    return values;
}

namespace
{
Vec smoothSixthOctave (const Vec& f, const Vec& values)
{
    const double lower = std::exp2 (-1.0 / 12.0), upper = std::exp2 (1.0 / 12.0);
    Vec smoothed (f.size());
    Eigen::Index left = 0, right = 0;
    for (Eigen::Index k = 0; k < f.size(); ++k)
    {
        while (f[left] < f[k] * lower) ++left;
        while (right < f.size() && f[right] <= f[k] * upper) ++right;
        smoothed[k] = values.segment (left, right - left).mean();
    }
    return smoothed;
}

Vec minimumPhase (const Vec& f, const Vec& desired, const Vec& full, int nfft, int taps)
{
    // Interpolate in Hz with zero gain outside the design grid. Double the
    // positive quefrencies except Nyquist to obtain a causal real cepstrum.
    CVec logMagnitude = CVec::Zero (full.size());
    Eigen::Index right = 1;
    for (Eigen::Index k = 0; k < full.size(); ++k)
    {
        if (full[k] < f[0]) continue;
        while (right < f.size() && full[k] > f[right]) ++right;
        if (right == f.size()) break;
        const auto left = right - 1;
        const double fraction = (full[k] - f[left]) / (f[right] - f[left]);
        logMagnitude[k] = (desired[left] + fraction * (desired[right] - desired[left]))
                            * std::log (10.0) / 20.0;
    }
    Vec cepstrum = irfft (logMagnitude, nfft);
    cepstrum.segment (1, nfft / 2 - 1) *= 2.0;
    cepstrum.tail (nfft / 2 - 1).setZero();
    CVec response = rfft (cepstrum, nfft);
    for (auto& value : response) value = std::exp (value);
    return irfft (response, nfft).head (taps);
}

Vec trainingWeights (const Dataset& data)
{
    Vec weights (data.train.size());
    for (size_t row = 0; row < data.train.size(); ++row)
        weights[row] = data.weights[data.train[row]];
    return weights / weights.sum();
}

void prepareDirect (const Dataset& data, Model& model, const Control& control)
{
    const Settings& s = model.s;
    // Sample the lower octave of the physical FIR taper instead of
    // cutting the correction off abruptly at the old 250 Hz grid edge.
    const bool extend = s.fir() && !s.source() && s.direct_enabled && s.direct_low_hz < 500;
    const auto bins = logBins (extend ? 120 : 250, 20000, 500, model.nfft);
    const Vec f = frequencies (bins, model.nfft);
    const Vec weights = trainingWeights (data);
    const auto refBegin = std::lower_bound (f.data(), f.data() + f.size(), 800.0);
    const auto refEnd = std::upper_bound (refBegin, f.data() + f.size(), 4000.0);

    // Even when direct EQ is disabled the optimizer uses the same broadband
    // target level. No holdout position contributes to levels or filter fits.
    Mat levels (weights.size(), data.N);
    std::vector<Mat> spectra;
    for (int i = 0; i < data.N; ++i)
    {
        Mat values (weights.size(), f.size());
        for (size_t row = 0; row < data.train.size(); ++row)
        {
            control.check();
            const Vec measured = smoothSixthOctave (f, directWindowDb (data, data.train[row], i,
                                                                       bins, model.nfft));
            values.row (row) = measured.transpose();
            levels (row, i) = median (measured.segment (refBegin - f.data(), refEnd - refBegin));
        }
        spectra.push_back (std::move (values));
    }
    const Vec speakerLevels = levels.transpose() * weights;
    model.targetDb = median (speakerLevels);

    Vec full (model.nfft / 2 + 1);
    for (Eigen::Index k = 0; k < full.size(); ++k) full[k] = double (k) * sr / model.nfft;
    model.direct.clear();
    juce::Array<Var> reports;
    for (int i = 0; i < data.N; ++i)
    {
        control.check();
        Var report = obj();
        put (report, "enabled", s.direct_enabled);
        Direct filter;
        if (! s.direct_enabled)
        {
            filter.taps = Vec::Ones (1);
            model.direct.push_back (std::move (filter));
            reports.add (report);
            continue;
        }
        const Vec measured = spectra[i].transpose() * weights;
        Vec desired (f.size());
        for (Eigen::Index k = 0; k < f.size(); ++k)
        {
            const double fade = std::clamp (std::log2 (2 * f[k] / s.direct_low_hz), 0.0, 1.0)
                              * std::clamp (std::log2 (1.3 * s.direct_high_hz / f[k]) / std::log2 (1.3),
                                            0.0, 1.0);
            desired[k] = fade * std::clamp (model.targetDb - measured[k],
                                            -std::max (0.0, s.direct_max_cut_db - 0.5),
                                            s.direct_max_boost_db - 0.5);
        }
        CVec response;
        Var refinement;
        if (s.fir())
        {
            filter.taps = minimumPhase (f, desired, full, model.nfft, s.direct_fir_taps);
            response = rfft (filter.taps, model.nfft);
        }
        else
        {
            const Vec seatTargets = levels.col (i).array() + model.targetDb - speakerLevels[i];
            const Mat seatErrors = spectra[i].colwise() - seatTargets;
            filter.sos = fitEqualizer (f, desired, seatErrors, full, s, refinement, control);
            response = sosResponse (filter.sos, full);
        }
        require (response.allFinite(), "Non-finite direct EQ response");
        const double peak = db (response.cwiseAbs().maxCoeff());
        const double floorDb = db (response.cwiseAbs().minCoeff());
        double before = 0, after = 0;
        int points = 0;
        for (size_t k = 0; k < bins.size(); ++k)
        {
            if (f[k] < s.direct_low_hz || f[k] > std::min (s.direct_high_hz, 12000.0)) continue;
            const double x = measured[k] - model.targetDb;
            const double y = measured[k] + db (std::abs (response[bins[k]])) - model.targetDb;
            before += x * x;
            after += y * y;
            ++points;
        }
        require (points > 0, "Direct EQ band contains no design frequencies");
        put (report, "maximum_realized_boost_db", peak);
        put (report, "minimum_realized_gain_db", floorDb);
        put (report, "same_window_fit_rms_db", std::sqrt (after / points));
        put (report, "before_rms_db", std::sqrt (before / points));
        put (report, "within_boost_limit", peak <= s.direct_max_boost_db + 0.02);
        put (report, "joint_refinement", refinement);
        reports.add (report);
        model.direct.push_back (std::move (filter));
    }
    put (model.stats, "direct", Var (reports));
}

Vec lowpassImpulse (const Sections& sections, int length)
{
    Vec output = Vec::Zero (length);
    output[0] = 1.0;
    for (const auto& s : sections)
    {
        double z1 = 0, z2 = 0;
        for (double& sample : output)
        {
            const double y = s[0] / s[3] * sample + z1;
            z1 = s[1] / s[3] * sample - s[4] / s[3] * y + z2;
            z2 = s[2] / s[3] * sample - s[5] / s[3] * y;
            sample = y;
        }
    }
    return output;
}

// Only late training responses propose extra poles. Normalize each path before
// combining positions, so that a loud speaker does not dominate peak selection.
std::vector<double> latePeaks (const Dataset& data, const Settings& s, const Control& control)
{
    constexpr int nfft = 65536;
    const int first = int (std::ceil (16.0 * nfft / sr));
    const int last = int (std::floor (1.5 * s.support_high_hz * nfft / sr));
    const Vec weights = trainingWeights (data);
    Vec score = Vec::Zero (last - first + 1);
    for (size_t row = 0; row < data.train.size(); ++row)
    {
        const int p = data.train[row];
        Vec paths = Vec::Zero (score.size());
        for (int i = 0; i < data.N; ++i)
        {
            control.check();
            const int at = int (std::ceil (data.arrivals (p, i)));
            const int left = at + 80 * sr / 1000;
            const int right = std::min (data.lengths (p, i), at + 600 * sr / 1000);
            if (left >= right) continue;
            Vec signal = data.ir (p, i).segment (left, right - left);
            if (signal.size() > 1)
                for (Eigen::Index k = 0; k < signal.size(); ++k)
                    signal[k] *= 0.5 - 0.5 * std::cos (2 * pi * double (k) / double (signal.size() - 1));
            const Vec power = rfft (signal, nfft).segment (first, score.size()).cwiseAbs2();
            paths += power / std::max (power.sum(), 1e-30);
        }
        score += weights[row] * (paths / double (data.N));
    }
    require (score.allFinite(), "Non-finite late measurement power");
    Indices peaks;
    for (int k = 0; k < score.size(); ++k)
        if ((k == 0 || score[k] >= score[k - 1])
            && (k + 1 == score.size() || score[k] >= score[k + 1]))
            peaks.push_back (k);
    std::stable_sort (peaks.begin(), peaks.end(), [&score] (int a, int b)
    {
        // Preserve ascending frequency when rounded powers agree.
        return std::nearbyint (score[a] * 1e12) > std::nearbyint (score[b] * 1e12);
    });
    std::vector<double> selected;
    for (const int index : peaks)
    {
        const double f = double (first + index) * sr / nfft;
        if (std::all_of (selected.begin(), selected.end(), [f] (double v)
                         { return std::abs (std::log2 (f / v)) > 0.12; }))
            selected.push_back (f);
        if (int (selected.size()) >= (s.iir_sections + 1) / 2) break;
    }
    require (! selected.empty(), "Cannot locate a late-response pole");
    return selected;
}

void appendPole (Basis& basis, double frequency, double radius)
{
    const double angle = 2 * pi * frequency / sr;
    const std::array<double, 3> a { 1, -2 * radius * std::cos (angle), radius * radius };
    const double scale = std::abs (a[0] + a[1] * std::polar (1.0, -angle)
                                         + a[2] * std::polar (1.0, -2 * angle));
    const double slope = scale / (2 * std::sin (angle / 2));
    basis.denominators.push_back (a);
    basis.numerators.push_back ({ scale, 0, 0 });
    basis.numerators.push_back ({ slope, -slope, 0 });
}

Basis prepareBasis (const Dataset& data, const Settings& s, const Control& control)
{
    Basis basis;
    const Sections lowpass (2, butterworth (s.support_high_hz * 0.7));
    if (s.fir())
    {
        basis.count = s.fir_basis_count;
        basis.stride = s.fir_stride;
        basis.lowpassTaps = lowpassImpulse (lowpass, s.lowpass_taps);
        return basis;
    }

    basis.lowpassSos = lowpass;
    basis.count = s.iir_sections;
    const bool adaptive = s.iir_pole_strategy == "adaptive";
    const int broad = adaptive ? std::max (2, basis.count / 2) : basis.count;
    const auto decayRadius = [] (double ms) { return std::exp (-std::log (1000.0) / (sr * ms / 1000)); };
    const double limit = adaptive ? decayRadius (s.iir_max_decay_ms) : 1.0;
    const Vec logarithmic = geomspace (16, s.support_high_hz * 1.5, broad);
    for (double f : logarithmic)
        appendPole (basis, f, std::min (std::exp (-pi * (f / 2.5) / sr), limit));
    if (adaptive)
    {
        const auto peaks = latePeaks (data, s, control);
        for (int k = 0; k < basis.count - broad; ++k)
        {
            const double ms = std::min (s.iir_max_decay_ms, k % 2 == 0 ? 120.0 : 500.0);
            appendPole (basis, peaks[size_t (k / 2) % peaks.size()], decayRadius (ms));
        }
    }
    return basis;
}
} // namespace

void prepareFilters (const Dataset& data, Model& model, const Control& control)
{
    control.check();
    prepareDirect (data, model, control);
    control.report ("Preparing low-frequency correction basis");
    model.basis = prepareBasis (data, model.s, control);
}

CMat directResponse (const Model& model, const Indices& bins, int nfft)
{
    if (nfft == 0) nfft = model.nfft;
    const Vec f = frequencies (bins, nfft);
    CMat result (f.size(), model.direct.size());
    for (size_t i = 0; i < model.direct.size(); ++i)
    {
        const auto& filter = model.direct[i];
        if (filter.taps.size() == 0)
            result.col (i) = sosResponse (filter.sos, f);
        else if (filter.taps.size() == 1)
            result.col (i).setConstant (filter.taps[0]);
        else
        {
            const CVec response = rfft (filter.taps, nfft);
            for (size_t k = 0; k < bins.size(); ++k) result (k, i) = response[bins[k]];
        }
    }
    return result;
}

CMat basisResponse (const Model& model, const Indices& bins)
{
    const Basis& basis = model.basis;
    const Vec f = frequencies (bins, model.nfft);
    if (model.s.fir())
    {
        CMat result (f.size(), basis.count);
        const CVec response = rfft (basis.lowpassTaps, model.nfft);
        for (int k = 0; k < basis.count; ++k)
            for (size_t b = 0; b < bins.size(); ++b)
                result (b, k) = response[bins[b]] * phase (f[b], k * basis.stride);
        return result;
    }

    CMat result (f.size(), 1 + 2 * basis.count);
    result.col (0) = sosResponse (basis.lowpassSos, f);
    for (Eigen::Index b = 0; b < f.size(); ++b)
    {
        const C z = phase (f[b], 1);
        for (int k = 0; k < basis.count; ++k)
        {
            const auto& a = basis.denominators[k];
            const C den = a[0] + a[1] * z + a[2] * z * z;
            for (int offset = 0; offset < 2; ++offset)
            {
                const int column = 2 * k + offset;
                const auto& num = basis.numerators[column];
                result (b, 1 + column) = ((num[0] + num[1] * z + num[2] * z * z) / den) * result (b, 0);
            }
        }
    }
    return result;
}
} // namespace xtc::mimo::native
