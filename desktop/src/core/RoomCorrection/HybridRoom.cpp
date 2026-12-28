#include "AutoRoomCalibrator.h"
#include "../Math/PreparedWorkerFft.h"
#include <memory>
namespace xtc::room
{
namespace hybrid
{
inline SOS peak(double hz, double gain)
{
    double w = tau * hz / fs, A = pow(10., gain / 40), s = sin(w) / 2.4, a = 1 + s / A;
    return {(1 + s * A) / a, -2 * cos(w) / a, (1 - s * A) / a, -2 * cos(w) / a, (1 - s / A) / a};
}
struct Spectral
{
    double hz, direct, early, late, earSpread;
};

inline Eq fit(const Spectral *bands, int n)
{
    Eq eq{};
    double centers[] = {400, 800, 1600, 3200, 6400, 12000};
    for (int pass = 0; pass < 3; ++pass)
        for (int j = 0; j < 6; ++j)
        {
            double best = 1e30;
            for (int g = -12; g <= 8; ++g)
            {
                auto test = eq;
                test[j] = peak(centers[j], g * .5);
                double cost = .015 * g * g;
                for (int i = 0; i < n; ++i)
                {
                    auto p = bands[i];
                    C z = std::polar(1., -tau * p.hz / fs), h = 1.;
                    for (auto s : test)
                        h *= s.h(z);
                    double db = 20 * log10(abs(h));
                    auto sq = [](double x) { return x * x; };
                    cost += sq(p.direct + db) + .18 * sq(p.early + db) + .12 * sq(p.late + db) +
                            .02 * std::min(6., p.earSpread) * sq(std::max(db, 0.));
                }
                if (cost < best)
                {
                    best = cost;
                    eq = test;
                }
            }
        }
    // Conservative blend for one-point direct measurements.
    for (auto &s : eq)
    {
        s.b = 1 + .75 * (s.b - 1);
        s.c = s.e + .75 * (s.c - s.e);
        s.d = s.f + .75 * (s.d - s.f);
    }
    return eq;
}
constexpr int ears = 6, bins = 90;
struct Field
{
    C H[ears][4][bins], tail[ears][4], poleInv;
};
// Two delayed support taps per primary. Solve a real 2x2 ridge problem
// against the measured complex late-mode residues at the room pole.
inline Plan solve(const Field &m, bool active)
{
    Plan result;
    result.hz = 0;
    double best = 1e100;
    for (int hz = 60; hz <= 120; hz += 2)
        for (int delay = 0; delay <= 192; delay += 12)
            for (int phase : {1, -1})
                for (int k = 1; k <= 9; ++k)
                {
                    Plan p{hz, delay, k * .1, double(phase)};
                    auto hp = cross(hz, false), lp = cross(hz, true);
                    auto sq = [](C x) { return x * x; };
                    C z = m.poleInv, L = sq(lp.h(z)), H = sq(hp.h(z)), D = pow(z, delay), Q = pow(z, 192);
                    double score = 0.0;
                    if (active)
                        for (int i = 0; i < 2; ++i)
                        {
                            double a = 1e-9, b = 0, c = 1e-9, r = 0, s = 0;
                            for (auto &t : m.tail)
                            {
                                C y = t[i] * H + L * ((1 - p.split) * t[2] + p.sign * p.split * D * t[3]);
                                C u = L * D * t[3], v = u * Q;
                                auto dot = [](C x, C y) { return real(conj(x) * y); };
                                a += norm(u);
                                b += dot(u, v);
                                c += norm(v);
                                r -= dot(u, y);
                                s -= dot(v, y);
                            }
                            p.support[i][0] = (r * c - b * s) / (a * c - b * b);
                            p.support[i][1] = (s * a - b * r) / (a * c - b * b);
                            for (auto w : p.support[i])
                                score += 5 * w * w;
                        }
                    bool safe = true;
                    for (auto &row : p.support)
                        for (double w : row)
                            if (!(fabs(w) <= 1))
                                safe = false;
                    if (!safe)
                        continue;
                    for (int j = 0; j < bins; ++j)
                    {
                        z = std::polar(1., -tau * (20 + 2 * j) / fs);
                        L = sq(lp.h(z));
                        H = sq(hp.h(z));
                        D = pow(z, delay);
                        Q = pow(z, 192);
                        for (auto &t : m.H)
                            for (int i = 0; i < 2; ++i)
                            {
                                C y =
                                    t[i][j] * H +
                                    L * ((1 - p.split) * t[2][j] +
                                         D * t[3][j] * (p.sign * p.split + p.support[i][0] + Q * p.support[i][1]));
                                double db = 20 * log10(abs(y) + 1e-10);
                                score += db * db / (bins * ears * 2);
                            }
                    }
                    if (score < best)
                    {
                        best = score;
                        result = p;
                    }
                }
    return result;
}

constexpr int length = 48000, size = 65536, bands = 40;
using Spectrum = std::vector<std::complex<float>>;
using Levels = std::array<double, bands>;
struct Analysis
{
    detail::PreparedWorkerFft fft{16};
    Spectrum buffer = Spectrum(size);
    Spectrum spectrum(const float *x, int n)
    {
        std::fill(buffer.begin(), buffer.end(), std::complex<float>{});
        std::copy_n(x, n, buffer.begin());
        Spectrum y(size);
        fft.perform(buffer.data(), y.data(), false, n);
        return y;
    }
    static double edge(int j)
    {
        return ((1 + .00437 * 201) * std::pow((1 + .00437 * 15000) / (1 + .00437 * 201), j / 40.) - 1) / .00437;
    }
    static Levels erb(const Spectrum &y)
    {
        Levels result{};
        for (int i = 0; i < bands; i++)
        {
            int a = int(std::ceil(edge(i) * size / fs)), b = int(std::ceil(edge(i + 1) * size / fs));
            double power = 0;
            for (int j = a; j < b; j++)
                power += norm(y[j]);
            result[i] = 10 * std::log10(std::max(1e-24, power / (b - a)));
        }
        return result;
    }
    static double median(Levels a)
    {
        std::sort(a.begin(), a.end());
        return .5 * (a[19] + a[20]);
    }
};
// Shared decimated AR(2), then a separate complex residue for each path.
bool estimatePole(const float *const *x, int stride, C &pole)
{
    double aa = 0, ab = 0, bb = 0, ay = 0, by = 0;
    for (int i = 0; i < 24; i++)
        for (int t = 14400 + 2 * stride; t < 24000; t += stride)
        {
            double a = x[i][t - stride], b = x[i][t - 2 * stride], y = x[i][t];
            aa += a * a;
            ab += a * b;
            bb += b * b;
            ay += a * y;
            by += b * y;
        }
    double det = aa * bb - ab * ab;
    if (!(det > 1e-28))
        return false;
    double re = .5 * (ay * bb - by * ab) / det, power = (ay * ab - by * aa) / det;
    if (!(power > re * re && power < 1))
        return false;
    pole = pow(C(re, sqrt(power - re * re)), 1. / stride);
    return true;
}
bool identify(Field &m, const float *const *x)
{
    // The long stride improves low-frequency conditioning but aliases above
    // 166.7 Hz. Verify the branch at 500 Hz before using that estimate.
    C pole, slow;
    if (!estimatePole(x, 96, pole))
        return false;
    if (arg(pole) * fs / tau < 150 && estimatePole(x, 144, slow) &&
        std::abs(arg(pole) - arg(slow)) * fs / tau < 1.)
        pole = slow;
    double hz = arg(pole) * fs / tau;
    if (!(hz > 20 && hz < 200))
        return false;
    m.poleInv = 1. / pole;
    for (int i = 0; i < 24; i++)
    {
        double aa = 0, ab = 0, bb = 0, ay = 0, by = 0;
        for (int t = 14400; t < 24000; t += 24)
        {
            C z = pow(pole, t);
            double a = z.real(), b = -z.imag(), y = x[i][t];
            aa += a * a;
            ab += a * b;
            bb += b * b;
            ay += a * y;
            by += b * y;
        }
        double det = aa * bb - ab * ab;
        if (!(det > 1e-30))
            return false;
        m.tail[i / 4][i % 4] = C(ay * bb - by * ab, by * aa - ay * ab) / det;
    }
    return true;
}
} // namespace hybrid
AutoRoomCalibrator::Status AutoRoomCalibrator::solveHybrid(const float *const *x, int count, int samples,
                                                           bool active, HybridResult &out)
{
    using namespace hybrid;
    out = {};
    if (!x || count != 28 || samples != length)
        return Status::invalidInput;
    for (int i = 0; i < count; i++)
    {
        if (!x[i])
            return Status::invalidInput;
        int peak = 0;
        for (int t = 0; t < length; t++)
        {
            if (!(std::abs(x[i][t]) <= 8))
                return Status::invalidInput;
            if (std::abs(x[i][t]) > std::abs(x[i][peak]))
                peak = t;
        }
        if (std::abs(x[i][peak]) < 1e-5 || peak >= 700)
            return Status::ambiguousArrival;
    }
    Field field{};
    field.poleInv = 1;
    if (active && !identify(field, x))
        return Status::invalidLevel;
    // Exact 2 Hz grid avoids rounding the long-lived mode to an FFT bin.
    for (int j = 0; j < bins; j++)
    {
        const C z = std::polar(1., -tau * (20 + 2 * j) / fs);
        for (int k = 0; k < 24; k++)
        {
            C y = 0;
            for (int t = length; t-- > 0;)
                y = y * z + double(x[k][t]);
            field.H[k / 4][k % 4][j] = y;
        }
    }
    HybridResult r;
    r.modeHz = -arg(field.poleInv) * fs / tau;
    r.plan = hybrid::solve(field, active);
    Analysis a;
    Spectrum direct[2];
    for (int i = 0; i < 2; i++)
    {
        auto omni = x[24 + i];
        direct[i] = a.spectrum(omni, 700);
        auto d = a.erb(direct[i]), e = a.erb(a.spectrum(omni + 700, 1100)),
             l = a.erb(a.spectrum(omni + 1800, length - 1800));
        Levels ear[ears];
        for (int k = 0; k < ears; k++)
            ear[k] = a.erb(a.spectrum(x[4 * k + i], 700));
        Spectral spec[bands];
        for (int j = 0; j < bands; j++)
        {
            double f = sqrt(a.edge(j) * a.edge(j + 1)), oct = log2(f / 1600), mean = 0, var = 0;
            for (auto &v : ear)
                mean += v[j] / ears;
            for (auto &v : ear)
                var += (v[j] - mean) * (v[j] - mean) / ears;
            spec[j] = {f, d[j], e[j] - a.median(e) + .5 * oct, l[j] - a.median(l) + oct, sqrt(var)};
        }
        r.plan.eq[i] = fit(spec, bands);
    }
    auto engine = std::make_unique<AutoCalibrationProcessor>();
    if (!engine->setHybridConfig(r.plan))
        return Status::invalidLevel;
    constexpr int taps = HybridResult::taps;
    r.fir.resize(8 * taps);
    std::vector<float> in(2 * taps), output(4 * taps);
    for (int i = 0; i < 2; i++)
    {
        engine->resetHybrid();
        in[0] = float(i == 0);
        in[1] = float(i == 1);
        if (!engine->processHybrid(in.data(), output.data(), taps))
            return Status::invalidInput;
        Spectrum g[4];
        for (int k = 0; k < 4; k++)
        {
            auto path = r.fir.data() + (2 * k + i) * taps;
            for (int j = 0; j < taps; j++)
                path[j] = output[4 * j + k];
            g[k] = a.spectrum(path, taps);
            for (auto z : g[k])
                if (!(abs(z) <= 2.f))
                    return Status::invalidLevel;
        }
        auto before = a.erb(direct[i]);
        for (int j = 0; j < size; j++)
            direct[i][j] *= g[i][j];
        auto after = a.erb(direct[i]);
        for (int j = 0; j < bands; j++)
        {
            r.omniBefore += before[j] * before[j] / (2 * bands);
            r.omniAfter += after[j] * after[j] / (2 * bands);
        }
        // Qualify the realized float FIR, including the two support paths.
        for (int k = 0; k < ears; k++)
        {
            Spectrum sum(size);
            for (int ch = 0; ch < 4; ch++)
            {
                auto h = a.spectrum(x[4 * k + ch], length);
                for (int j = 0; j < size; j++)
                    sum[j] += h[j] * g[ch][j];
            }
            for (int j = 28; j * fs / size < 200; j++)
                if (!(abs(sum[j]) < 3.99f))
                    return Status::excessCancellation;
            a.fft.perform(sum.data(), a.buffer.data(), true);
            double total = 0, pre = 0, maximum = 0;
            for (auto z : a.buffer)
            {
                double energy = norm(z);
                if (energy > maximum)
                {
                    pre = total;
                    maximum = energy;
                }
                total += energy;
            }
            if (!(std::isfinite(total) && total > 0 && pre <= total * 1.e-4))
                return Status::excessCancellation;
            r.preDb = std::max(r.preDb, 10 * log10(std::max(1.e-30, pre / total)));
        }
    }
    r.omniBefore = sqrt(r.omniBefore);
    r.omniAfter = sqrt(r.omniAfter);
    if (!(r.omniAfter <= r.omniBefore + .25 && r.omniAfter < 6))
        return Status::invalidLevel;
    out = std::move(r);
    return Status::ok;
}
} // namespace xtc::room
