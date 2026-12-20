#include "BrirPeakCorrespondence.h"

#include <algorithm>
#include <cmath>
#include <complex>
#include <limits>
#include <numeric>
#include <stdexcept>
#include <tuple>

namespace xtc::spatial::correspondence
{
namespace
{
constexpr double fs = 48000.0, usPerSample = 1.0e6 / fs;
constexpr double pi = 3.1415926535897932384626433832795;
constexpr std::size_t maximumSamples = 1048576, maximumEdges = 512;
void checkCancel (const Cancel& cancel)
{
    if (cancel && cancel()) throw std::runtime_error ("cancelled");
}
void validate (const std::vector<float>& y, const Cancel& cancel)
{
    if (y.empty() || y.size() > maximumSamples) throw std::runtime_error ("unsupported_impulse_length");
    for (std::size_t i = 0; i < y.size(); ++i)
    {
        if ((i & 4095u) == 0) checkCancel (cancel);
        if (! std::isfinite (y[i])) throw std::runtime_error ("nonfinite_impulse");
    }
}
double median (std::vector<double> x)
{
    if (x.empty()) return 0.0;
    std::sort (x.begin(), x.end());
    const auto n = x.size();
    return n % 2 != 0 ? x[n / 2] : (x[n / 2 - 1] + x[n / 2]) * 0.5;
}
double sigma (const std::vector<float>& y, int baselineSamples)
{
    if(baselineSamples<32||baselineSamples>960)throw std::runtime_error("invalid_noise_baseline_length");
    const auto n = std::min<std::size_t> ((size_t)baselineSamples, y.size());
    std::vector<double> v (y.begin(), y.begin() + static_cast<std::ptrdiff_t> (n));
    const double med = median (v);
    for (auto& x : v) x = std::abs (x - med);
    return median (std::move (v)) / .6744897501960817;
}
double interpolate (const std::vector<float>& y, double t)
{
    t = std::clamp (t, 0.0, static_cast<double> (y.size() - 1));
    const auto i = static_cast<std::size_t> (t);
    return static_cast<double> (y[i]) + (t - static_cast<double> (i))
         * (static_cast<double> (y[std::min (i + 1, y.size() - 1)]) - static_cast<double> (y[i]));
}
// scipy.signal.find_peaks local maxima, including the floor midpoint of plateaus.
std::vector<int> maxima (const std::vector<double>& x)
{
    std::vector<int> result;
    for (int i = 1, n = static_cast<int> (x.size()); i + 1 < n; ++i)
    {
        if (x[static_cast<std::size_t> (i - 1)] >= x[static_cast<std::size_t> (i)]) continue;
        int j = i;
        while (j + 1 < n && x[static_cast<std::size_t> (j + 1)] == x[static_cast<std::size_t> (i)]) ++j;
        if (j + 1 < n && x[static_cast<std::size_t> (j + 1)] < x[static_cast<std::size_t> (i)])
            result.push_back ((i + j) / 2);
        i = j;
    }
    return result;
}
struct PeakShape { double prominence = 0.0, width = 0.0; };
PeakShape peakShape (const std::vector<double>& x, int k)
{
    const double height = x[static_cast<std::size_t> (k)];
    int lb = k, rb = k;
    double leftMin = height, rightMin = height;
    for (int i = k; i >= 0 && x[static_cast<std::size_t> (i)] <= height; --i)
        if (x[static_cast<std::size_t> (i)] < leftMin) { leftMin = x[static_cast<std::size_t> (i)]; lb = i; }
    for (int i = k; i < static_cast<int> (x.size()) && x[static_cast<std::size_t> (i)] <= height; ++i)
        if (x[static_cast<std::size_t> (i)] < rightMin) { rightMin = x[static_cast<std::size_t> (i)]; rb = i; }
    const double prominence = height - std::max (leftMin, rightMin), level = height - prominence * .5;
    int l = k, r = k;
    while (l > lb && x[static_cast<std::size_t> (l)] > level) --l;
    while (r < rb && x[static_cast<std::size_t> (r)] > level) ++r;
    double lt = l, rt = r;
    if (x[static_cast<std::size_t> (l)] < level)
        lt += (level - x[static_cast<std::size_t> (l)]) / (x[static_cast<std::size_t> (l + 1)] - x[static_cast<std::size_t> (l)]);
    if (x[static_cast<std::size_t> (r)] < level)
        rt -= (level - x[static_cast<std::size_t> (r)]) / (x[static_cast<std::size_t> (r - 1)] - x[static_cast<std::size_t> (r)]);
    return { prominence, rt - lt };
}
struct Positioned { const Feature* feature = nullptr; double t = 0.0; };
using PositionedFeatures = std::vector<Positioned>;
PositionedFeatures transform (const Features& f, double offset)
{
    if (! f.error.empty()) throw std::runtime_error (f.error);
    if (! std::isfinite (offset) || f.peaks.size() > 84) throw std::runtime_error ("invalid_feature_set");
    PositionedFeatures out;
    for (const auto& p : f.peaks)
    {
        if (! std::isfinite (p.time) || ! std::isfinite (p.width) || ! std::isfinite (p.ratio)
            || ! std::isfinite (p.prominence) || ! std::isfinite (p.afterMs) || p.width <= 0.0
            || p.ratio <= 0.0 || (p.polarity != 1 && p.polarity != -1)
            || ! std::all_of (p.patch.begin(), p.patch.end(), [] (double x) { return std::isfinite (x); }))
            throw std::runtime_error ("invalid_peak_feature");
        const double timeUs = (p.time + offset) * usPerSample;
        if (! std::isfinite (timeUs)) throw std::runtime_error ("invalid_feature_offset");
        if (p.afterMs >= -.1 && p.afterMs <= 1.25) out.push_back ({ &p, timeUs });
    }
    return out;
}
struct Edge
{
    int i = 0, j = 0;
    Positioned left, right;
    double lag = 0.0, cosine = 0.0;
};
std::vector<Candidate> candidates (const PositionedFeatures& a, const PositionedFeatures& b,
                                   double height, double tolerance, int minimum, const Cancel& cancel)
{
    PositionedFeatures aa, bb;
    for (const auto& p : a) if (p.feature->ratio >= height && p.feature->prominence >= height) aa.push_back (p);
    for (const auto& p : b) if (p.feature->ratio >= height && p.feature->prominence >= height) bb.push_back (p);
    std::vector<Edge> edges;
    for (int i = 0; i < static_cast<int> (aa.size()); ++i)
        for (int j = 0; j < static_cast<int> (bb.size()); ++j)
        {
            const auto &p = *aa[static_cast<std::size_t> (i)].feature, &q = *bb[static_cast<std::size_t> (j)].feature;
            const double width = p.width / q.width, amp = p.ratio / q.ratio;
            const double cosine = std::inner_product (p.patch.begin(), p.patch.end(), q.patch.begin(), 0.0);
            const double lag = bb[static_cast<std::size_t> (j)].t - aa[static_cast<std::size_t> (i)].t;
            if (p.polarity == q.polarity && width >= .4 && width <= 2.5 && amp >= .2 && amp <= 5.0 && cosine >= .5 && std::abs (lag) <= 250.0)
            {
                edges.push_back ({ i, j, aa[static_cast<std::size_t> (i)], bb[static_cast<std::size_t> (j)], lag, cosine });
                if (edges.size() > maximumEdges) throw std::runtime_error ("correspondence_complexity_limit");
            }
        }
    std::vector<Candidate> result;
    // Dynamic programming exactly preserves Python's length, then cosine-sum,
    // then first encountered tie choice; edges already have stable (i,j) order.
    for (std::size_t seedIndex = 0; seedIndex < edges.size(); ++seedIndex)
    {
        checkCancel (cancel);
        const auto& seed = edges[seedIndex];
        struct Path { int last = 0, length = 0; double sum = 0.0; };
        std::vector<Path> paths;
        for (std::size_t ei = 0; ei < edges.size(); ++ei)
        {
            const auto& e = edges[ei];
            if (e.i < seed.i || e.j < seed.j || e.left.t - seed.left.t < 0.0 || e.left.t - seed.left.t > 800.0
                || e.right.t - seed.right.t < 0.0 || e.right.t - seed.right.t > 800.0 || std::abs (e.lag - seed.lag) > tolerance) continue;
            if (ei == seedIndex) { paths.push_back ({ static_cast<int> (ei), 1, e.cosine }); continue; }
            Path best;
            for (const auto& p : paths)
            {
                const auto& last = edges[static_cast<std::size_t> (p.last)];
                if (last.i < e.i && last.j < e.j && std::tie (p.length, p.sum) > std::tie (best.length, best.sum)) best = p;
            }
            if (best.length > 0) paths.push_back ({ static_cast<int> (ei), best.length + 1, best.sum + e.cosine });
        }
        Path best;
        for (const auto& p : paths) if (std::tie (p.length, p.sum) > std::tie (best.length, best.sum)) best = p;
        if (best.length < minimum || best.sum / best.length < .65) continue;
        result.push_back ({ *seed.left.feature, *seed.right.feature, best.length, best.sum / best.length,
                            seed.cosine, seed.lag, (seed.left.feature->afterMs + seed.right.feature->afterMs) * 500.0 });
    }
    std::stable_sort (result.begin(), result.end(), [] (const Candidate& a1, const Candidate& b1)
    {
        return std::make_tuple (a1.earlinessUs, -a1.eventCount, -a1.meanCosine)
             < std::make_tuple (b1.earlinessUs, -b1.eventCount, -b1.meanCosine);
    });
    return result;
}
std::vector<std::string> gates (const PositionedFeatures& a, double offsetA, const PositionedFeatures& b, double offsetB,
                                const Candidate& c, double prefix, double gap, bool strict)
{
    std::vector<std::string> why;
    if (std::max (c.left.afterMs, c.right.afterMs) * 1000.0 > 500.0)
        why.emplace_back (strict ? "anchor_too_late_after_onset" : "late_anchor");
    const auto prior = [prefix, gap] (const PositionedFeatures& f, double anchor)
    { return std::any_of (f.begin(), f.end(), [=] (const Positioned& p) { return p.feature->ratio >= prefix && p.t < anchor - gap; }); };
    if (prior (a, (c.left.time + offsetA) * usPerSample) != prior (b, (c.right.time + offsetB) * usPerSample))
        why.emplace_back (strict ? "unmatched_early_strong_lobe" : "unmatched_early_lobe");
    return why;
}
using Complex = std::complex<double>;
// Only the source 8192-point FFT's 8--20 kHz bins are needed. The gated IR
// spans at most 86 samples; direct double-precision evaluation avoids FFT
// single-precision differences while retaining the exact frequency grid.
std::vector<Complex> spectrum (const std::vector<float>& y, double anchor, double tailMs, const Cancel& cancel)
{
    constexpr int nfft = 8192, firstBin = 1366, lastBin = 3413;
    const double pre = 12.0, tail = tailMs * 48.0, end = tail - std::min (7.2, tail / 3.0);
    const int lo = std::max (0, static_cast<int> (std::floor (anchor - pre)) - 1);
    const int hi = std::min (static_cast<int> (y.size()), static_cast<int> (std::ceil (anchor + tail)) + 1);
    std::vector<double> gated;
    for (int i = lo; i < hi; ++i)
    {
        const double t = i - anchor;
        double w = 1.0;
        if (t < -pre || t > tail) w = 0.0;
        else if (t < -3.84) w = .5 - .5 * std::cos (pi * (t + pre) / (pre - 3.84));
        else if (t > end) w = .5 + .5 * std::cos (pi * (t - end) / (tail - end));
        gated.push_back (y[static_cast<std::size_t> (i)] * w);
    }
    std::vector<Complex> result;
    result.reserve (lastBin - firstBin + 1);
    for (int bin = firstBin; bin <= lastBin; ++bin)
    {
        if ((bin & 127) == 0) checkCancel (cancel);
        const double omega = 2.0 * pi * bin / nfft;
        const Complex step = std::polar (1.0, -omega);
        Complex phase = std::polar (1.0, omega * (anchor - lo)), sum {};
        for (double v : gated) { sum += v * phase; phase *= step; }
        result.push_back (sum);
    }
    return result;
}
std::vector<double> curve (const std::vector<Complex>& a, const std::vector<Complex>& b,
                           const std::vector<double>& shiftsUs, const Cancel& cancel)
{
    std::vector<Complex> cross (a.size());
    double base = 0.0, ideal = 0.0;
    for (std::size_t i = 0; i < a.size(); ++i)
    {
        cross[i] = a[i] * std::conj (b[i]);
        base += std::norm (a[i]) + std::norm (b[i]);
        const double sum = std::abs (a[i]) + std::abs (b[i]); ideal += sum * sum;
    }
    std::vector<double> result;
    result.reserve (shiftsUs.size());
    for (std::size_t k = 0; k < shiftsUs.size(); ++k)
    {
        if ((k & 31u) == 0) checkCancel (cancel);
        const double omega = 2.0 * pi * (shiftsUs[k] * fs / 1.0e6) / 8192.0;
        const Complex step = std::polar (1.0, omega);
        Complex phase = std::polar (1.0, omega * 1366.0), sum {};
        for (auto x : cross) { sum += x * phase; phase *= step; }
        result.push_back (10.0 * std::log10 (std::max ((base + 2.0 * sum.real()) / std::max (ideal, 1e-30), 1e-15)));
    }
    return result;
}
} // namespace

Features extractFeatures (const std::vector<float>& y, int onset, const Cancel& cancel, int noiseBaselineSamples)
{
    Features out;
    try
    {
        validate (y, cancel);
        if (onset < 0 || onset >= static_cast<int> (y.size())) throw std::runtime_error ("invalid_onset");
        out.onset = onset;
        const int lo = std::max (0, onset - 12), hi = std::min (static_cast<int> (y.size()), onset + 72);
        for (int i = lo; i < hi; ++i) out.reference = std::max (out.reference, std::abs (static_cast<double> (y[static_cast<std::size_t> (i)])));
        if (out.reference <= std::numeric_limits<double>::min()) throw std::runtime_error ("silent_direct_window");
        out.noise = std::max (sigma (y,noiseBaselineSamples), out.reference * 1e-12);
        for (int sign : { 1, -1 })
        {
            std::vector<double> z;
            for (int i = lo; i < hi; ++i) z.push_back (sign * static_cast<double> (y[static_cast<std::size_t> (i)]));
            int ordinal = 0;
            for (int k : maxima (z))
            {
                checkCancel (cancel);
                if (z[static_cast<std::size_t> (k)] < std::max (.005 * out.reference, 8.0 * out.noise)) continue;
                const auto shape = peakShape (z, k);
                if (shape.prominence < std::max (.003 * out.reference, 6.0 * out.noise)) continue;
                Feature f; const int i = k + lo;
                f.time = i; f.polarity = sign; f.ordinal = ++ordinal;
                if (i > 0 && i + 1 < static_cast<int> (y.size()))
                {
                    const double l = sign * static_cast<double> (y[static_cast<std::size_t> (i - 1)]);
                    const double m = sign * static_cast<double> (y[static_cast<std::size_t> (i)]);
                    const double r = sign * static_cast<double> (y[static_cast<std::size_t> (i + 1)]), den = l - 2.0 * m + r;
                    if (den < 0.0) f.time += std::clamp (.5 * (l - r) / den, -.5, .5);
                }
                f.width = shape.width; f.ratio = std::abs (static_cast<double> (y[static_cast<std::size_t> (i)])) / out.reference;
                f.prominence = shape.prominence / out.reference; f.afterMs = (f.time - onset) / 48.0;
                double norm = 0.0;
                for (std::size_t p = 0; p < f.patch.size(); ++p)
                { f.patch[p] = interpolate (y, f.time - 6.0 + .5 * p); norm += f.patch[p] * f.patch[p]; }
                norm = std::max (std::sqrt (norm), 1e-30);
                for (auto& v : f.patch) v /= norm;
                out.peaks.push_back (f);
            }
        }
        std::stable_sort (out.peaks.begin(), out.peaks.end(), [] (const Feature& a, const Feature& b) { return a.time < b.time; });
        if (out.peaks.empty()) out.error = "no_signed_peak_features";
    }
    catch (const std::exception& e) { out.error = e.what(); out.peaks.clear(); }
    return out;
}

Features detectFeatures (const std::vector<float>& y, const Cancel& cancel, bool allowShortPrefix, int noiseBaselineSamples)
{
    try
    {
        validate (y, cancel);
        if (y.size() < 1200) throw std::runtime_error ("insufficient_noise_baseline_and_response");
        double amp = 0.0;
        for (float v : y) amp = std::max (amp, std::abs (static_cast<double> (v)));
        if (amp <= std::numeric_limits<double>::min()) throw std::runtime_error ("silent_ear");
        const double noise = std::max (sigma (y,noiseBaselineSamples), amp * 1e-12);
        std::vector<double> env (y.size());
        double envMax = 0.0;
        for (std::size_t i = 0; i < y.size(); ++i)
        {
            const double l = y[i == 0 ? 0 : i - 1], m = y[i], r = y[std::min (i + 1, y.size() - 1)];
            env[i] = std::sqrt ((l * l + m * m + r * r) / 3.0); envMax = std::max (envMax, env[i]);
        }
        const double level = std::max (.003 * envMax, 8.0 * noise);
        int onset = -1;
        for (std::size_t i = 0; i + 3 < y.size(); ++i)
        {
            if ((i & 4095u) == 0) checkCancel (cancel);
            int four = 0, twelve = 0;
            for (std::size_t j = i; j < std::min (i + 12, y.size()); ++j)
                if (env[j] >= level) { ++twelve; if (j < i + 4) ++four; }
            if (four >= 3 && twelve >= 6) { onset = static_cast<int> (i); break; }
        }
        if (onset < 0) throw std::runtime_error ("no_sustained_response_above_noise");
        if (onset < 960 && !allowShortPrefix) throw std::runtime_error ("response_overlaps_first_20ms_noise_baseline");
        if (20.0 * std::log10 (amp / noise) < 20.0) throw std::runtime_error ("peak_to_baseline_noise_below_20db");
        return extractFeatures (y, onset, cancel,noiseBaselineSamples);
    }
    catch (const std::exception& e) { Features f; f.error = e.what(); return f; }
}

Decision decide (const Features& a, double offsetA, const Features& b, double offsetB, const Cancel& cancel)
{
    Decision d;
    try
    {
        checkCancel (cancel);
        const auto aa = transform (a, offsetA), bb = transform (b, offsetB);
        if (aa.empty() || bb.empty()) { d.reasons = { "empty_features" }; return d; }
        for (int minimum : { 3, 2 })
        {
            std::vector<std::vector<Candidate>> trials;
            for (double height : { .03, .05, .1, .2 })
                for (double tolerance : { 25.0, 40.0, 60.0 })
                {
                    auto cs = candidates (aa, bb, height, tolerance, minimum, cancel);
                    if (minimum == 3 && cs.size() > 8) cs.resize (8);
                    trials.push_back (std::move (cs));
                }
            const bool strict = minimum == 3;
            d.reasons.clear(); d.consensusVotes = 0; d.competingVotes = 0; d.selected.reset();
            const auto& base = trials[4];
            if (base.empty()) d.reasons.emplace_back (strict ? "no_corresponding_chain" : "no_candidate");
            else
            {
                d.selected = base.front(); const auto& chosen = *d.selected;
                for (const auto& t : trials)
                    if (! t.empty() && std::abs (t.front().lagUs - chosen.lagUs) <= 20.0) ++d.consensusVotes;
                d.reasons = gates (aa, offsetA, bb, offsetB, chosen, strict ? .2 : .1, strict ? 100.0 : 50.0, strict);
                if (d.consensusVotes < 9) d.reasons.emplace_back (strict ? "threshold_or_chain_unstable" : "short_chain_consensus_below_9");
                if (! strict && chosen.anchorCosine < .60) d.reasons.emplace_back ("short_chain_anchor_shape_below_0.60");
                for (const auto& t : trials)
                {
                    bool alternative = false;
                    for (const auto& c : t)
                    {
                        if (std::abs (c.lagUs - chosen.lagUs) <= 60.0 || c.earlinessUs > chosen.earlinessUs + 100.0
                            || c.eventCount < (strict ? chosen.eventCount - 1 : std::max (2, chosen.eventCount - 1))
                            || c.meanCosine < chosen.meanCosine - .05) continue;
                        if (! strict && (c.anchorCosine < .60 || ! gates (aa, offsetA, bb, offsetB, c, .1, 50.0, false).empty()
                            || ((c.left.time - chosen.left.time) * usPerSample > 20.833333333333332
                              && (c.right.time - chosen.right.time) * usPerSample > 20.833333333333332))) continue;
                        alternative = true; break;
                    }
                    if (alternative) ++d.competingVotes;
                }
                if (d.competingVotes >= 3) d.reasons.emplace_back (strict ? "competing_early_lobe" : "short_chain_competing_early_lobe");
            }
            if (d.reasons.empty()) { d.accepted = true; d.tier = strict ? "strict_v1" : "two_event_fallback"; return d; }
            if (strict) d.strictReasons = d.reasons;
        }
    }
    catch (const std::exception& e) { d.accepted = false; d.tier = "hold"; d.selected.reset(); d.reasons = { e.what() }; }
    return d;
}

EnergyResult optimiseEnergy (const std::vector<float>& a, double anchorA, const std::vector<float>& b, double anchorB, const Cancel& cancel)
{
    EnergyResult out;
    try
    {
        validate (a, cancel); validate (b, cancel);
        if (! std::isfinite (anchorA) || ! std::isfinite (anchorB) || anchorA < 0.0 || anchorB < 0.0
            || anchorA >= static_cast<double> (a.size()) || anchorB >= static_cast<double> (b.size()))
            throw std::runtime_error ("invalid_energy_anchor");
        std::array<std::vector<Complex>, 3> sa, sb;
        constexpr std::array<double, 3> tails { .4, .75, 1.5 };
        for (std::size_t i = 0; i < tails.size(); ++i) { sa[i] = spectrum (a, anchorA, tails[i], cancel); sb[i] = spectrum (b, anchorB, tails[i], cancel); }
        std::vector<double> grid;
        for (int i = 0; i <= 320; ++i) grid.push_back (-40.0 + .25 * i);
        auto score = curve (sa[1], sb[1], grid, cancel), negative = score;
        for (auto& v : negative) v = -v;
        const auto minima = maxima (negative);
        int left = 0, right = 320;
        for (int k : minima) { if (k < 160) left = std::max (left, k); if (k > 160) right = std::min (right, k); }
        const auto best = static_cast<int> (std::max_element (score.begin() + left, score.begin() + right + 1) - score.begin());
        out.shiftSamples = grid[static_cast<std::size_t> (best)] / usPerSample;
        out.basinUs = { grid[static_cast<std::size_t> (left)], grid[static_cast<std::size_t> (right)] };
        if (std::find (minima.begin(), minima.end(), 160) != minima.end()) out.reasons.emplace_back ("matched_peak_is_energy_minimum");
        if (best == left || best == right) out.reasons.emplace_back ("local_optimum_at_boundary");
        const std::vector<double> local (grid.begin() + left, grid.begin() + right + 1);
        for (std::size_t i = 0; i < tails.size(); ++i)
        {
            const auto v = curve (sa[i], sb[i], local, cancel);
            const auto k = static_cast<std::size_t> (std::max_element (v.begin(), v.end()) - v.begin());
            out.windowShiftsUs[i] = local[k];
            if (k == 0 || k + 1 == v.size()) out.reasons.emplace_back ("window_optimum_at_boundary");
        }
        const auto mm = std::minmax_element (out.windowShiftsUs.begin(), out.windowShiftsUs.end());
        out.windowRangeUs = *mm.second - *mm.first;
        if (out.windowRangeUs > 25.0) out.reasons.emplace_back ("window_sensitive");
        std::vector<double> wide;
        for (int i = 0; i <= 2000; ++i) wide.push_back (-250.0 + .25 * i);
        const auto wc = curve (sa[1], sb[1], wide, cancel);
        const double w = wide[static_cast<std::size_t> (std::max_element (wc.begin(), wc.end()) - wc.begin())];
        out.wideShiftSamples = w / usPerSample; out.wideRejected = w < out.basinUs[0] || w > out.basinUs[1];
        std::sort (out.reasons.begin(), out.reasons.end());
        out.reasons.erase (std::unique (out.reasons.begin(), out.reasons.end()), out.reasons.end());
        out.accepted = out.reasons.empty();
    }
    catch (const std::exception& e) { out.accepted = false; out.reasons = { e.what() }; }
    return out;
}
} // namespace xtc::spatial::correspondence
