#include "../FiniteAudio.h"
#include "AutoRoomCalibrator.h"

#include <algorithm>
#include <cmath>
#include <complex>
#include <limits>
#include <numeric>
#include <vector>
#if defined (_M_X64) || defined (__SSE2__)
#include <emmintrin.h>
#if defined (_MSC_VER) && defined (_M_X64)
#include <immintrin.h>
#include <intrin.h>
#endif
#endif

namespace xtc::room
{
namespace
{
using Cal = AutoRoomCalibrator;
using Biquad = Cal::Biquad;
using Complex = std::complex<double>;
constexpr double tau = 6.28318530717958647693;
constexpr int firstHz = 30, bins = 191;
constexpr int low = 60 - firstHz, high = 120 - firstHz, width = high - low + 1;
using Spectrum = std::array<Complex, bins>;
using Curve = std::array<double, bins>;

double median (double* values, size_t n) noexcept
{
    std::sort (values, values + n);
    return 0.5 * (values[(n - 1) / 2] + values[n / 2]);
}

bool finiteSamples (const double* x, int n) noexcept
{
    return std::all_of (x, x + n, [] (double v) { return std::isfinite (v); });
}

double db (double magnitude)
{
    return 20 * std::log10 (std::max (magnitude, 1.e-14));
}

Complex response (const Biquad& s, Complex z)
{
    return (s.b0 + z * (s.b1 + z * s.b2)) / (1.0 + z * (s.a1 + z * s.a2));
}

Biquad butterworth (int hz, bool sub)
{
    const double k = std::tan (0.5 * tau * hz / Cal::sampleRate);
    const double a = std::sqrt (2.0) * k;
    const double norm = 1 / (1 + a + k*k);
    const double b = sub ? k*k * norm : norm;
    return { b, sub ? 2*b : -2*b, b, 1, 2 * (k*k - 1) * norm, (1 - a + k*k) * norm };
}

Biquad allPass (double ms)
{
    if (ms == 0) return {};
    const double samples = ms * Cal::sampleRate / 1000;
    const double k = (1 - samples) / (1 + samples);
    return { k, 1, 0, 1, k, 0 };
}

Biquad peak (double hz, double q, double gainDb)
{
    const double w = tau * hz / Cal::sampleRate;
    const double a = std::pow (10.0, gainDb / 40);
    const double s = std::sin (w) / (2*q);
    const double norm = 1 / (1 + s/a);
    const double c = -2 * std::cos (w) * norm;
    return { (1 + s*a) * norm, c, (1 - s*a) * norm, 1, c, (1 - s/a) * norm };
}

// Four bounded (frequency, Q, gain) triples. Fit the multi-seat median
// without trying to invert notches or imposing an absolute target level.
constexpr int variables = 12;
using Params = std::array<double, variables>;
using Bank = std::array<Biquad, 4>;
using Residual = std::array<double, 2*bins + 4 + 12 + 5 + 13>;
using Matrix = std::array<Params, variables>;

Bank bank (const Params& p)
{
    Bank result{};
    for (int i = 0; i < 4; ++i)
        result[i] = peak (p[3*i], p[3*i+1], p[3*i+2]);
    return result;
}

Complex equalize (const Bank& eq, Complex z)
{
    Complex y = 1;
    for (const auto& s : eq) y *= response (s, z);
    return y;
}

Residual residual (const Params& p, const Curve& curve, const Spectrum& z)
{
    Residual r{};
    const auto eq = bank (p);
    int pos = 2*bins;
    for (int s = 0; s < 4; ++s) r[pos++] = p[3*s+2];
    for (int i = 0; i < bins; ++i)
    {
        const Complex h = equalize (eq, z[i]);
        r[i] = curve[i] + db (std::abs (h));
        r[i+bins] = 2 * std::arg (h);
        // Protect the bands where aggressive flattening caused sweep steps.
        const int hz = firstHz + i;
        if (hz >= 45 && hz <= 49)   r[pos++] = 180 * std::abs (h - 1.0);
        if (hz >= 88 && hz <= 99)   r[pos++] = 350 * std::abs (h - 1.0);
        if (hz >= 181 && hz <= 193) r[pos++] = 65 * std::abs (h - 1.0);
    }
    const double mean = std::accumulate (r.begin() + low, r.begin() + high + 1, 0.0) / width;
    for (int i = 0; i < bins; ++i)
        r[i] = (r[i] - mean) * (i >= low && i <= high ? 2.0 : 0.7);
    return r;
}

template <size_t N>
double dot (const std::array<double, N>& a, const std::array<double, N>& b)
{
    return std::inner_product (a.begin(), a.end(), b.begin(), 0.0);
}

// Small positive-definite damped normal system. No general linear algebra
// dependency in the core. The lower triangle holds the Cholesky factor.
Params step (Matrix a, Params b, double damping)
{
    for (int i = 0; i < variables; ++i)
    {
        a[i][i] += damping;
        for (int j = 0; j <= i; ++j)
        {
            double v = a[i][j];
            for (int k = 0; k < j; ++k) v -= a[i][k] * a[j][k];
            a[i][j] = j == i ? std::sqrt (std::max (v, 1.e-18)) : v / a[j][j];
        }
        for (int k = 0; k < i; ++k) b[i] -= a[i][k] * b[k];
        b[i] /= a[i][i];
    }
    for (int i = variables - 1; i >= 0; --i)
    {
        for (int k = i + 1; k < variables; ++k) b[i] -= a[k][i] * b[k];
        b[i] /= a[i][i];
    }
    return b;
}

Bank fitEq (const Curve& curve, const Spectrum& z)
{
    constexpr double lower[] = { 35, 1, -5 }, upper[] = { 210, 7, 2 };
    Params p{ 55,5,-2, 75,5,1, 120,5,1, 145,5,-1 };
    auto r = residual (p, curve, z);
    double cost = dot (r, r);
    double radius = 0;
    int evaluations = 1;
    while (evaluations < 35)
    {
        // Scale each axis by distance to the bound in the descent direction.
        std::array<Residual, variables> jac{};
        Params scale{}, rhs{};
        Matrix normal{};
        for (int i = 0; i < variables; ++i)
        {
            // Central differences reduce cancellation at low frequencies, where
            // both numerator and denominator of a biquad are close to zero.
            Params plus = p, minus = p;
            const double h = std::cbrt (std::numeric_limits<double>::epsilon()) * std::max (1.0, std::abs (p[i]));
            plus[i] = std::min (upper[i%3], p[i]+h);
            minus[i] = std::max (lower[i%3], p[i]-h);
            jac[i] = residual (plus, curve, z);
            const auto other = residual (minus, curve, z);
            for (size_t k = 0; k < r.size(); ++k)
                jac[i][k] = (jac[i][k] - other[k]) / (plus[i]-minus[i]);
            const double g = dot (jac[i], r);
            const double distance = g > 0 ? p[i] - lower[i%3] : upper[i%3] - p[i];
            scale[i] = std::sqrt (std::max (distance, 1.e-12));
            rhs[i] = -g * scale[i];
            for (int j = 0; j <= i; ++j)
                normal[i][j] = normal[j][i] = dot (jac[i], jac[j]) * scale[i] * scale[j];
            normal[i][i] += std::abs (g);
        }
        if (radius == 0)
        {
            for (int i = 0; i < variables; ++i) radius += p[i]*p[i] / (scale[i]*scale[i]);
            radius = std::sqrt (radius);
        }
        while (evaluations < 35)
        {
            Params delta = step (normal, rhs, 0);
            if (dot (delta, delta) > radius*radius)
            {
                double lo = 0, hi = std::sqrt (dot (rhs, rhs)) / radius;
                for (int iter = 0; iter < 36; ++iter)
                {
                    const double mid = (lo + hi) * 0.5;
                    delta = step (normal, rhs, mid);
                    if (dot (delta, delta) > radius*radius) lo = mid;
                    else hi = mid;
                }
            }
            Params trial{};
            for (int i = 0; i < variables; ++i)
            {
                trial[i] = std::clamp (p[i] + scale[i]*delta[i], lower[i%3], upper[i%3]);
                delta[i] = (trial[i] - p[i]) / scale[i];
            }
            const auto candidate = residual (trial, curve, z);
            ++evaluations;
            const double next = dot (candidate, candidate);
            double predicted = 2 * dot (rhs, delta);
            for (int i = 0; i < variables; ++i) predicted -= delta[i] * dot (normal[i], delta);
            const double ratio = predicted > 0 ? (cost-next) / predicted : 0;
            const double length = std::sqrt (dot (delta, delta));
            if (ratio < 0.25) radius = 0.25 * length;
            else if (ratio > 0.75 && length > 0.95*radius) radius *= 2;
            if (length < 1.e-8) return bank (p);
            if (next < cost)
            {
                p = trial;
                r = candidate;
                if (cost-next < 1.e-8*cost && ratio > 0.25) return bank (p);
                cost = next;
                break;
            }
        }
    }
    return bank (p);
}

struct Moments
{
    double sum = 0, squares = 0;
    void add (double v) { sum += v; squares += v*v; }
    double deviation (int n) const
    {
        const double mean = sum / n;
        return std::sqrt (std::max (0.0, squares / n - mean*mean));
    }
};

struct Score
{
    double cost, dip;
};

double phaseDiff (Complex current, Complex previous)
{
    return std::arg (current * std::conj (previous));
}

Score score (const std::vector<Spectrum>& paths, int channels, const Spectrum& main,
             const Spectrum& sub)
{
    double dip = 0, worstGd = 0, mismatch = 0, totalStd = 0;
    int pairs = 0;
    for (size_t j = 0; j < paths.size(); j += channels)
    {
        for (int c = 0; c < channels - 1; ++c)
        {
            Moments level, group;
            Complex lastSum{}, lastRelative{};
            double lastAngle = 0, lastOffset = 0;
            for (int i = 0; i < bins; ++i)
            {
                const Complex m = paths[j+c][i] * main[i];
                const Complex s = paths[j+channels-1][i] * sub[i];
                const double magnitude = std::abs (m+s);
                level.add (db (magnitude));
                if (i < low-1 || i > high+1) continue;
                if (i >= low && i <= high)
                    dip = std::max (dip, db ((std::abs (m) + std::abs (s)) / std::max (magnitude, 1.e-15)));
                // Unwrap adjacent 1 Hz differences before central differencing.
                const Complex relative = m * std::conj (s);
                const double angle = phaseDiff (m+s, lastSum);
                const double offset = phaseDiff (relative, lastRelative);
                if (i > low)
                {
                    group.add (-(angle + lastAngle) * 500 / tau);
                    const double error = (offset + lastOffset) * 500 / tau;
                    mismatch += error*error;
                }
                lastAngle = angle;
                lastOffset = offset;
                lastRelative = relative;
                lastSum = m+s;
            }
            totalStd += level.deviation (bins);
            worstGd = std::max (worstGd, group.deviation (width));
            ++pairs;
        }
    }
    return { dip + 10 * std::max (0.0, dip-1) + 0.30 * worstGd
             + 0.10 * std::sqrt (mismatch / (width * double (pairs))) + 0.30 * totalStd / pairs, dip };
}

void search (const std::vector<Spectrum>& paths, const Spectrum& z, Cal::Result& out)
{
    double best = std::numeric_limits<double>::infinity();
    auto& cfg = out.profile;
    for (int hz = 60; hz <= 120; hz += 5)
    {
        const Biquad hp = butterworth (hz, false), lp = butterworth (hz, true);
        Spectrum highPass{}, sub{};
        for (int i = 0; i < bins; ++i)
        {
            const Complex h = response (hp, z[i]), l = response (lp, z[i]);
            highPass[i] = h*h;
            sub[i] = l*l;
        }
        for (int k = 0; k <= 20; ++k)
        {
            const double ms = 0.125 * k;
            const auto ap = allPass (ms);
            Spectrum main{};
            for (int i = 0; i < bins; ++i) main[i] = highPass[i] * response (ap, z[i]);
            const Score trial = score (paths, cfg.channels, main, sub);
            if (trial.cost < best)
            {
                best = trial.cost;
                out.crossoverHz = hz;
                out.allPassMs = ms;
                out.worstCancellationDb = trial.dip;
                for (int c = 0; c < cfg.channels; ++c)
                {
                    auto& sos = cfg.channel[c].filter;
                    const bool bass = c == cfg.channels - 1;
                    sos[0] = sos[1] = bass ? lp : hp;
                    sos[2] = bass ? Biquad{} : ap;
                }
            }
        }
    }
}
} // namespace

bool AutoRoomCalibrator::estimateArrival (const double* ir, int taps, const double* probe,
                                          int probeTaps, Arrival& out) noexcept
{
    out = {};
    if (!ir || !probe || taps < 1400 || probeTaps < 2 || probeTaps > 720
        || !finiteSamples (ir, taps) || !finiteSamples (probe, probeTaps)) return false;
    const double norm = std::sqrt (std::inner_product (probe, probe+probeTaps, probe, 0.0));
    if (!std::isfinite (norm) || norm < 1.e-10) return false;
    double noise[100];
    std::copy_n (ir, 100, noise);
    const double center = median (noise, 100);
    for (auto& v : noise) v = std::abs (v-center);
    const double sigma = 1.4826 * median (noise, 100);
    constexpr int lo = 115;
    const int hi = std::min (680, 1399 - probeTaps);
    double corr[681]{};
    double maximum = 0;
    for (int k = lo-1; k <= hi; ++k)
    {
        corr[k] = std::inner_product (probe, probe+probeTaps, ir+k, 0.0) / norm;
        if (!std::isfinite (corr[k])) return false;
        if (k >= lo && k < hi) maximum = std::max (maximum, std::abs (corr[k]));
    }
    const double threshold = std::max ({ 5.5*sigma, 0.18*maximum, 1.e-9 });
    for (int k = lo; k < hi; ++k)
    {
        const double l = std::abs (corr[k-1]), m = std::abs (corr[k]), r = std::abs (corr[k+1]);
        if (m < threshold || m <= l || m < r) continue;
        int end = k;
        while (end < hi && std::abs (corr[end+1]) == m) ++end;
        if (end == hi || std::abs (corr[end+1]) >= m) continue;
        const double delta = 0.5*(r-l) / std::max (2*m-l-r, 1.e-22);
        out = { end == k ? k + std::clamp (delta, -0.5, 0.5) : double ((k+end)/2),
                corr[(k+end)/2] > 0 ? 1 : -1 };
        return std::isfinite (out.samples);
    }
    return false;
}

AutoRoomCalibrator::Status AutoRoomCalibrator::solve (const Measurement& m, Result& result)
{
    result = {};
    const int n = m.channels;
    if (!m.impulses || !m.probes || m.rate != sampleRate || m.repeats < 1 || m.seats < 3
        || (n != 3 && n != 6 && n != 12) || m.taps < 2048 || m.taps > sampleRate
        || m.probeTaps < 2 || m.probeTaps > 720) return Status::invalidInput;
    const size_t count = size_t (m.seats) * n;
    if (count > std::numeric_limits<size_t>::max() / sizeof (double) / m.taps / m.repeats)
        return Status::invalidInput;
    const size_t stride = count * m.taps;
    Result out{};
    out.profile.channels = n;
    Spectrum z{};
    for (int i = 0; i < bins; ++i) z[i] = std::polar (1.0, -tau * (firstHz+i) / sampleRate);
    std::vector<Spectrum> paths (count);
    std::vector<double> ir (m.taps);
    double latest = 0;
    for (size_t j = 0; j < count; ++j)
    {
        const int c = int (j % n);
        std::fill (ir.begin(), ir.end(), 0.0);
        for (int r = 0; r < m.repeats; ++r)
        {
            const double* src = m.impulses + stride*r + j*m.taps;
            if (!finiteSamples (src, m.taps)) return Status::invalidInput;
            for (int k = 0; k < m.taps; ++k) ir[k] += src[k];
        }
        for (auto& x : ir) x /= m.repeats;
        Arrival a{};
        if (!estimateArrival (ir.data(), m.taps, m.probes + c*m.probeTaps, m.probeTaps, a))
            return Status::ambiguousArrival;
        if (j < size_t (n))
        {
            out.reference[c] = a;
            latest = std::max (latest, a.samples);
        }
        else if (out.reference[c].polarity != a.polarity) return Status::polarityMismatch;

        // Evaluate only the 191 needed bins of the zero-padded 48k DFT.
        for (int i = 0; i < bins; ++i)
        {
            Complex value = 0;
            for (int k = m.taps - 1; k >= 0; --k) value = value*z[i] + ir[k];
            if (!std::isfinite (std::abs (value))) return Status::invalidLevel;
            paths[j][i] = value;
        }
    }
    std::vector<double> levels (size_t (m.seats)*width);
    for (int c = 0; c < n; ++c)
    {
        auto& row = out.profile.channel[c];
        row.delay = latest - out.reference[c].samples;
        const int whole = int (row.delay);
        const double fraction = row.delay - whole;
        for (int i = 0; i < bins; ++i)
        {
            const Complex shift = std::polar (1.0, -tau * (firstHz+i) * whole / sampleRate)
                                * (1.0 + fraction * (z[i]-1.0)) * double (out.reference[c].polarity);
            for (size_t j = c; j < count; j += n)
            {
                paths[j][i] *= shift;
                if (i >= low && i <= high) levels[(j/n)*width + (i-low)] = std::abs (paths[j][i]);
            }
        }
        const double level = median (levels.data(), levels.size());
        if (!(level >= 0.1 && level <= 10)) return Status::invalidLevel;
        row.gain = out.reference[c].polarity / level;
        Curve curve{};
        for (int i = 0; i < bins; ++i)
        {
            for (size_t j = c; j < count; j += n) levels[j/n] = db (std::abs (paths[j][i]) / level);
            curve[i] = median (levels.data(), m.seats);
        }
        const Bank eq = fitEq (curve, z);
        std::copy (eq.begin(), eq.end(), row.filter.begin()+3);
        for (int i = 0; i < bins; ++i)
        {
            const Complex filter = equalize (eq, z[i]) / level;
            for (size_t j = c; j < count; j += n) paths[j][i] *= filter;
        }
    }
    search (paths, z, out);
    if (!out.crossoverHz || out.worstCancellationDb > 1) return Status::excessCancellation;
    result = out;
    return Status::ok;
}

bool AutoCalibrationProcessor::prepare (double rate, int channels, bool redirectBass) noexcept
{
    if (rate != Cal::sampleRate || channels < 2 || channels > Cal::maxChannels) return false;
    count = channels;
    redirect = redirectBass;
    configured = false;
    reset();
    return true;
}

bool AutoCalibrationProcessor::setConfig (const Profile& config) noexcept
{
    if (!count || config.channels != count) return false;
    for (int i = 0; i < count; ++i)
    {
        const auto& p = config.channel[i];
        if (!(p.delay >= 0 && p.delay < ringSize-1 && std::abs (p.gain) <= 32)) return false;
        for (const auto& s : p.filter)
        {
            // Strict second-order Schur stability, also rejects nonfinite values.
            if (!(s.a0 == 1 && std::abs (s.a2) < 1 && std::abs (s.a1) < 1+s.a2
                  && std::abs (s.b0) <= 4 && std::abs (s.b1) <= 4 && std::abs (s.b2) <= 4))
                return false;
        }
    }
    for (int i = 0; i < count; ++i)
    {
        const auto& p = config.channel[i];
        delay[i] = int (p.delay);
        fraction[i] = p.delay - delay[i];
        gain[i] = p.gain;
        for (int k = 0; k < Cal::sections; ++k)
        {
            auto& s = stages[k];
            const auto& b = p.filter[k];
            s.b0[i] = b.b0;
            s.b1[i] = b.b1;
            s.b2[i] = b.b2;
            s.a1[i] = b.a1;
            s.a2[i] = b.a2;
        }
    }
    configured = true;
    reset();
    return true;
}

void AutoCalibrationProcessor::reset () noexcept
{
    head = 0;
    for (auto& s : stages)
    {
        std::fill_n (s.z1, capacity, 0.0);
        std::fill_n (s.z2, capacity, 0.0);
    }
    for (auto& channel : history) for (auto& x : channel) x = 0;
}

#if defined (_MSC_VER) && defined (_M_X64)
namespace
{
const bool hasAvx = [] {
    int cpu[4];
    __cpuid (cpu, 1);
    constexpr int mask = (1 << 27) | (1 << 28);
    return (cpu[2] & mask) == mask && (_xgetbv (0) & 6) == 6;
}();

// Three independent vectors keep the twelve speaker values live across
// sections. Keep multiply/subtract separate to match the SSE2 recurrence.
template<class Stages>
__declspec(noinline) void filterTwelve (Stages& stages, double* values) noexcept
{
    auto x = _mm256_loadu_pd (values);
    auto y = _mm256_loadu_pd (values + 4);
    auto z = _mm256_loadu_pd (values + 8);
    for (auto& s : stages)
    {
        const auto section = [&s] (__m256d v, int i) noexcept {
            const auto out = _mm256_add_pd (_mm256_mul_pd (_mm256_loadu_pd (s.b0+i), v),
                                            _mm256_loadu_pd (s.z1+i));
            const auto t = _mm256_sub_pd (_mm256_mul_pd (_mm256_loadu_pd (s.b1+i), v),
                                          _mm256_mul_pd (_mm256_loadu_pd (s.a1+i), out));
            _mm256_storeu_pd (s.z1+i, _mm256_add_pd (t, _mm256_loadu_pd (s.z2+i)));
            _mm256_storeu_pd (s.z2+i, _mm256_sub_pd (_mm256_mul_pd (_mm256_loadu_pd (s.b2+i), v),
                                                      _mm256_mul_pd (_mm256_loadu_pd (s.a2+i), out)));
            return out;
        };
        x = section (x, 0);
        y = section (y, 4);
        z = section (z, 8);
    }
    _mm256_storeu_pd (values, x);
    _mm256_storeu_pd (values + 4, y);
    _mm256_storeu_pd (values + 8, z);
}
}
#endif

bool AutoCalibrationProcessor::process (const float* input, float* output, int frames) noexcept
{
    if (!configured || !input || !output || frames < 0) return false;
    alignas (16) double values[capacity]{};
    for (int frame = 0; frame < frames; ++frame)
    {
        for (int i = 0; i < count; ++i) values[i] = finiteSample(input[i]);
        if (redirect) values[count-1] = std::accumulate (values, values+count, 0.0);
#if defined (_MSC_VER) && defined (_M_X64)
        if (count == 12 && hasAvx)
            filterTwelve (stages, values);
        else
#endif
        // Parallelize across independent speakers, preserving sample order.
        for (auto& s : stages)
        {
#if defined (_M_X64) || defined (__SSE2__)
            for (int i = 0; i < count; i += 2)
            {
                const auto v = _mm_load_pd (values+i);
                const auto y = _mm_add_pd (_mm_mul_pd (_mm_load_pd (s.b0+i), v), _mm_load_pd (s.z1+i));
                const auto t = _mm_sub_pd (_mm_mul_pd (_mm_load_pd (s.b1+i), v),
                                           _mm_mul_pd (_mm_load_pd (s.a1+i), y));
                _mm_store_pd (s.z1+i, _mm_add_pd (t, _mm_load_pd (s.z2+i)));
                _mm_store_pd (s.z2+i, _mm_sub_pd (_mm_mul_pd (_mm_load_pd (s.b2+i), v),
                                                   _mm_mul_pd (_mm_load_pd (s.a2+i), y)));
                _mm_store_pd (values+i, y);
            }
#else
            for (int i = 0; i < count; ++i)
            {
                const double v = values[i], y = s.b0[i]*v + s.z1[i];
                s.z1[i] = s.b1[i]*v - s.a1[i]*y + s.z2[i];
                s.z2[i] = s.b2[i]*v - s.a2[i]*y;
                values[i] = y;
            }
#endif
        }
        for (int i = 0; i < count; ++i)
        {
            auto& h = history[i];
            h[head] = values[i];
            const int read = (head + ringSize - delay[i]) & (ringSize-1);
            const double f = fraction[i];
            output[i] = float (gain[i] * ((1-f)*h[read] + f*h[(read+ringSize-1) & (ringSize-1)]));
        }
        head = (head+1) & (ringSize-1);
        input += count;
        output += count;
    }
    return true;
}
} // namespace xtc::room
