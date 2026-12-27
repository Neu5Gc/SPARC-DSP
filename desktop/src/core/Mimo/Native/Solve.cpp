// SPDX-License-Identifier: AGPL-3.0-only
#include "Design.h"
#include "../../../../../src/core/Math/OfflineFft.h"
#include <numeric>

namespace xtc::mimo::native
{
CVec rfft (const Vec& samples, int nfft)
{
    std::vector<C> buffer (static_cast<size_t> (nfft));
    std::copy_n (samples.data(), std::min<Eigen::Index> (samples.size(), nfft), buffer.begin());
    acoustic::offline::fft (buffer);
    return Eigen::Map<CVec> (buffer.data(), nfft / 2 + 1);
}

Vec irfft (const CVec& spectrum, int nfft)
{
    std::vector<C> buffer (static_cast<size_t> (nfft));
    const auto count = std::min<Eigen::Index> (spectrum.size(), nfft / 2 + 1);
    for (int i = 0; i < count; ++i)
    {
        buffer[i] = spectrum[i];
        if (i > 0 && i < nfft / 2) buffer[nfft-i] = std::conj (spectrum[i]);
    }
    acoustic::offline::fft (buffer, true);
    return Eigen::Map<CVec> (buffer.data(), nfft).real();
}

Vec convolve (const Vec& a, const Vec& b)
{
    require (a.size() && b.size(), "Missing convolution input.");
    if (a.size() == 1) return a[0] * b;
    if (b.size() == 1) return b[0] * a;
    const int length = static_cast<int> (a.size() + b.size() - 1);
    const int nfft = static_cast<int> (acoustic::offline::nextPower (size_t (length)));
    return irfft (rfft (a, nfft).cwiseProduct (rfft (b, nfft)), nfft).head (length);
}

double median (Vec x)
{
    require (x.size() && x.allFinite(), "Invalid median input.");
    auto* mid = x.data() + x.size() / 2;
    std::nth_element (x.data(), mid, x.data() + x.size());
    return (x.size() % 2) ? *mid : (*mid + *std::max_element (x.data(), mid)) * 0.5;
}

Vec geomspace (double lo, double hi, int count)
{
    require (lo > 0 && hi > 0 && count > 0, "Invalid logarithmic grid.");
    Vec out (count);
    const double start = std::log10 (lo);
    const double step = (std::log10 (hi) - start) / std::max (1, count-1);
    for (int i = 0; i < count; ++i) out[i] = std::pow (10.0, start + step * i);
    out[0] = lo;
    if (count > 1) out[count-1] = hi;
    return out;
}

Vec frequencies (const Indices& bins, int nfft)
{
    Vec f (Eigen::Index (bins.size()));
    for (int i = 0; i < f.size(); ++i) f[i] = double (bins[i]) * sr / nfft;
    return f;
}

static void unique (Indices& bins)
{
    std::sort (bins.begin(), bins.end());
    bins.erase (std::unique (bins.begin(), bins.end()), bins.end());
}

Indices logBins (double lo, double hi, int count, int nfft)
{
    Indices bins;
    for (double f : geomspace (lo, hi, count))
        bins.push_back (std::clamp (int (std::nearbyint (f * nfft / sr)), 0, nfft / 2));
    unique (bins);
    return bins;
}

Indices fitBins (int nfft)
{
    Indices bins = logBins (12, 800, 160, nfft);
    const auto high = logBins (850, 23500, 70, nfft);
    bins.insert (bins.end(), high.begin(), high.end());
    bins.push_back (0);
    bins.push_back (nfft / 2);
    for (int f = 20; f < 400; f += 5)
        bins.push_back (int (std::nearbyint (double (f) * nfft / sr)));
    unique (bins);
    return bins;
}

Indices denseBins (int nfft)
{
    Indices bins = logBins (1001, sr / 2, 1100, nfft);
    for (int i = 0; i <= 1000 * nfft / sr; ++i) bins.push_back (i);
    unique (bins);
    return bins;
}

double cap (const Dataset& d, const Settings& s, int i, int j, double f)
{
    const bool own = d.primary[j] == i;
    const double floorGain = amp (s.helper_stopband_db);
    if (s.source()) return !own && f >= 2*s.support_high_hz ? floorGain : 1.0;
    if (own) return amp (s.max_path_gain_db);
    const auto ramp = [] (double value) { return std::clamp (value, 0.0, 1.0); };
    const double lo = d.low[i], hi = std::min (d.high[i], s.support_high_hz);
    const double profile = ramp ((s.support_high_hz-f) / (0.25*s.support_high_hz))
                         * ramp ((f-lo) / std::max (5.0, lo*0.2))
                         * ramp ((hi-f) / std::max (5.0, hi*0.15));
    const auto gainLimit = i < d.helperGainDb.size() ? d.helperGainDb[i] : 6.0;
    return std::max (floorGain, amp (std::min (s.max_helper_gain_db, gainLimit))*profile);
}

std::vector<CMat> targetResponse (const Dataset& d, const Model& m, const Vec& f)
{
    // A fixed 800–4000 Hz grid sets level independently of the fitting grid.
    constexpr int size = 32768, start = (800*size+sr-1)/sr, end = 4000*size/sr;
    std::vector<CMat> out (size_t (d.P), CMat (f.size(), d.K));
    auto roll = sosResponse ({ butterworth (m.s.target_rolloff_hz, true) }, f);
    for (int j = 0; j < d.K; ++j)
    {
        const auto i = d.primary[j];
        Vec levels (d.P);
        for (int p = 0; p < d.P; ++p)
        {
            auto h = rfft (d.ir (p, i), size);
            levels[p] = median (h.segment (start, end-start+1).cwiseAbs().unaryExpr ([] (double v) { return db (v); }));
        }
        double reference = 0;
        for (int p : d.train) reference += levels[p];
        reference /= double (d.train.size());
        for (int p = 0; p < d.P; ++p)
        {
            const auto gain = amp (m.targetDb + levels[p] - reference);
            for (int b = 0; b < f.size(); ++b)
                out[p](b,j) = gain * roll[b] * phase (f[b], d.arrivals(p,i) + m.delay);
        }
    }
    return out;
}

static void realize (const Dataset& d, Model& m, const Mat& coefficients, const Control& control)
{
    const int cells = d.N * d.K;
    const auto& basis = m.basis;
    require (coefficients.rows() == cells && coefficients.allFinite(), "Invalid optimized matrix.");
    if (m.s.fir())
    {
        const int lowLength = int (basis.lowpassTaps.size()) + (basis.count-1)*basis.stride;
        int taps = 0;
        for (int i = 0; i < d.N; ++i)
            taps = std::max (taps, std::max (m.delay+1, lowLength + m.pathDelays.row (i).maxCoeff())
                                     + int (m.direct[i].taps.size()) - 1);
        require (taps > 0 && taps <= 524288 && int64_t (cells)*taps <= 33554432, "FIR export exceeds budget.");
        m.fir = Mat::Zero (cells, taps);
        for (int cell = 0; cell < cells; ++cell)
        {
            control.check();
            const int i = cell / d.K, j = cell % d.K;
            const int first = m.pathDelays(i,j);
            Vec low = Vec::Zero (std::max (m.delay+1, first + lowLength));
            for (int b = 0; b < basis.count; ++b)
                low.segment (first + b*basis.stride, basis.lowpassTaps.size()) += coefficients(cell,b)*basis.lowpassTaps;
            if (d.primary[j] == i) low[m.delay] += 1.0;
            const Vec taps64 = convolve (low, m.direct[i].taps);
            m.fir.row (cell).head (taps64.size()) = taps64.cast<float>().cast<double>().transpose();
        }
        require (m.fir.allFinite(), "Nonfinite FIR export.");
        return;
    }
    m.feed.resize (d.N, d.K);
    m.parallel.resize (size_t (cells));
    for (int cell = 0; cell < cells; ++cell)
    {
        m.feed(cell/d.K,cell%d.K) = coefficients(cell,0);
        for (int k = 0; k < basis.count; ++k)
        {
            Sos section {};
            for (int a = 0; a < 3; ++a)
            {
                section[a] = coefficients(cell,1+2*k)*basis.numerators[2*k][a]
                           + coefficients(cell,2+2*k)*basis.numerators[2*k+1][a];
                section[a+3] = basis.denominators[k][a];
            }
            m.parallel[cell].push_back (section);
        }
    }
}

Model solve (const Dataset& d, const Settings& s, const Control& control)
{
    Model m;
    m.s = s;
    m.delay = int (std::nearbyint (s.reference_delay_ms * 48));
    const int extra = int (std::nearbyint (s.helper_extra_ms * 48));
    int length = 0;
    double first = 524288.0, last = 0.0;
    for (int p : d.train)
    {
        first = std::min (first, d.arrivals.row(p).minCoeff());
        last = std::max (last, d.arrivals.row(p).maxCoeff());
        length = std::max (length, d.lengths.row(p).maxCoeff());
    }
    int support = s.lowpass_taps + s.fir_stride*s.fir_basis_count + s.direct_fir_taps
                + int (last-first) + m.delay + extra;
    if (!s.fir())
        support = std::max ({support, sr, s.iir_pole_strategy == "adaptive" ? int (std::nearbyint (s.iir_max_decay_ms*144)) : 0});
    m.nfft = int (acoustic::offline::nextPower (size_t (std::max (65536, length+support))));
    require (m.nfft <= 1048576, "Linear prediction FFT exceeds the offline budget.");
    const int64_t variables = d.N * (s.fir() ? s.fir_basis_count : 1 + 2*s.iir_sections);
    const auto factors = d.K*variables*variables;
    require (variables <= 1600 && factors <= 55000000, "Solver matrix too large. Reduce the basis count.");
    const auto fit = fitBins (m.nfft), dense = denseBins (m.nfft);
    const int64_t estimate = int64_t (d.P)*d.N*(d.lengths.maxCoeff()*8LL + (m.nfft/2+1)*16LL)
        + factors * 24 * (1 + (s.seat_protection ? int (d.train.size()) : 0))
        + int64_t (dense.size())*d.N*d.K*152 + int64_t (d.N)*d.K*support*16;
    require (estimate <= 2147483648LL, "MIMO exceeds 2 GiB working budget. Reduce positions, response length or basis count.");
    control.report ("Designing direct EQ and correction basis");
    prepareFilters (d, m, control);
    m.pathDelays = Eigen::MatrixXi::Zero (d.N, d.K);
    if (s.fir())
        for (int j = 0; j < d.K; ++j)
            for (int i = 0; i < d.N; ++i)
            {
                if (d.primary[j] == i) continue;
                double offset = -524288.0;
                for (int p : d.train) offset = std::max (offset, d.arrivals(p,d.primary[j])-d.arrivals(p,i));
                m.pathDelays(i,j) = std::max (0, int (std::ceil (offset)) + m.delay + extra);
            }

    Problem problem;
    problem.weights.resize (Eigen::Index (d.train.size()));
    for (int k = 0; k < problem.weights.size(); ++k) problem.weights[k] = d.weights[d.train[k]];
    problem.weights /= problem.weights.sum();
    const double scale = amp (m.targetDb);
    const auto prepare = [&] (Grid& grid, const Indices& bins, bool needAcoustics)
    {
        control.check();
        grid.f = frequencies (bins, m.nfft);
        grid.Q = directResponse (m, bins);
        grid.B = basisResponse (m, bins);
        if (!problem.norm.size())
            problem.norm = grid.B.cwiseAbs2().colwise().mean().transpose().cwiseSqrt().cwiseMax (1e-8);
        for (int k = 0; k < grid.B.cols(); ++k) grid.B.col(k) /= problem.norm[k];
        if (!needAcoustics) return;
        grid.T = targetResponse (d, m, grid.f);
        grid.H.resize (size_t (d.P));
        for (int p = 0; p < d.P; ++p)
        {
            grid.T[p] /= scale;
            grid.H[p].resize (grid.f.size(), d.N);
            for (int i = 0; i < d.N; ++i)
            {
                control.check();
                const auto h = rfft (d.ir (p,i), m.nfft);
                for (int k = 0; k < grid.f.size(); ++k) grid.H[p](k,i) = h[bins[k]] / scale;
            }
        }
    };
    const bool temporal = s.early_weight != 0 || s.late_weight != 0;
    prepare (problem.fit, fit, true);
    prepare (problem.dense, dense, s.source() && !temporal && !s.seat_protection);
    if (temporal)
    {
        problem.timeStride = 1 << std::max (0, int (std::floor (std::log2 (sr/std::max (1500.0, 8*s.support_high_hz)))));
        Indices timeBins (size_t (m.nfft / problem.timeStride / 2 + 1));
        std::iota (timeBins.begin(), timeBins.end(), 0);
        prepare (problem.time, timeBins, true);
    }
    problem.blend.resize (problem.fit.f.size());
    problem.fweight.resize (problem.fit.f.size());
    for (int b = 0; b < problem.fit.f.size(); ++b)
    {
        const double f = problem.fit.f[b];
        problem.blend[b] = std::clamp (std::log (s.support_high_hz / std::max (f, 0.1)) / std::log (1/0.65), 0., 1.)
                         * std::clamp ((f - s.correction_low_hz/2)/(s.correction_low_hz/2), 0., 1.);
        problem.fweight[b] = f >= s.correction_low_hz && f <= s.support_high_hz ? 1.0 : 0.3;
    }
    control.report ("Solving complete MIMO matrix");
    Mat coefficients = optimize (d, m, problem, control);
    for (int k = 0; k < coefficients.cols(); ++k) coefficients.col (k) /= problem.norm[k];
    put (m.stats, "design_fft_size", m.nfft);
    put (m.stats, "estimated_working_storage_bytes", juce::int64 (estimate));
    put (m.stats, "fit_frequency_count", int (fit.size()));
    put (m.stats, "constraint_frequency_count", int (dense.size()));
    realize (d, m, coefficients, control);
    return m;
}
}
