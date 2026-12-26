#include "Measurements/RoomCorrectionSystemDesign.h"
#include "Measurements/RoomCorrectionPrediction.h"
#include "Routing/CorrectionEq.h"
#include "Spatialization/FftPlanCache.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <span>

namespace xtc::measurements
{
namespace
{
constexpr double twoPi = juce::MathConstants<double>::twoPi;
double db (double x) { return 20.0 * std::log10 (std::max (1.0e-12, x)); }
std::complex<double> sample (const RoomCorrectionSystemResponse& r, double f)
{
    const auto it = std::lower_bound (r.frequenciesHz.begin(), r.frequenciesHz.end(), f);
    if (it == r.frequenciesHz.begin()) return r.correctedComplex.front();
    if (it == r.frequenciesHz.end()) return r.correctedComplex.back();
    const auto i = (size_t) (it - r.frequenciesHz.begin());
    const auto t = (f - r.frequenciesHz[i - 1]) / (r.frequenciesHz[i] - r.frequenciesHz[i - 1]);
    return r.correctedComplex[i - 1] * (1.0 - t) + r.correctedComplex[i] * t;
}
struct Score { double value = 0.0, rms = 0.0, cancel = 0.0, robust = 0.0, delay = 0.0; bool inverted = false; };
}
juce::String roomCorrectionSweepReview (const std::vector<const MeasurementPath*>& paths, bool* mismatch)
{
    bool different = false, unknown = false;
    const MeasurementPath* known = nullptr;
    for (const auto* p : paths)
    {
        const auto& first = *paths.front();
        different |= p->sampleRate != first.sampleRate || p->physicalMicChannel != first.physicalMicChannel
            || ! responseCalibrationMatches (first.responseCalibrationIdentity, p->responseCalibrationIdentity);
        if (! p->sweepRangeHz) { unknown = true; continue; }
        if (known == nullptr) known = p;
        different |= ! BrirMeasurementProcessor::haveComparableSweepLevels (*known, *p);
    }
    // Captures without a range come from versions that scaled the sweep by another reference level.
    const bool mixedLevels = known != nullptr && unknown;
    if (mismatch) *mismatch = different || mixedLevels;
    if (mixedLevels)
        return juce::String::fromUTF8 ("이전 버전에서 측정한 출력은 레벨 기준이 달라 새 측정과 비교할 수 없습니다. 모든 출력을 같은 스윕 대역·마이크·게인·보정으로 다시 측정하세요.");
    if (different)
        return juce::String::fromUTF8 ("스윕 대역이나 입력 조건이 서로 다릅니다. 같은 대역·마이크·게인·보정으로 다시 측정하세요.");
    if (unknown)
        return juce::String::fromUTF8 ("스윕 대역 기록이 없는 측정이 있습니다. 모두 같은 대역·마이크·게인으로 측정했는지 확인하세요.");
    return {};
}

RoomCorrectionSystemResponse makeRoomCorrectionSystemResponse (
    const MeasurementPath& path, const CorrectionDesignResult& design,
    OutputSourceSelect source, double delay, double gainDb, bool modelMixDelay)
{
    RoomCorrectionSystemResponse r;
    r.outputIndex = path.routingOutputIndex;
    r.source = source;
    r.isSubwoofer = path.outputRole == OutputRole::lfe;
    if (! design.valid || path.sampleRate <= 0.0
        || ! isUsableAcousticTiming (path.acousticTiming)
        || ! hasConsistentRelativeDelay (path.acousticTiming, path.sampleRate)
        || (path.acousticTiming.status == AcousticTimingStatus::valid && path.validatedDirectPeakSample < 0)
        || (path.acousticTiming.status == AcousticTimingStatus::referenceAligned && path.outputRole != OutputRole::lfe)
        || ! std::isfinite (path.acousticTiming.relativeDelayMs) || ! std::isfinite (delay) || ! std::isfinite (gainDb)
        || design.frequenciesHz.size() != design.measuredComplex.size()
        || design.frequenciesHz.size() != design.filterComplex.size()) return r;
    r.frequenciesHz = design.frequenciesHz;
    r.correctedComplex.reserve (r.frequenciesHz.size());
    // Acoustic registration is a time origin. Only the Mix delay uses linear interpolation.
    const auto samples = (float) std::clamp (delay * path.sampleRate / 1000.0, 0.0, 47999.0);
    const auto whole = std::floor (samples);
    const double fraction = modelMixDelay ? samples - whole : 0.0;
    const double ms = modelMixDelay ? 1000.0 * whole / path.sampleRate : delay;
    const auto seconds = path.acousticTiming.status == AcousticTimingStatus::referenceAligned
        ? ms * 0.001 - path.acousticTiming.referenceOriginSample / path.sampleRate
        : ms * 0.001 + (path.acousticTiming.relativeDelaySamples - path.validatedDirectPeakSample) / path.sampleRate;
    for (size_t i = 0; i < r.frequenciesHz.size(); ++i)
    {
        r.correctedComplex.push_back (design.measuredComplex[i] * design.filterComplex[i] * std::pow (10.0, gainDb / 20.0)
            * std::polar (1.0, -twoPi * r.frequenciesHz[i] * seconds));
        if (fraction > 0)
            r.correctedComplex.back() *= (1.0 - fraction) + std::polar (fraction, -twoPi * r.frequenciesHz[i] / path.sampleRate);
    }
    return r;
}

namespace
{
struct ResponsePoint { double hz, fir; };
struct PowerRatio { double numerator, denominator; };
double square (double a) { return a * a; }
double powerDb (double power) { return db (std::sqrt (power)); }

// Multiplication by exp(j*w) preserves magnitude. Use x = 1 - cos(w)
// so that the real part retains precision at low frequencies.
double frequencyVariable (double w)
{
    const auto s = std::sin (.5 * w);
    return 2. * s * s;
}

// |b0 + b1/z + b2/z^2|^2 as a quadratic in x.
struct SectionPower
{
    double sum, edge, skew, bend;

    SectionPower (double b0, double b1, double b2)
        : sum (b0 + b1 + b2), edge (b0 + b2), skew ((b0 - b2) * (b0 - b2)), bend (4. * b0 * b2) {}

    double operator() (double x) const
    {
        const auto re = sum - edge * x;
        return re * re + skew * x * (2. - x);
    }
};
struct EqSection { SectionPower numerator, denominator; };
using EqSections = std::vector<EqSection>;

EqSection eqSection (const juce::dsp::IIR::Coefficients<float>& coefficients)
{
    const auto* k = coefficients.getRawCoefficients();
    return { { k[0], k[1], k[2] }, { 1., k[3], k[4] } };
}

double peakPowerBound (ResponsePoint left, ResponsePoint right, double radiansPerHz,
                       double secondMoment, const EqSections& sections, std::vector<PowerRatio>& product)
{
    const auto x = frequencyVariable (radiansPerHz * left.hz);
    const auto y = frequencyVariable (radiansPerHz * right.hz);
    const auto width = radiansPerHz * (right.hz - left.hz);
    // Linear interpolation of the delay-centred complex FIR has error <=
    // max |H''| * width^2 / 8. The same interpolation error for cos(w)
    // bounds the change of interpolation coordinate from w to x.
    const auto error = width * width / 8.;
    const auto margin = secondMoment * error
                      + std::abs (right.fir - left.fir) * (y > x ? std::min (1., error / (y - x)) : 1.);
    // For t >= 0, (x + t*y)/(1+t) covers this entire interval. Convexity
    // bounds FIR power by the chord through the padded magnitudes squared.
    product[0] = { square (left.fir + margin), 1. };
    product[1] = { square (right.fir + margin), 1. };
    size_t degree = 1;
    for (const auto& section : sections)
    {
        const auto polynomial = [=] (const SectionPower& power)
        {
            // Clear (1+t)^2 from the quadratic in x.
            const auto a = power (x);
            const auto c = power (y);
            return std::array { a, a + c - power.bend * square (x - y), c };
        };
        const auto n = polynomial (section.numerator);
        const auto d = polynomial (section.denominator);
        if (d[1] <= 0.) return std::numeric_limits<double>::infinity(); // Subdivide near a pole.
        // Multiply the polynomials before taking a maximum so that opposing
        // slopes and exact cancellation are preserved. Normalise each factor
        // to avoid underflow in cascaded low-frequency sections.
        const auto scale = 1. / std::max (d[0], d[2]);
        product[degree + 1] = product[degree + 2] = {};
        for (size_t i = degree + 1; i-- > 0;)
        {
            const auto a = product[i];
            product[i] = {};
            for (size_t j = 0; j < 3; ++j)
            {
                product[i + j].numerator += a.numerator * (scale * n[j]);
                product[i + j].denominator += a.denominator * (scale * d[j]);
            }
        }
        degree += 2;
    }
    // The quotient is a weighted average of coefficient ratios, with
    // nonnegative weights d_i * t^i. This also covers multiple local peaks.
    double bound = 0.;
    for (const auto& p : product)
    {
        if (! (p.denominator > 0.) || ! std::isfinite (p.numerator)) return std::numeric_limits<double>::infinity();
        bound = std::max (bound, p.numerator / p.denominator);
    }
    return bound;
}

struct FirSpectrum
{
    std::span<const float> taps;
    double radiansPerHz, binHz;
    std::vector<double> power; // Squared magnitude at bins 0..size/2, from a float FFT.
    double sum = 0., secondMoment = 0., fftError = 0.;

    FirSpectrum (std::span<const float> support, double sampleRate)
        : taps (support), radiansPerHz (twoPi / sampleRate)
    {
        // Use an oversampled FFT to seed the search.
        int order = 1;
        while ((size_t (1) << order) < 16 * taps.size()) ++order;
        binHz = sampleRate / (double) (size_t (1) << order);
        double moment = 0.;
        for (size_t i = 0; i < taps.size(); ++i)
        {
            const auto a = std::abs ((double) taps[i]);
            sum += a;
            moment += a * (double) i;
        }
        const auto centre = moment / sum;
        for (size_t i = 0; i < taps.size(); ++i)
            secondMoment += std::abs ((double) taps[i]) * square ((double) i - centre);
        // Allow for single-precision FFT roundoff in the screening pass.
        fftError = taps.size() == 1 ? 0. : order * (double) std::numeric_limits<float>::epsilon() * sum;
        transform (order);
    }

    // Horner's rule on interleaved subsequences, so that no tap waits for the
    // previous one: H = sum_l z^l P_l(z^lanes).
    double magnitude (double hz) const
    {
        constexpr size_t lanes = 16;
        const auto w = -radiansPerHz * hz;
        const auto z = std::polar (1., w);
        std::complex<double> h {};
        const auto whole = taps.size() / lanes * lanes;
        if (whole < 2 * lanes)
        {
            for (auto it = taps.rbegin(); it != taps.rend(); ++it)
                h = h * z + (double) *it;
            return std::abs (h);
        }
        double re[lanes] {}, im[lanes] {};
        for (auto i = whole; i < taps.size(); ++i) re[i - whole] = taps[i];
        const double c = std::cos (w * lanes), s = std::sin (w * lanes);
        for (auto begin = whole; begin > 0;)
        {
            begin -= lanes;
            const auto* block = taps.data() + begin;
            for (size_t i = 0; i < lanes; ++i)
            {
                const auto real = re[i] * c - im[i] * s + (double) block[i];
                im[i] = re[i] * s + im[i] * c;
                re[i] = real;
            }
        }
        for (size_t i = lanes; i-- > 0;)
            h = h * z + std::complex<double> (re[i], im[i]);
        return std::abs (h);
    }

private:
    // At least 15/16 of the padded input is zero. Bins r, r+parts, r+2*parts...
    // are a short transform of taps[n]*exp(-2*pi*j*r*n/size), folded to its
    // length. Those plans are small enough to be reused, while building one
    // for the padded length costs far more than the entire search.
    void transform (int order)
    {
        const auto shortOrder = std::min (order, std::clamp (order - 4, 3, xtc::spatial::FftPlanCache::maximumRetainedOrder));
        const auto size = size_t (1) << order, count = size_t (1) << shortOrder, parts = size / count;
        power.resize (size / 2 + 1);
        std::vector<double> c (taps.size()), s (taps.size()), re (taps.begin(), taps.end()), im (taps.size());
        for (size_t n = 0; n < taps.size(); ++n)
        {
            const auto w = std::polar (1., -twoPi * (double) n / (double) size);
            c[n] = w.real();
            s[n] = w.imag();
        }
        std::vector<juce::dsp::Complex<float>> input (count), output (count);
        const xtc::spatial::FftPlanCache::Lease plan (shortOrder);
        for (size_t r = 0; r <= parts / 2; ++r)
        {
            std::fill (input.begin(), input.end(), juce::dsp::Complex<float> {});
            for (size_t begin = 0; begin < taps.size(); begin += count)
                for (size_t n = begin; n < std::min (begin + count, taps.size()); ++n)
                    input[n - begin] += juce::dsp::Complex<float> ((float) re[n], (float) im[n]);
            plan.perform (input.data(), output.data(), false);
            for (size_t q = 0; q < count; ++q)
            {
                const auto k = parts * q + r;
                power[std::min (k, size - k)] = square ((double) output[q].real()) + square ((double) output[q].imag());
            }
            for (size_t n = 0; n < taps.size(); ++n)
            {
                const auto real = re[n] * c[n] - im[n] * s[n];
                im[n] = re[n] * s[n] + im[n] * c[n];
                re[n] = real;
            }
        }
    }
};

// Points in ascending order: both ends of the passband and the FFT bins between.
struct ResponseGrid
{
    std::vector<double> hz, x, fir;

    ResponseGrid (const FirSpectrum& spectrum, double low, double high)
    {
        size_t first = 1, end = 1;
        while ((double) first * spectrum.binHz <= low) ++first;
        for (end = first; end < spectrum.power.size() && (double) end * spectrum.binHz < high;) ++end;
        const auto count = end - first + 2;
        hz.resize (count);
        x.resize (count);
        fir.resize (count);
        for (size_t i = 1; i + 1 < count; ++i)
        {
            hz[i] = (double) (first + i - 1) * spectrum.binHz;
            fir[i] = std::sqrt (spectrum.power[first + i - 1]);
        }
        // sin(a+b) for runs of equally spaced bins. No term is negative up to
        // Nyquist, so small angles keep their relative precision.
        constexpr size_t run = 64;
        const auto step = .5 * spectrum.radiansPerHz * spectrum.binHz;
        std::array<double, run> c, s;
        for (size_t i = 0; i < run; ++i)
        {
            c[i] = std::cos (step * (double) i);
            s[i] = std::sin (step * (double) i);
        }
        for (size_t begin = 1; begin + 1 < count; begin += run)
        {
            const auto angle = step * (double) (first + begin - 1);
            const auto a = std::sin (angle), b = std::cos (angle);
            const auto length = std::min (run, count - 1 - begin);
            for (size_t i = 0; i < length; ++i)
            {
                const auto half = a * c[i] + b * s[i];
                x[begin + i] = 2. * half * half;
            }
        }
        for (auto [i, f] : { std::pair { size_t (0), low }, std::pair { count - 1, high } })
        {
            hz[i] = f;
            x[i] = frequencyVariable (spectrum.radiansPerHz * f);
            fir[i] = spectrum.magnitude (f);
        }
    }
};

// Evaluates every grid point and bounds every interval between neighbours.
// Short blocks and one section per loop let the compiler vectorise all of it.
struct CascadeScan
{
    std::vector<double> bound; // Power bound for points [i, i+1], infinite if unknown.
    double maximum = 0.;       // Largest power at a point.
    bool finite = true;

    CascadeScan (const FirSpectrum& spectrum, const EqSections& sections, const ResponseGrid& grid)
        : bound (grid.hz.size() - 1)
    {
        constexpr size_t block = 256;
        constexpr auto infinity = std::numeric_limits<double>::infinity();
        std::array<double, block + 1> level, ratio, value, upper;
        for (size_t begin = 0; begin < bound.size(); begin += block)
        {
            const auto count = std::min (block, bound.size() - begin);
            const auto* hz = grid.hz.data() + begin;
            const auto* x = grid.x.data() + begin;
            const auto* fir = grid.fir.data() + begin;
            for (size_t i = 0; i <= count; ++i)
            {
                value[i] = fir[i] * fir[i];
                level[i] = fir[i] + spectrum.fftError;
            }
            for (size_t i = 0; i < count; ++i)
            {
                // As in peakPowerBound, but the product of the individual
                // maxima is a cheaper upper bound than that of polynomials.
                const auto width = spectrum.radiansPerHz * (hz[i + 1] - hz[i]);
                const auto error = width * width / 8.;
                const auto rise = x[i + 1] - x[i];
                const auto margin = spectrum.secondMoment * error
                                  + std::abs (level[i + 1] - level[i]) * (rise > error ? error / rise : 1.);
                const auto top = (level[i] > level[i + 1] ? level[i] : level[i + 1]) + margin;
                upper[i] = square (top < spectrum.sum ? top : spectrum.sum);
            }
            for (const auto& section : sections)
            {
                const auto n = section.numerator, d = section.denominator;
                for (size_t i = 0; i <= count; ++i)
                {
                    const auto divisor = d (x[i]);
                    ratio[i] = divisor > 0. ? n (x[i]) / divisor : infinity;
                    value[i] *= ratio[i];
                }
                for (size_t i = 0; i < count; ++i)
                {
                    const auto gap = square (x[i] - x[i + 1]);
                    const auto divisor = d (x[i]) + d (x[i + 1]) - d.bend * gap;
                    const auto middle = divisor > 0. ? (n (x[i]) + n (x[i + 1]) - n.bend * gap) / divisor : infinity;
                    const auto ends = ratio[i] > ratio[i + 1] ? ratio[i] : ratio[i + 1];
                    upper[i] *= ends > middle ? ends : middle;
                }
            }
            for (size_t i = 0; i < count; ++i)
                bound[begin + i] = upper[i] > 0. && upper[i] < infinity ? upper[i] : infinity;
            for (size_t i = 0; i <= count; ++i)
            {
                finite &= value[i] < infinity;
                maximum = value[i] > maximum ? value[i] : maximum;
            }
        }
    }
};

double cascadePeakDb (const FirSpectrum& fir, const EqSections& sections, double high, double peakDb)
{
    constexpr double directToleranceDb = 5.e-7;
    // A single nonzero tap has constant magnitude and needs no FFT allowance.
    const auto fftToleranceDb = fir.taps.size() == 1 ? directToleranceDb : 1.e-4;
    if (! std::isfinite (fir.sum)) return std::numeric_limits<double>::quiet_NaN();
    const ResponseGrid grid (fir, 20., high);
    const CascadeScan scan (fir, sections, grid);
    if (! scan.finite) return std::numeric_limits<double>::quiet_NaN();

    // Compare powers. Only a new maximum needs a logarithm.
    double peak = 0., accepted = 0., screened = 0.;
    const auto raise = [&] (double level)
    {
        peakDb = level;
        peak = std::pow (10., peakDb / 10.);
        accepted = peak * std::pow (10., directToleranceDb / 10.);
        screened = peak * std::pow (10., fftToleranceDb / 10.);
    };
    raise (std::max (peakDb, powerDb (scan.maximum)));
    const auto inspect = [&] (ResponsePoint point)
    {
        const auto x = frequencyVariable (point.hz * fir.radiansPerHz);
        auto power = square (point.fir);
        for (const auto& section : sections) power *= section.numerator (x) / section.denominator (x);
        if (! std::isfinite (power)) peakDb = std::numeric_limits<double>::quiet_NaN();
        else if (power > peak) raise (std::max (peakDb, powerDb (power)));
    };

    // A fixed neighbourhood around each pole misses peaks displaced by
    // other sections. Discard an interval only by bounding the full product.
    std::vector<PowerRatio> product (2 * sections.size() + 2);
    const auto fullBound = [&] (ResponsePoint left, ResponsePoint right)
    {
        return peakPowerBound (left, right, fir.radiansPerHz, fir.secondMoment, sections, product);
    };
    double ceiling = peak;
    const auto search = [&] (auto&& self, ResponsePoint left, ResponsePoint right) -> void
    {
        if (! std::isfinite (peakDb)) return;
        const auto upper = fullBound (left, right);
        const auto hz = .5 * (left.hz + right.hz);
        if (upper <= accepted || hz <= left.hz || hz >= right.hz)
        {
            ceiling = std::max (ceiling, upper);
            return;
        }
        const ResponsePoint mid { hz, fir.magnitude (hz) };
        inspect (mid);
        self (self, left, mid);
        self (self, mid, right);
    };
    const auto approximate = [&] (size_t i)
    {
        const bool end = i == 0 || i + 1 == grid.hz.size();
        return ResponsePoint { grid.hz[i], grid.fir[i] + (end ? 0. : fir.fftError) };
    };
    struct Candidate { double bound; size_t index; };
    std::vector<Candidate> candidates;
    for (size_t i = 0; i < scan.bound.size(); ++i)
    {
        auto upper = scan.bound[i];
        if (upper > accepted) upper = std::min (upper, fullBound (approximate (i), approximate (i + 1)));
        if (upper > accepted) candidates.push_back ({ upper, i });
        else ceiling = std::max (ceiling, upper);
    }
    // Highest bound first: the peak is found early and rules out the rest.
    std::sort (candidates.begin(), candidates.end(), [] (const Candidate& a, const Candidate& b)
        { return a.bound != b.bound ? a.bound > b.bound : a.index < b.index; });
    for (size_t n = 0; n < candidates.size(); ++n)
    {
        const auto [upper, i] = candidates[n];
        // A nearly flat response has thousands of equivalent intervals.
        // Do not resolve all of them below the FFT allowance.
        if (upper <= (n < 64 ? accepted : screened))
        {
            ceiling = std::max (ceiling, upper);
            break;
        }
        // Recompute competitive endpoints from the taps in double precision.
        const ResponsePoint left { grid.hz[i], fir.magnitude (grid.hz[i]) };
        const ResponsePoint right { grid.hz[i + 1], fir.magnitude (grid.hz[i + 1]) };
        inspect (left);
        inspect (right);
        search (search, left, right);
        if (! std::isfinite (peakDb)) break;
    }
    // Keep the upper end of the search tolerance to cover rounding when
    // the playback response is evaluated with complex arithmetic.
    if (! std::isfinite (peakDb) || ! std::isfinite (ceiling)) return std::numeric_limits<double>::quiet_NaN();
    const auto result = std::max (peakDb, powerDb (ceiling));
    return result > 0. ? result + directToleranceDb : result;
}

double firPeakDb (const FirSpectrum& fir, double high, double peakDb)
{
    const auto& power = fir.power;
    const auto binHz = fir.binHz;
    if (! std::isfinite (fir.sum)) return std::numeric_limits<double>::quiet_NaN();
    size_t first = 1, end = 1;
    while ((double) first * binHz < 20.) ++first;
    for (end = first; end < power.size() && (double) end * binHz <= high;) ++end;
    double maximum = 0.;
    for (auto i = first; i < end; ++i) maximum = std::max (maximum, power[i]);
    peakDb = std::max (peakDb, powerDb (maximum));
    // Long echo trains can have thousands of equal peaks. Once the FFT
    // reaches the triangle-inequality bound there is no higher FIR peak.
    if (peakDb >= db (fir.sum) - 1.e-6) return std::max (peakDb, db (fir.sum));

    struct Peak { double hz = 0., magnitude = 0.; };
    const auto consider = [&] (Peak& best, double hz)
    {
        if (hz < 20. || hz > high) return;
        const auto value = fir.magnitude (hz);
        if (value > best.magnitude) best = { hz, value };
    };
    Peak best;
    consider (best, 20.);
    consider (best, high);
    std::vector<size_t> candidates;
    const auto threshold = std::pow (10., (peakDb - 3.) / 10.);
    for (auto i = first; i < end && i + 1 < power.size(); ++i)
        if (power[i] >= threshold && power[i] >= power[i - 1] && power[i] >= power[i + 1])
            candidates.push_back (i);
    // Highest first. Between bins the magnitude exceeds the larger neighbour
    // by at most the interpolation error, which soon rules out all others.
    std::sort (candidates.begin(), candidates.end(), [&] (size_t a, size_t b)
        { return power[a] != power[b] ? power[a] > power[b] : a < b; });
    const auto margin = fir.fftError + fir.secondMoment * square (fir.radiansPerHz * binHz) / 8.;
    for (const auto i : candidates)
    {
        if (std::sqrt (power[i]) + margin < best.magnitude) break;
        const auto left = powerDb (power[i - 1]);
        const auto right = powerDb (power[i + 1]);
        const auto curvature = 2. * powerDb (power[i]) - left - right;
        if (curvature <= 0.) continue;
        // The parabola only locates a candidate. Evaluate the actual DFT.
        const auto offset = std::clamp (.5 * (right - left) / curvature, -.5, .5);
        consider (best, ((double) i + offset) * binHz);
    }
    peakDb = std::max (peakDb, db (best.magnitude));
    if (db (best.magnitude) < peakDb - 3.) return peakDb;
    auto step = binHz;
    for (int i = 0; i < 16; ++i)
    {
        const auto centre = best.hz;
        step *= .5;
        consider (best, centre - step);
        consider (best, centre + step);
    }
    return std::max (peakDb, db (best.magnitude));
}
}

double roomCorrectionPeakDb (const CorrectionDesignResult& design, const ChannelDspConfig& output)
{
    if (! design.valid || ! std::isfinite (design.sampleRate) || design.sampleRate <= 0.0
        || design.frequenciesHz.empty() || design.frequenciesHz.size() != design.filterComplex.size())
        return std::numeric_limits<double>::quiet_NaN();
    EqSections sections;
    for (const auto& band : output.peqBands)
    {
        if (! band.enabled) continue;
        if (! std::isfinite (band.frequencyHz) || ! std::isfinite (band.q) || ! std::isfinite (band.gainDb))
            return std::numeric_limits<double>::quiet_NaN();
        sections.push_back (eqSection (*correctionEqCoefficients (design.sampleRate, band)));
    }
    double maximum = 0.0;
    bool covered = false;
    for (size_t i = 0; i < design.frequenciesHz.size(); ++i)
    {
        const auto f = design.frequenciesHz[i];
        if (! std::isfinite (f) || ! std::isfinite (design.filterComplex[i].real())
            || ! std::isfinite (design.filterComplex[i].imag())) return std::numeric_limits<double>::quiet_NaN();
        if (f < 20.0 || f > std::min (20000.0, design.sampleRate * 0.5)) continue;
        covered = true;
        const auto x = frequencyVariable (twoPi * f / design.sampleRate);
        auto power = std::norm (design.filterComplex[i]);
        for (const auto& section : sections) power *= section.numerator (x) / section.denominator (x);
        if (! std::isfinite (power)) return std::numeric_limits<double>::quiet_NaN();
        maximum = std::max (maximum, power);
    }
    if (! covered) return std::numeric_limits<double>::quiet_NaN();
    const auto peakDb = powerDb (maximum);
    if (design.impulseResponse.empty()) return peakDb;
    const auto high = std::min (20000.0, design.sampleRate * .5);
    if (design.impulseResponse.size() > 65536) return std::numeric_limits<double>::quiet_NaN();
    // Leading and trailing zeros do not affect the magnitude.
    const auto nonzero = [] (float x) { return x != 0.f; };
    const auto first = std::find_if (design.impulseResponse.begin(), design.impulseResponse.end(), nonzero);
    if (first == design.impulseResponse.end()) return peakDb;
    const auto last = std::find_if (design.impulseResponse.rbegin(), design.impulseResponse.rend(), nonzero).base();
    const FirSpectrum fir ({ first, last }, design.sampleRate);
    return sections.empty() ? firPeakDb (fir, high, peakDb) : cascadePeakDb (fir, sections, high, peakDb);
}

double roomCorrectionHeadroomGainDb (const CorrectionDesignResult& design,
    const ChannelDspConfig& output, double maximumBoostDb)
{
    if (! std::isfinite (maximumBoostDb) || maximumBoostDb < 0.0)
        return std::numeric_limits<double>::quiet_NaN();
    const auto peak = roomCorrectionPeakDb (design, output);
    return std::isfinite (peak) ? std::min (0.0, maximumBoostDb - peak) : peak;
}

RoomCorrectionSystemAlignment alignRoomCorrectionSystem (
    const std::vector<RoomCorrectionSystemResponse>& responses, double fc, double target,
    const RoomCorrectionAlignmentSettings& settings, const std::function<bool()>& cancelled)
{
    RoomCorrectionSystemAlignment result;
    if (! std::isfinite (fc) || fc < 20.0 || ! std::isfinite (target)
        || ! std::isfinite (settings.searchRangeMs) || settings.searchRangeMs <= 0.0 || settings.searchRangeMs > 250.0
        || ! std::isfinite (settings.coarseStepMs) || settings.coarseStepMs < 0.02
        || ! std::isfinite (settings.fineStepMs) || settings.fineStepMs < 0.005)
    { result.error = "Invalid crossover or alignment search settings."; return result; }
    bool hasLeft = false, hasRight = false, hasSub = false;
    for (const auto& r : responses)
    {
        if ((int) r.source < 0 || (int) r.source > 3)
        { result.error = "System alignment currently supports L, R and L+R input sources."; return result; }
        if (r.frequenciesHz.size() < 2 || r.frequenciesHz.size() != r.correctedComplex.size())
        { result.error = "A system response is unavailable."; return result; }
        for (size_t i = 0; i < r.frequenciesHz.size(); ++i)
            if (! std::isfinite (r.frequenciesHz[i]) || (i > 0 && r.frequenciesHz[i] <= r.frequenciesHz[i - 1])
                || ! std::isfinite (r.correctedComplex[i].real()) || ! std::isfinite (r.correctedComplex[i].imag()))
            { result.error = "A system response has invalid frequency data."; return result; }
        if (r.frequenciesHz.front() > fc / 2.0 || r.frequenciesHz.back() < fc * 2.0)
        { result.error = "A system response does not cover the crossover scoring band."; return result; }
        if (r.source == OutputSourceSelect::off) continue;
        hasSub |= r.isSubwoofer;
        hasLeft |= ! r.isSubwoofer && (r.source == OutputSourceSelect::programBusLeft || r.source == OutputSourceSelect::both);
        hasRight |= ! r.isSubwoofer && (r.source == OutputSourceSelect::programBusRight || r.source == OutputSourceSelect::both);
    }
    if (! hasLeft || ! hasRight || ! hasSub)
    { result.error = "System alignment requires measured Left, Right and LFE routes."; return result; }
    constexpr size_t count = 193; // 96 log-spaced samples/octave, never a few selected points.
    std::vector<std::complex<double>> left (count), right (count), sub (count), subLeft (count), subRight (count);
    result.frequenciesHz.resize (count);
    for (size_t i = 0; i < count; ++i)
    {
        const auto f = fc * std::pow (2.0, -1.0 + 2.0 * (double) i / (count - 1));
        result.frequenciesHz[i] = f;
        for (const auto& r : responses)
        {
            if (r.source == OutputSourceSelect::off) continue;
            const auto x = sample (r, f);
            if (r.isSubwoofer)
            {
                // Preserve actual source routing within the fixed sub group.
                if (r.source == OutputSourceSelect::programBusLeft || r.source == OutputSourceSelect::both) subLeft[i] += x;
                if (r.source == OutputSourceSelect::programBusRight || r.source == OutputSourceSelect::both) subRight[i] += x;
            }
            else
            {
                if (r.source == OutputSourceSelect::programBusLeft || r.source == OutputSourceSelect::both) left[i] += x;
                if (r.source == OutputSourceSelect::programBusRight || r.source == OutputSourceSelect::both) right[i] += x;
            }
        }
        sub[i] = (subLeft[i] + subRight[i]) * 0.5;
    }
    const auto score = [&] (double delay, bool invert)
    {
        Score s; s.delay = delay; s.inverted = invert;
        std::array<double, count> values {};
        double cancellationSquares = 0.0;
        for (size_t i = 0; i < count; ++i)
        {
            const auto m = (left[i] + right[i]) * 0.5;
            const auto b = sub[i] * (invert ? -1.0 : 1.0) * std::polar (1.0, -twoPi * result.frequenciesHz[i] * delay * 0.001);
            values[i] = db (std::abs (m + b));
            const auto rotate = (invert ? -1.0 : 1.0) * std::polar (1.0, -twoPi * result.frequenciesHz[i] * delay * 0.001);
            const auto cancellation = [&] (std::complex<double> a, std::complex<double> branch)
            { return std::max (0.0, db (std::abs (a) + std::abs (branch)) - db (std::abs (a + branch)) - 6.0); };
            const auto c = std::max ({ cancellation (m, b), cancellation (left[i], subLeft[i] * rotate),
                                      cancellation (right[i], subRight[i] * rotate) });
            cancellationSquares += c * c;
        }
        double squares = 0.0, alternate = 0.0;
        for (size_t i = 0; i < count; ++i)
        {
            const auto smoothed = [&] (int halfWidth)
            {
                const auto lo = std::max (0, (int) i - halfWidth);
                const auto hi = std::min ((int) count - 1, (int) i + halfWidth);
                double sum = 0.0;
                for (auto j = lo; j <= hi; ++j) sum += values[(size_t) j];
                return sum / (hi - lo + 1);
            };
            const auto e = smoothed (8) - target; // 1/6 octave full width.
            const auto a = smoothed (10) - target; // Broader smoothing + alternating grid robustness.
            squares += e * e;
            if (i % 2 != 0) alternate += a * a;
        }
        s.rms = std::sqrt (squares / count);
        s.cancel = std::sqrt (cancellationSquares / count);
        s.robust = std::sqrt (alternate / (count / 2));
        s.value = s.rms + 0.3 * s.cancel + 0.2 * std::abs (s.robust - s.rms);
        return s;
    };
    const auto better = [] (const Score& a, const Score& b)
    {
        if (std::abs (a.value - b.value) > 1.0e-6) return a.value < b.value;
        if (std::abs (a.delay) != std::abs (b.delay)) return std::abs (a.delay) < std::abs (b.delay);
        return a.inverted < b.inverted;
    };
    std::vector<Score> coarse;
    const auto range = settings.searchRangeMs;
    const auto steps = (int) std::ceil (2.0 * range / settings.coarseStepMs);
    for (auto polarity : { false, true })
        for (auto i = 0; i <= steps; ++i)
        {
            if (cancelled && cancelled()) { result.error = "System alignment cancelled."; return result; }
            coarse.push_back (score (-range + 2.0 * range * i / steps, polarity));
        }
    // Strict ordering for sort; tolerance is used only when selecting the winner.
    std::sort (coarse.begin(), coarse.end(), [] (const Score& a, const Score& b)
        { return a.value < b.value; });
    auto best = coarse.front();
    std::vector<Score> seeds;
    for (const auto& c : coarse)
    {
        if (better (c, best)) best = c;
        if (std::none_of (seeds.begin(), seeds.end(), [&] (const auto& p)
            { return p.inverted == c.inverted && std::abs (p.delay - c.delay) < 1.0; })) seeds.push_back (c);
        if (seeds.size() == 5) break;
    }
    for (const auto& seed : seeds)
        for (double d = std::max (-range, seed.delay - settings.coarseStepMs);
             d <= std::min (range, seed.delay + settings.coarseStepMs) + 1.0e-9; d += settings.fineStepMs)
        {
            if (cancelled && cancelled()) { result.error = "System alignment cancelled."; return result; }
            const auto s = score (d, seed.inverted);
            if (better (s, best)) best = s;
        }
    result.relativeSubDelayMs = best.delay;
    result.invertSubwoofer = best.inverted;
    result.smoothedErrorDb = best.rms;
    result.cancellationDb = best.cancel;
    result.robustnessErrorDb = best.robust;
    result.score = best.value;
    result.atSearchBoundary = std::abs (best.delay) >= range - settings.coarseStepMs;
    if (result.atSearchBoundary) result.warning = juce::String::fromUTF8 ("최적 지연이 탐색 한계에 닿았습니다. 범위를 넓혀 확인하세요.");
    if (best.cancel > 3.0) result.warning += juce::String::fromUTF8 (" 좌우 채널의 상쇄를 확인하세요.");
    if (std::abs (best.robust - best.rms) > 1.0) result.warning += juce::String::fromUTF8 (" 평활화나 주파수 간격에 따라 결과가 달라집니다.");
    for (size_t i = 0; i < count; ++i)
    {
        const auto m = (left[i] + right[i]) * 0.5;
        const auto b = sub[i] * (best.inverted ? -1.0 : 1.0) * std::polar (1.0, -twoPi * result.frequenciesHz[i] * best.delay * 0.001);
        // A negative relative sub delay is implemented by delaying the mains.
        // Restore that common delay so returned complex curves describe the realizable runtime.
        const auto common = std::polar (1.0, -twoPi * result.frequenciesHz[i] * std::max (0.0, -best.delay) * 0.001);
        result.mainAverage.push_back (m * common); result.subwoofer.push_back (b * common);
        result.combined.push_back ((m + b) * common);
        const auto rotate = (best.inverted ? -1.0 : 1.0) * std::polar (1.0, -twoPi * result.frequenciesHz[i] * best.delay * 0.001);
        result.leftCombined.push_back ((left[i] + subLeft[i] * rotate) * common);
        result.rightCombined.push_back ((right[i] + subRight[i] * rotate) * common);
    }
    result.valid = true;
    return result;
}
} // namespace xtc::measurements

