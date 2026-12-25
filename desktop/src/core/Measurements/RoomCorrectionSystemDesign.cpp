#include "Measurements/RoomCorrectionSystemDesign.h"
#include "Routing/CorrectionEq.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <limits>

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
        : (path.acousticTiming.relativeDelayMs + ms) * 0.001
            - path.validatedDirectPeakSample / path.sampleRate;
    for (size_t i = 0; i < r.frequenciesHz.size(); ++i)
    {
        r.correctedComplex.push_back (design.measuredComplex[i] * design.filterComplex[i] * std::pow (10.0, gainDb / 20.0)
            * std::polar (1.0, -twoPi * r.frequenciesHz[i] * seconds));
        if (fraction > 0)
            r.correctedComplex.back() *= (1.0 - fraction) + std::polar (fraction, -twoPi * r.frequenciesHz[i] / path.sampleRate);
    }
    return r;
}

double roomCorrectionPeakDb (const CorrectionDesignResult& design, const ChannelDspConfig& output)
{
    if (! design.valid || ! std::isfinite (design.sampleRate) || design.sampleRate <= 0.0
        || design.frequenciesHz.empty() || design.frequenciesHz.size() != design.filterComplex.size())
        return std::numeric_limits<double>::quiet_NaN();
    std::vector<juce::dsp::IIR::Coefficients<float>::Ptr> coefficients;
    for (const auto& band : output.peqBands)
        if (band.enabled) coefficients.push_back (correctionEqCoefficients (design.sampleRate, band));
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
    const auto inspect = [&] (double hz)
    {
        const auto z = std::polar (1.0, -twoPi * hz / design.sampleRate);
        std::complex<double> h {};
        for (auto it = design.impulseResponse.rbegin(); it != design.impulseResponse.rend(); ++it)
            h = h * z + (double) *it;
        auto magnitude = std::abs (h);
        for (const auto& c : coefficients) magnitude *= c->getMagnitudeForFrequency (hz, design.sampleRate);
        return std::isfinite (magnitude) ? db (magnitude) : std::numeric_limits<double>::quiet_NaN();
    };
    for (const auto f : { 20., high })
    {
        const auto value = inspect (f);
        if (! std::isfinite (value)) return value;
        peakDb = std::max (peakDb, value);
    }
    for (const auto& band : output.peqBands)
        if (band.enabled && band.frequencyHz >= 20 && band.frequencyHz <= high)
        {
            const auto value = inspect (band.frequencyHz);
            if (! std::isfinite (value)) return value;
            peakDb = std::max (peakDb, value);
        }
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

