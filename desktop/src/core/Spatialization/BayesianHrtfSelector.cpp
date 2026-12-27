#include "BayesianHrtfSelector.h"

#include <algorithm>
#include <cmath>
#include <complex>
#include <limits>

namespace xtc::spatial
{
namespace
{
using Selector = BayesianHrtfSelector;

double binaryEntropy(double a) noexcept
{
    return -a * std::log2(a) - (1 - a) * std::log2(1 - a);
}

// Fixed double-precision transform for setup. The worker FFT uses float
// and dynamically allocated plans. Keep this path independent of both.
using Transform = std::array<std::complex<double>, Selector::taps>;
void fft(Transform& x, bool inverse) noexcept
{
    constexpr int n = Selector::taps;
    for (int i = 1, j = 0; i < n; ++i)
    {
        int bit = n / 2;
        for (; j & bit; bit >>= 1)
            j ^= bit;
        j ^= bit;
        if (i < j)
            std::swap(x[i], x[j]);
    }
    for (int width = 2; width <= n; width *= 2)
    {
        const auto step = std::polar(1.0, (inverse ? 1 : -1) * 6.283185307179586 / width);
        std::complex<double> w = 1;
        for (int j = 0; j < width / 2; ++j, w *= step)
            for (int i = j; i < n; i += width)
            {
                const auto a = x[i], b = w * x[i + width / 2];
                x[i] = a + b;
                x[i + width / 2] = a - b;
            }
    }
    if (inverse)
        for (auto& v : x)
            v /= n;
}

double gaussian(double x) noexcept { return std::exp(-0.5 * x * x); }

// Research BandDepth prior: find the first prominent dip at 4-12 kHz
// after 170 Hz smoothing. Only 4-10 dB deep dips need compensation.
void adjustNotch(Selector::Spectrum& db) noexcept
{
    constexpr double hz = 48000.0 / Selector::taps;
    constexpr int radius = 7;  // round(4 * 170 / hz)
    constexpr int window = 21; // round(2000 / hz) on either side
    std::array<double, radius + 1> kernel {};
    double sum = 0;
    for (int k = 0; k <= radius; ++k)
    {
        kernel[k] = gaussian(k * hz / 170);
        sum += (k ? 2 : 1) * kernel[k];
    }
    Selector::Spectrum smooth {};
    constexpr int last = Selector::taps / 2;
    for (int i = radius; i <= last - radius; ++i)
    {
        double v = db[i];
        for (int k = 1; k <= radius; ++k)
            v += kernel[k] * (db[i - k] + db[i + k]);
        smooth[i] = v / sum;
    }

    for (int i = 1 + radius; i * hz <= 12000; ++i)
    {
        if (smooth[i - 1] <= smooth[i])
            continue;
        int end = i;
        while (end < last - radius && smooth[end + 1] == smooth[i])
            ++end;
        const int centre = (i + end) / 2;
        if (centre * hz < 4000 || centre * hz > 12000 || smooth[end + 1] <= smooth[i])
            continue;
        const auto shoulder = [&](int direction)
        {
            double high = smooth[centre];
            for (int d = 1; d <= window; ++d)
            {
                const double value = smooth[centre + direction * d];
                if (value < smooth[centre])
                    break;
                high = std::max(high, value);
            }
            return high;
        };
        const double depth = std::min(shoulder(-1), shoulder(1)) - smooth[centre];
        if (depth < 4)
            continue;
        if (depth < 10)
            for (int k = 0; k <= last; ++k)
                db[k] -= (10 - depth) * (depth - 4) / 6 * gaussian((k - centre) * hz / 350);
        break;
    }
}
}

bool BayesianHrtfSelector::Catalog::prepare(const Features* features, int profiles,
                                            const Pair* pairs, int questions,
                                            const double* likelihood, double* entropyStorage,
                                            std::size_t tableSize) noexcept
{
    *this = {};
    if (!features || !pairs || !likelihood || !entropyStorage || likelihood == entropyStorage
        || profiles < 2 || questions < 1
        || tableSize > (std::numeric_limits<std::size_t>::max)() / sizeof(double)
        || tableSize / profiles != static_cast<std::size_t>(questions) || tableSize % profiles)
        return false;

    for (int i = 0; i < profiles; ++i)
        for (double v : features[i])
            if (!std::isfinite(v) || std::abs(v) > 100)
                return false;
    for (int q = 0; q < questions; ++q)
    {
        const auto& pair = pairs[q];
        if (pair[0] < 0 || pair[0] >= profiles || pair[1] < 0 || pair[1] >= profiles
            || pair[0] == pair[1])
            return false;
    }
    for (std::size_t i = 0; i < tableSize; ++i)
    {
        const double a = likelihood[i];
        if (!(a >= 0.19 && a <= 0.81))
            return false;
        entropyStorage[i] = binaryEntropy(a);
    }
    n = profiles;
    m = questions;
    z = features;
    ab = pairs;
    probability = likelihood;
    entropy = entropyStorage;
    return true;
}

bool BayesianHrtfSelector::prepare(const Catalog& catalog, double* posterior,
                                    std::size_t capacity) noexcept
{
    const bool valid = catalog.n > 0 && posterior && capacity >= static_cast<std::size_t>(catalog.n);
    data = valid ? catalog : Catalog {};
    p = valid ? posterior : nullptr;
    reset();
    return valid;
}

void BayesianHrtfSelector::reset() noexcept
{
    pending = -1;
    count = skipped = 0;
    if (p)
        std::fill_n(p, data.n, 1.0 / data.n);
}

void BayesianHrtfSelector::setConfig(bool risk) noexcept
{
    includeRisk = risk;
    reset();
}

int BayesianHrtfSelector::ask() noexcept
{
    if (pending >= 0 || count >= maxQuestions || count >= data.m)
        return pending;

    Features mean {};
    for (int i = 0; i < data.n; ++i)
        for (int k = 0; k < dimensions; ++k)
            mean[k] += p[i] * data.z[i][k];

    double best = -1;
    for (int q = 0; q < data.m; ++q)
    {
        if (std::find(used.begin(), used.begin() + count, q) != used.begin() + count)
            continue;
        const auto offset = static_cast<std::size_t>(q) * data.n;
        const double* likelihood = data.probability + offset;
        const double* entropy = data.entropy + offset;
        double a = 0, h = 0;
        Features covariance {};
        for (int i = 0; i < data.n; ++i)
        {
            const double joint = p[i] * likelihood[i];
            a += joint;
            h += p[i] * entropy[i];
            for (int k = 0; k < dimensions; ++k)
                covariance[k] += joint * (data.z[i][k] - mean[k]);
        }
        double risk = 0;
        for (double v : covariance)
            risk += v * v;
        const double score = binaryEntropy(a) - h + (includeRisk ? 6 : 0) * risk / (a * (1 - a));
        if (score > best)
        {
            best = score;
            pending = q;
        }
    }
    return pending;
}

bool BayesianHrtfSelector::skip() noexcept
{
    if (pending < 0) return false;
    used[count++] = pending;
    ++skipped;
    pending = -1;
    return true;
}

bool BayesianHrtfSelector::answer(bool preferA) noexcept
{
    if (pending < 0)
        return false;
    const double* likelihood = data.probability + static_cast<std::size_t>(pending) * data.n;
    double sum = 0;
    for (int i = 0; i < data.n; ++i)
    {
        p[i] *= preferA ? likelihood[i] : 1 - likelihood[i];
        sum += p[i];
    }
    for (int i = 0; i < data.n; ++i)
        p[i] /= sum;
    used[count++] = pending;
    pending = -1;
    return true;
}

BayesianHrtfSelector::Recommendation BayesianHrtfSelector::result(int k) const noexcept
{
    Recommendation r;
    const int limit = std::clamp(k, 0, std::min(maxBlendProfiles, data.n));
    if (!limit)
        return r;

    // Stable insertion preserves catalog order for equal posterior mass.
    for (int i = 0; i < data.n; ++i)
    {
        int pos = r.count;
        while (pos > 0 && p[i] > r.weights[pos - 1])
        {
            if (pos < limit)
            {
                r.ids[pos] = r.ids[pos - 1];
                r.weights[pos] = r.weights[pos - 1];
            }
            --pos;
        }
        if (pos < limit)
        {
            r.ids[pos] = i;
            r.weights[pos] = p[i];
            if (r.count < limit)
                ++r.count;
        }
    }
    double sum = 0;
    for (int i = 0; i < r.count; ++i)
        sum += r.weights[i];
    for (int i = 0; i < r.count; ++i)
        r.weights[i] /= sum;
    return r;
}

bool BayesianHrtfSelector::blendMinimumPhase(const Recommendation& r, const Spectrum* spectra,
                                              int profiles, Impulse& output, bool correctNotch) noexcept
{
    if (!spectra || r.count < 1 || r.count > maxBlendProfiles || r.count > profiles)
        return false;
    Spectrum db {};
    double sum = 0;
    for (int j = 0; j < r.count; ++j)
    {
        const int id = r.ids[j];
        const double w = r.weights[j];
        if (id < 0 || id >= profiles || !(w >= 0 && w <= 1))
            return false;
        sum += w;
        for (std::size_t k = 0; k < db.size(); ++k)
        {
            const double v = spectra[id][k];
            if (!std::isfinite(v) || std::abs(v) > 300)
                return false;
            db[k] += w * v;
        }
    }
    if (std::abs(sum - 1) > 1e-12)
        return false;
    if (correctNotch)
        adjustNotch(db);

    // Real cepstrum of the even log magnitude, followed by causal liftering.
    Transform x;
    for (int i = 0; i < taps; ++i)
        x[i] = db[std::min(i, taps - i)] * (std::log(10.0) / 20);
    fft(x, true);
    for (int i = 1; i < taps / 2; ++i)
    {
        x[i] = 2 * x[i].real();
        x[taps - i] = 0;
    }
    fft(x, false);
    for (auto& v : x)
        v = std::exp(v);
    fft(x, true);
    for (int i = 0; i < taps; ++i)
        output[i] = x[i].real();
    return true;
}
}
