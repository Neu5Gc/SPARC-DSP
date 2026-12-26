#include "Measurements/RoomCorrectionSystemDesign.h"
#include "Measurements/RoomCorrectionPrediction.h"
#include "Routing/CorrectionEq.h"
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

// Multiplication by exp(j*w) preserves magnitude. Use x = 1 - cos(w)
// so that the real part retains precision at low frequencies.
double frequencyVariable (double w)
{
    const auto s = std::sin (.5 * w);
    return 2. * s * s;
}

double sectionPower (double b0, double b1, double b2, double x)
{
    const auto re = (b0 + b1 + b2) - (b0 + b2) * x;
    return re * re + (b0 - b2) * (b0 - b2) * x * (2. - x);
}

using EqSections = std::vector<juce::dsp::IIR::Coefficients<float>::Ptr>;

double peakPowerBound (ResponsePoint left, ResponsePoint right, double radiansPerHz,
                       double secondMoment, const EqSections& sections, std::vector<PowerRatio>& product,
                       double firLimit, bool screen)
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
    const auto square = [] (double a) { return a * a; };
    double independent = square (std::min (firLimit, std::max (left.fir, right.fir) + margin));
    product[0] = { square (left.fir + margin), 1. };
    product[1] = { square (right.fir + margin), 1. };
    size_t degree = 1;
    for (const auto& section : sections)
    {
        const auto* k = section->getRawCoefficients();
        const auto polynomial = [=] (double b0, double b1, double b2)
        {
            // Clear (1+t)^2 from the quadratic in x.
            const auto a = sectionPower (b0, b1, b2, x);
            const auto c = sectionPower (b0, b1, b2, y);
            return std::array { a, a + c - 4. * b0 * b2 * square (x - y), c };
        };
        const auto n = polynomial (k[0], k[1], k[2]);
        const auto d = polynomial (1., k[3], k[4]);
        if (d[1] <= 0.) return std::numeric_limits<double>::infinity(); // Subdivide near a pole.
        // The product of individual maxima is a cheap upper bound. For
        // competing intervals, multiply the polynomials before taking a max
        // so that opposing slopes and exact cancellation are preserved.
        if (screen)
        {
            if (d[0] <= 0. || d[2] <= 0.) return std::numeric_limits<double>::infinity();
            independent *= std::max ({ n[0] / d[0], n[1] / d[1], n[2] / d[2] });
            continue;
        }
        // Normalise each factor to avoid underflow in cascaded low-frequency sections.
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
    if (screen)
        return independent > 0. && std::isfinite (independent) ? independent : std::numeric_limits<double>::infinity();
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
    std::span<const float> taps, bins;
    double radiansPerHz, binHz;

    double magnitude (double hz) const
    {
        const auto z = std::polar (1., -radiansPerHz * hz);
        std::complex<double> h {};
        for (auto it = taps.rbegin(); it != taps.rend(); ++it)
            h = h * z + (double) *it;
        return std::abs (h);
    }

    double binMagnitude (size_t i) const
    {
        return std::hypot ((double) bins[2 * i], (double) bins[2 * i + 1]);
    }
};

double cascadePeakDb (const FirSpectrum& fir, const EqSections& coefficients, int order, double high, double peakDb)
{
    constexpr double directToleranceDb = 5.e-7;
    // A single nonzero tap has constant magnitude and needs no FFT allowance.
    const auto fftToleranceDb = fir.taps.size() == 1 ? directToleranceDb : 1.e-4;
    const auto size = size_t (1) << order;
    const auto taps = fir.taps;
    double sum = 0., moment = 0., secondMoment = 0.;
    for (size_t i = 0; i < taps.size(); ++i)
    {
        const auto a = std::abs ((double) taps[i]);
        sum += a;
        moment += a * (double) i;
    }
    if (! std::isfinite (sum)) return std::numeric_limits<double>::quiet_NaN();
    const auto centre = moment / sum;
    for (size_t i = 0; i < taps.size(); ++i)
    {
        const auto offset = (double) i - centre;
        secondMoment += std::abs ((double) taps[i]) * offset * offset;
    }
    const auto inspect = [&] (ResponsePoint point)
    {
        const auto x = frequencyVariable (point.hz * fir.radiansPerHz);
        auto magnitude = point.fir;
        for (const auto& c : coefficients)
        {
            const auto* k = c->getRawCoefficients();
            magnitude *= std::sqrt (sectionPower (k[0], k[1], k[2], x) / sectionPower (1., k[3], k[4], x));
        }
        if (! std::isfinite (magnitude)) peakDb = std::numeric_limits<double>::quiet_NaN();
        peakDb = std::max (peakDb, db (magnitude));
    };
    for (size_t i = 1; i <= size / 2 && (double) i * fir.binHz < high; ++i)
        if ((double) i * fir.binHz > 20.) inspect ({ (double) i * fir.binHz, fir.binMagnitude (i) });

    // A fixed neighbourhood around each pole misses peaks displaced by
    // other sections. Discard an interval only by bounding the full product.
    std::vector<PowerRatio> product (2 * coefficients.size() + 2);
    const auto boundDb = [&] (ResponsePoint left, ResponsePoint right, bool screen = false)
    {
        const auto power = peakPowerBound (left, right, fir.radiansPerHz, secondMoment,
                                           coefficients, product, sum, screen);
        return db (std::sqrt (power));
    };
    double ceiling = peakDb;
    const auto search = [&] (auto&& self, ResponsePoint left, ResponsePoint right) -> void
    {
        if (! std::isfinite (peakDb)) return;
        const auto upper = boundDb (left, right);
        const auto hz = .5 * (left.hz + right.hz);
        if (upper <= peakDb + directToleranceDb || hz <= left.hz || hz >= right.hz)
        {
            ceiling = std::max (ceiling, upper);
            return;
        }
        const ResponsePoint mid { hz, fir.magnitude (hz) };
        inspect (mid);
        self (self, left, mid);
        self (self, mid, right);
    };
    ResponsePoint left { 20., fir.magnitude (20.) };
    const ResponsePoint end { high, fir.magnitude (high) };
    inspect (left);
    inspect (end);
    // Allow for single-precision FFT roundoff in the screening pass.
    // Recompute competitive endpoints from the taps in double precision.
    const auto fftError = taps.size() == 1 ? 0. : order * (double) std::numeric_limits<float>::epsilon() * sum;
    for (size_t i = 1; i <= size / 2 && left.hz < high; ++i)
    {
        const auto hz = (double) i * fir.binHz;
        if (hz <= left.hz) continue;
        auto right = hz < high ? ResponsePoint { hz, fir.binMagnitude (i) + fftError } : end;
        auto upper = boundDb (left, right, true);
        if (upper > peakDb + fftToleranceDb) upper = std::min (upper, boundDb (left, right));
        if (upper > peakDb + fftToleranceDb)
        {
            left.fir = fir.magnitude (left.hz);
            right.fir = fir.magnitude (right.hz);
            inspect (left);
            inspect (right);
            search (search, left, right);
        }
        else ceiling = std::max (ceiling, upper);
        left = right;
    }
    // Keep the upper end of the search tolerance to cover rounding when
    // the playback response is evaluated with complex arithmetic.
    if (! std::isfinite (peakDb) || ! std::isfinite (ceiling)) return std::numeric_limits<double>::quiet_NaN();
    const auto result = std::max (peakDb, ceiling);
    return result > 0. ? result + directToleranceDb : result;
}
}

double roomCorrectionPeakDb (const CorrectionDesignResult& design, const ChannelDspConfig& output)
{
    if (! design.valid || ! std::isfinite (design.sampleRate) || design.sampleRate <= 0.0
        || design.frequenciesHz.empty() || design.frequenciesHz.size() != design.filterComplex.size())
        return std::numeric_limits<double>::quiet_NaN();
    EqSections coefficients;
    for (const auto& band : output.peqBands)
    {
        if (! band.enabled) continue;
        if (! std::isfinite (band.frequencyHz) || ! std::isfinite (band.q) || ! std::isfinite (band.gainDb))
            return std::numeric_limits<double>::quiet_NaN();
        coefficients.push_back (correctionEqCoefficients (design.sampleRate, band));
    }
    double peakDb = -240.0;
    bool covered = false;
    for (size_t i = 0; i < design.frequenciesHz.size(); ++i)
    {
        const auto f = design.frequenciesHz[i];
        if (! std::isfinite (f) || ! std::isfinite (design.filterComplex[i].real())
            || ! std::isfinite (design.filterComplex[i].imag())) return std::numeric_limits<double>::quiet_NaN();
        if (f < 20.0 || f > std::min (20000.0, design.sampleRate * 0.5)) continue;
        covered = true;
        auto magnitude = std::abs (design.filterComplex[i]);
        for (const auto& coefficient : coefficients)
            magnitude *= coefficient->getMagnitudeForFrequency (f, design.sampleRate);
        if (! std::isfinite (magnitude)) return std::numeric_limits<double>::quiet_NaN();
        peakDb = std::max (peakDb, db (magnitude));
    }
    if (! covered) return std::numeric_limits<double>::quiet_NaN();
    if (design.impulseResponse.empty()) return peakDb;
    const auto high = std::min (20000.0, design.sampleRate * .5);
    const auto length = design.impulseResponse.size();
    if (length > 65536) return std::numeric_limits<double>::quiet_NaN();
    // Leading and trailing zeros do not affect the magnitude.
    const auto nonzero = [] (float x) { return x != 0.f; };
    const auto first = std::find_if (design.impulseResponse.begin(), design.impulseResponse.end(), nonzero);
    if (first == design.impulseResponse.end()) return peakDb;
    const auto last = std::find_if (design.impulseResponse.rbegin(), design.impulseResponse.rend(), nonzero).base();
    // Use an oversampled FFT to seed the search, clipping the first and last
    // intervals to the same passband as the design samples.
    int order = 1;
    while ((size_t (1) << order) < 16 * length) ++order;
    const auto size = size_t (1) << order;
    std::vector<float> spectrum (2 * size);
    std::copy (first, last, spectrum.begin());
    juce::dsp::FFT (order).performRealOnlyForwardTransform (spectrum.data(), true);
    const auto binHz = design.sampleRate / (double) size;
    const FirSpectrum fir { { first, last }, spectrum, twoPi / design.sampleRate, binHz };
    if (! coefficients.empty()) return cascadePeakDb (fir, coefficients, order, high, peakDb);

    std::vector<double> levels;
    levels.reserve (size / 2 + 1);
    for (size_t i = 0; i <= size / 2 && (double) i * binHz <= high + binHz; ++i)
    {
        const auto hz = (double) i * binHz;
        const auto magnitude = hz < 20. - binHz || i == 0 ? 0. : fir.binMagnitude (i);
        if (! std::isfinite (magnitude)) return std::numeric_limits<double>::quiet_NaN();
        const auto value = db (magnitude);
        levels.push_back (value);
        if (hz >= 20. && hz <= high) peakDb = std::max (peakDb, value);
    }
    // Long echo trains can have thousands of equal peaks. Once the FFT
    // reaches the triangle-inequality bound there is no higher FIR peak.
    double sum = 0.;
    for (auto it = first; it != last; ++it) sum += std::abs ((double) *it);
    if (peakDb >= db (sum) - 1.e-6) return std::max (peakDb, db (sum));

    struct Peak { double hz = 0., level = -std::numeric_limits<double>::infinity(); };
    const auto consider = [&] (Peak& best, double hz)
    {
        if (hz < 20. || hz > high) return;
        const auto value = db (fir.magnitude (hz));
        if (! std::isfinite (value)) peakDb = std::numeric_limits<double>::quiet_NaN();
        if (value > best.level) best = { hz, value };
        peakDb = std::max (peakDb, value);
    };
    const auto refine = [&] (Peak best, double step)
    {
        if (best.level < peakDb - 3.) return;
        for (int i = 0; i < 16; ++i)
        {
            const auto centre = best.hz;
            step *= .5;
            consider (best, centre - step);
            consider (best, centre + step);
        }
    };
    Peak grid;
    consider (grid, 20.);
    consider (grid, high);
    const auto threshold = peakDb - 3.;
    for (size_t i = 1; i + 1 < levels.size(); ++i)
    {
        if ((double) i * binHz < 20. || levels[i] < threshold) continue;
        const auto left = levels[i - 1];
        const auto right = levels[i + 1];
        if (levels[i] < left || levels[i] < right) continue;
        const auto curvature = 2 * levels[i] - left - right;
        if (curvature <= 0.) continue;
        // The parabola only locates a candidate. Evaluate the actual DFT.
        const auto offset = std::clamp (.5 * (right - left) / curvature, -.5, .5);
        consider (grid, ((double) i + offset) * binHz);
    }
    refine (grid, binHz);
    return peakDb;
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

