#include "Measurements/RoomCorrectionStages.h"
#include "Measurements/RoomCorrectionSmoothing.h"
#include "Measurements/RoomCorrectionDirectSound.h"
#include "Measurements/RoomCorrectionLogSmoothing.h"
#include "Routing/CorrectionEq.h"
#include "Spatialization/FftPlanCache.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <limits>

namespace xtc::measurements
{
namespace
{
using Complex = std::complex<double>;
using Cancel = std::function<bool()>;
constexpr double pi = juce::MathConstants<double>::pi;
constexpr double twoPi = 2.0 * pi;
bool stop (const Cancel& c) { return c && c(); }
juce::String stagePlantSignature (const RoutingState& routing)
{
    auto plant = routing;
    juce::String positions;
    for (auto& output : plant.outputChannels)
    {
        output.dsp.delayMs = 0; output.convolution = {};
        positions += "|" + output.speakerPosition;
    }
    return roomCorrectionPlantSignature (plant) + positions;
}
void appendWarning (RoomCorrectionStageResult& r, const juce::String& warning)
{ if (warning.isNotEmpty()) { if (r.warning.isNotEmpty()) r.warning += " "; r.warning += warning; } }
using EqCoefficients = std::vector<juce::dsp::IIR::Coefficients<float>::Ptr>;
EqCoefficients prepareEq (const ChannelDspConfig& dsp, double fs)
{
    EqCoefficients coefficients;
    for (const auto& band : dsp.peqBands) if (band.enabled) coefficients.push_back (correctionEqCoefficients (fs, band));
    return coefficients;
}
double eqMagnitude (const EqCoefficients& coefficients, double f, double fs)
{
    double magnitude = 1.0;
    for (const auto& coefficient : coefficients) magnitude *= coefficient->getMagnitudeForFrequency (f, fs);
    return magnitude;
}
double db (double x) { return 20.0 * std::log10 (std::max (1.e-12, x)); }
int fftSizeFor (size_t n) { int size = 1; while ((size_t) size < n && size < (1 << 20)) size *= 2; return (size_t) size >= n ? size : 0; }
int orderFor (int n) { int order = 0; while ((1 << order) < n) ++order; return order; }
std::vector<Complex> spectrum (const std::vector<float>& impulse, int n, const Cancel& cancel)
{
    if (n == 0 || impulse.size() > (size_t) n || stop (cancel)) return {};
    std::vector<std::complex<float>> a ((size_t) n), b ((size_t) n);
    for (size_t i = 0; i < impulse.size(); ++i) a[i] = { impulse[i], 0.0f };
    xtc::spatial::FftPlanCache::Lease (orderFor (n)).perform (a.data(), b.data(), false);
    if (stop (cancel)) return {};
    std::vector<Complex> result ((size_t) n / 2 + 1);
    for (size_t i = 0; i < result.size(); ++i) result[i] = { b[i].real(), b[i].imag() };
    return result;
}
std::vector<float> convolve (const std::vector<float>& a, const std::vector<float>& b, const Cancel& cancel)
{
    if (a.empty() || b.empty() || stop (cancel)) return {};
    if (a.size() == 1 || b.size() == 1)
    {
        auto result = a.size() == 1 ? b : a;
        const auto scalar = a.size() == 1 ? a[0] : b[0];
        for (auto& value : result) { value *= scalar; if (! std::isfinite (value)) return {}; }
        return result;
    }
    const auto length = a.size() + b.size() - 1;
    const auto n = fftSizeFor (length);
    auto left = spectrum (a, n, cancel), right = spectrum (b, n, cancel);
    if (left.empty() || right.empty()) return {};
    std::vector<std::complex<float>> frequency ((size_t) n), time ((size_t) n);
    for (size_t i = 0; i < left.size(); ++i)
    {
        const auto x = left[i] * right[i];
        frequency[i] = { (float) x.real(), (float) x.imag() };
        if (i > 0 && i < (size_t) n / 2) frequency[(size_t) n - i] = std::conj (frequency[i]);
    }
    xtc::spatial::FftPlanCache::Lease (orderFor (n)).perform (frequency.data(), time.data(), true);
    if (stop (cancel)) return {};
    std::vector<float> result (length);
    for (size_t i = 0; i < length; ++i) { result[i] = time[i].real(); if (! std::isfinite (result[i])) return {}; }
    return result;
}
std::vector<float> minimumPhase (const std::vector<double>& magnitude, int length, const Cancel& cancel)
{
    const int n = (int) (magnitude.size() - 1) * 2;
    std::vector<std::complex<float>> a ((size_t) n), b ((size_t) n);
    for (size_t i = 0; i < magnitude.size(); ++i)
    {
        a[i] = { (float) std::log (std::max (1.e-6, magnitude[i])), 0.0f };
        if (i > 0 && i < (size_t) n / 2) a[(size_t) n - i] = a[i];
    }
    const xtc::spatial::FftPlanCache::Lease fftPlan (orderFor (n));
    const auto& fft = fftPlan.fft();
    fft.perform (a.data(), b.data(), true);
    if (stop (cancel)) return {};
    std::fill (a.begin(), a.end(), std::complex<float> {});
    a[0] = { b[0].real(), 0 }; a[(size_t) n / 2] = { b[(size_t) n / 2].real(), 0 };
    for (int i = 1; i < n / 2; ++i) a[(size_t) i] = { 2 * b[(size_t) i].real(), 0 };
    fft.perform (a.data(), b.data(), false);
    if (stop (cancel)) return {};
    for (int i = 0; i < n; ++i) a[(size_t) i] = std::exp (b[(size_t) i]);
    fft.perform (a.data(), b.data(), true);
    if (stop (cancel)) return {};
    std::vector<float> result ((size_t) length);
    const int taper = std::min (512, length / 8);
    for (int i = 0; i < length; ++i)
    {
        const auto w = i < length - taper ? 1.0 : .5 + .5 * std::cos (pi * (i - length + taper) / (taper - 1));
        result[(size_t) i] = (float) (b[(size_t) i].real() * w);
    }
    return result;
}
std::vector<float> lrImpulse (bool sub, const CorrectionSettings& s, double fs)
{
    // Squared Butterworth cascade, bilinear transformed at the requested corner.
    // First-order Butterworth sections are duplicated too (LR2/LR6).
    std::vector<float> impulse ((size_t) s.firLength, 0.0f); impulse[0] = 1.0f;
    const int half = s.linkwitzRileyOrder / 2;
    for (int duplicate = 0; duplicate < 2; ++duplicate)
    {
        if (half % 2)
        {
            const auto k = std::tan (pi * s.crossoverFrequencyHz / fs);
            const auto b0 = sub ? k / (1 + k) : 1 / (1 + k);
            const auto b1 = sub ? b0 : -b0, a1 = (k - 1) / (k + 1);
            double state = 0;
            for (auto& sample : impulse) { const auto x = sample; const auto y = b0 * x + state; state = b1 * x - a1 * y; sample = (float) y; }
        }
        for (int section = 0; section < half / 2; ++section)
        {
            const auto q = 1.0 / (2.0 * std::sin (pi * (2 * section + 1) / (2 * half)));
            juce::IIRFilter filter;
            filter.setCoefficients (sub ? juce::IIRCoefficients::makeLowPass (fs, s.crossoverFrequencyHz, q)
                                        : juce::IIRCoefficients::makeHighPass (fs, s.crossoverFrequencyHz, q));
            filter.processSamples (impulse.data(), (int) impulse.size());
        }
    }
    if (sub && (s.linkwitzRileyOrder == 2 || s.linkwitzRileyOrder == 6)) for (auto& x : impulse) x = -x;
    return impulse;
}
double weight (double f, double lo, double hi)
{
    if (f <= lo * .5 || f >= hi * 2) return 0;
    if (f >= lo && f <= hi) return 1;
    const auto x = f < lo ? std::log2 (f / (lo * .5)) : std::log2 (hi * 2 / f);
    return x * x * (3 - 2 * x);
}
bool installDiagnostics (CorrectionDesignResult& design, const std::vector<float>& fir, const Cancel& cancel)
{
    if (! design.valid || fir.empty()) return false;
    auto response = spectrum (fir, (int) (design.frequenciesHz.size() - 1) * 2, cancel);
    if (response.empty()) return false;
    design.impulseResponse = fir; design.filterComplex = std::move (response);
    for (size_t i = 0; i < design.frequenciesHz.size(); ++i)
    {
        design.actualFilterDb[i] = db (std::abs (design.filterComplex[i]));
        design.predictedComplex[i] = design.measuredComplex[i] * design.filterComplex[i];
        design.predictedDb[i] = db (std::abs (design.predictedComplex[i]));
    }
    return true;
}
CorrectionDesignResult analyse (const std::vector<float>& plant, const MeasurementPath& path,
    const CorrectionSettings& settings, const Cancel& cancel, const MicrophoneCalibrationState* mic,
    bool directReference, bool legacyConditioning = false)
{
    CorrectionDesignResult result;
    result.sampleRate = path.sampleRate;
    juce::String calibrationError;
    if (mic && ! mic->isValid (calibrationError))
    { result.error = "Microphone calibration is invalid: " + calibrationError; return result; }
    if (plant.empty() || std::any_of (plant.begin(), plant.end(), [] (float x) { return ! std::isfinite (x); })
        || ! std::isfinite (path.sampleRate) || path.sampleRate <= 0 || settings.correctionHighHz > path.sampleRate * .5)
    { result.error = "Invalid measured spectrum or correction range."; return result; }
    // Zero padding improves low-bass sampling, not the 4096-tap FIR time resolution.
    // Keep the complete measured waveform and linear FFT for convolution/phase.
    const auto n = fftSizeFor (std::max ({ (size_t) (legacyConditioning ? 4096 : 65536), (size_t) settings.firLength * 4, plant.size() * 2 }));
    result.measuredComplex = spectrum (plant, n, cancel);
    if (result.measuredComplex.empty()) { result.error = "Spectrum analysis cancelled or exceeds capacity."; return result; }
    const auto count = result.measuredComplex.size();
    result.frequenciesHz.resize (count);
    std::vector<double> measuredDb (count);
    for (size_t i = 0; i < count; ++i)
    {
        if ((i & 255U) == 0 && stop (cancel)) return {};
        const auto f = path.sampleRate * i / n; result.frequenciesHz[i] = f;
        const auto correctionDb = mic ? mic->effectiveFrequencyCorrectionDbAt (f) : 0.0;
        // Legacy scalar magnitude is computed in float BEFORE the dB floor and
        // microphone correction. Preserve that ordering, including deep nulls.
        const std::complex<float> original { (float) result.measuredComplex[i].real(), (float) result.measuredComplex[i].imag() };
        measuredDb[i] = 20 * std::log10 (std::max (1.e-9, (double) std::abs (original))) + correctionDb;
        result.measuredComplex[i] *= std::pow (10.0, correctionDb / 20);
    }
    result.measuredSmoothedDb = smoothRoomCorrectionSpectrum (result.frequenciesHz, measuredDb,
        settings.smoothingMode, settings.correctionLowHz, false, cancel, directReference);
    result.designConditionedDb = legacyConditioning
        ? smoothRoomCorrectionSpectrum (result.frequenciesHz, measuredDb, settings.smoothingMode, settings.correctionLowHz, true, cancel, directReference)
        : smoothRoomCorrectionLogSpectrum (result.frequenciesHz, measuredDb, settings.smoothingMode, settings.correctionLowHz, true, cancel, directReference);
    if (stop (cancel) || result.designConditionedDb.size() != count || result.measuredSmoothedDb.size() != count) return {};
    result.targetDb.assign (count, 0); result.requestedFilterDb.assign (count, 0);
    result.boostProtectionDb.assign (count, 0); result.actualFilterDb.assign (count, 0);
    result.predictedDb = measuredDb; result.predictedComplex = result.measuredComplex;
    result.filterComplex.assign (count, { 1, 0 }); result.impulseResponse = { 1.0f };
    result.valid = true;
    return result;
}
std::vector<float> residual (CorrectionDesignResult& analysis, const CorrectionSettings& settings,
    const TargetCurveModel& target, bool includeLrTarget, bool sub, const CorrectionSettings& crossover,
    const Cancel& cancel, const ChannelDspConfig& eq, const std::vector<float>& priorFir = { 1.0f },
    const std::vector<double>* commonPriorBudgetDb = nullptr, bool legacyConditioning = false)
{
    const auto prior = spectrum (priorFir, (int) (analysis.frequenciesHz.size() - 1) * 2, cancel);
    if (prior.empty()) return {};
    const auto eqCoefficients = prepareEq (eq, analysis.sampleRate);
    std::vector<double> magnitudes (analysis.frequenciesHz.size());
    // The broad null guard is consumed only at <=500 Hz. Preserve its full
    // source support but do not calculate unused high-frequency outputs.
    const auto broadEnd = (size_t) (std::upper_bound (analysis.frequenciesHz.begin(), analysis.frequenciesHz.end(), 500.0)
        - analysis.frequenciesHz.begin());
    const auto broad = legacyConditioning
        ? smoothRoomCorrectionSpectrum (analysis.frequenciesHz, analysis.designConditionedDb, FractionalOctaveSmoothingMode::octave3,
            settings.correctionLowHz, false, cancel, true, broadEnd)
        : smoothRoomCorrectionLogSpectrum (analysis.frequenciesHz, analysis.designConditionedDb, FractionalOctaveSmoothingMode::octave3,
            settings.correctionLowHz, false, cancel, false, broadEnd);
    std::vector<double> peakReference;
    if (! legacyConditioning)
    {
        std::vector<double> rawDb (analysis.measuredComplex.size());
        for (size_t i = 0; i < rawDb.size(); ++i) rawDb[i] = db (std::abs (analysis.measuredComplex[i]));
        peakReference = smoothRoomCorrectionLogSpectrum (analysis.frequenciesHz, rawDb,
            FractionalOctaveSmoothingMode::octave48, settings.correctionLowHz, false, cancel, false,
            (size_t) (std::upper_bound (analysis.frequenciesHz.begin(), analysis.frequenciesHz.end(), 1000.0) - analysis.frequenciesHz.begin()));
    }
    if (stop (cancel)) return {};
    for (size_t i = 0; i < magnitudes.size(); ++i)
    {
        if ((i & 255U) == 0 && stop (cancel)) return {};
        const auto f = analysis.frequenciesHz[i];
        const auto requested = target.evaluateDb (std::max (1.0, f), analysis.sampleRate,
            settings.correctionLowHz, settings.correctionHighHz)
            + (includeLrTarget ? db (linkwitzRileyMagnitude (sub ? CrossoverType::lowPass : CrossoverType::highPass,
                    crossover.linkwitzRileyOrder, f, crossover.crossoverFrequencyHz, analysis.sampleRate)) : 0.0);
        auto conditionedDb = analysis.designConditionedDb[i];
        // Resolve bass peaks with a finer estimate without broadening their cuts
        // into neighbouring frequencies. Both endpoints remain above target,
        // or the finer estimate reduces an existing boost; it cannot add boost.
        if (! peakReference.empty() && f < 1000.0)
        {
            const auto peakWeight = f <= 500.0 ? 1.0 : 1.0 - std::log2 (f / 500.0);
            if (peakReference[i] > requested) conditionedDb += peakWeight * (peakReference[i] - conditionedDb);
        }
        auto delta = juce::jlimit (-settings.maximumCutDb, settings.maximumBoostDb,
            requested - conditionedDb);
        // Do not fill narrow low-frequency cancellations even within the boost budget.
        if (delta > 0 && f <= 500 && broad.size() == magnitudes.size())
            delta *= juce::jlimit (0.0, 1.0, (12.0 - (broad[i] - analysis.designConditionedDb[i])) / 6.0);
        const auto bandWeight = weight (f, settings.correctionLowHz, settings.correctionHighHz);
        delta *= bandWeight;
        // The boost budget belongs to the installed EQ + FIR product, not each
        // stage separately. Keep local-only correction outside its curtain.
        if (bandWeight > 0)
        {
            const auto existingDb = commonPriorBudgetDb ? (*commonPriorBudgetDb)[i]
                : db (std::abs (prior[i]) * eqMagnitude (eqCoefficients, f, analysis.sampleRate));
            delta = std::max (-settings.maximumCutDb,
                std::min (delta, (settings.maximumBoostDb - existingDb) * bandWeight));
        }
        analysis.targetDb[i] = requested;
        analysis.requestedFilterDb[i] = delta;
        magnitudes[i] = std::pow (10.0, delta / 20.0);
    }
    if (magnitudes.size() > 1) magnitudes[0] = magnitudes[1];
    return minimumPhase (magnitudes, settings.firLength, cancel);
}
// Phase-independent direct-sound design; the physical forward model remains full IR.
double interpolateDb (const std::vector<double>& frequencies, const std::vector<double>& values, double f)
{
    const auto it = std::lower_bound (frequencies.begin(), frequencies.end(), f);
    if (it == frequencies.begin()) return values.front();
    if (it == frequencies.end()) return values.back();
    const auto i = (size_t) (it - frequencies.begin());
    const auto t = (f - frequencies[i-1]) / (frequencies[i] - frequencies[i-1]);
    return values[i-1] + t * (values[i] - values[i-1]);
}
double highFrequencyWeight (double f)
{
    const auto x = juce::jlimit (0.0, 1.0, std::log2 (std::max (500.0, f) / 500.0) / 2.0);
    return x*x*(3-2*x);
}
bool prepareDirectSound (RoomCorrectionStageResult& r, const RoutingState& routing,
    const Cancel& cancel, const MicrophoneCalibrationState* mic)
{
    for (auto& out : r.outputs)
    {
        out.directSoundFrequenciesHz.clear(); out.directSoundMagnitudeDb.clear();
        if (out.measurement.outputRole != OutputRole::speaker) continue;
        if (out.measurement.acousticTiming.status != AcousticTimingStatus::valid) return false;
        auto direct = analyseRoomCorrectionDirectSound (out.measurement.impulseSamples,
            out.measurement.validatedDirectPeakSample, out.measurement.sampleRate, 6.0, cancel);
        if (! direct.valid) { appendWarning (r, direct.error); return false; }
        appendWarning (r, direct.warning);
        if (out.measurement.acousticTiming.message.isNotEmpty())
            appendWarning (r, out.speakerPosition + juce::String::fromUTF8 (" 직접음 피크 · ") + out.measurement.acousticTiming.message);
        RoomCorrectionSystemResponse cross;
        cross.frequenciesHz = out.crossover.frequenciesHz;
        cross.correctedComplex = out.crossover.filterComplex;
        // Interpolate magnitude rather than complex phase on the sparse direct grid.
        std::vector<double> crossDb; crossDb.reserve (cross.correctedComplex.size());
        for (const auto& value : cross.correctedComplex) crossDb.push_back (db (std::abs (value)));
        const auto& config = routing.outputChannels[(size_t) out.outputIndex];
        for (size_t i=0; i<direct.frequenciesHz.size(); ++i)
        {
            const auto f = direct.frequenciesHz[i];
            direct.magnitudeDb[i] += db (std::abs (correctionEqResponse (config.dsp, f, out.measurement.sampleRate)))
                + interpolateDb (cross.frequenciesHz, crossDb, f) + out.userGainDb
                + (mic ? mic->effectiveFrequencyCorrectionDbAt (f) : 0.0);
        }
        out.directSoundFrequenciesHz = std::move (direct.frequenciesHz);
        out.directSoundMagnitudeDb = smoothRoomCorrectionLogSpectrum (out.directSoundFrequenciesHz,
            direct.magnitudeDb, FractionalOctaveSmoothingMode::octave6, 250.0, false, cancel);
        if (out.directSoundMagnitudeDb.size() != out.directSoundFrequenciesHz.size()) return false;
    }
    return ! stop (cancel);
}
Complex sampleAt (const RoomCorrectionSystemResponse& r, double f)
{
    const auto it = std::lower_bound (r.frequenciesHz.begin(), r.frequenciesHz.end(), f);
    if (it == r.frequenciesHz.begin()) return r.correctedComplex.front();
    if (it == r.frequenciesHz.end()) return r.correctedComplex.back();
    const auto i = (size_t) (it - r.frequenciesHz.begin());
    const auto t = (f - r.frequenciesHz[i - 1]) / (r.frequenciesHz[i] - r.frequenciesHz[i - 1]);
    return r.correctedComplex[i - 1] * (1 - t) + r.correctedComplex[i] * t;
}
bool refresh (RoomCorrectionStageResult& r, const RoutingState& routing, bool renderMix = false)
{
    const auto feeds = resolveRoomCorrectionFeeds (routing, r.feedSettings);
    if (feeds.error.isNotEmpty()) return false;
    r.frequenciesHz.resize (385); r.integratedLfe.assign (385, {}); r.mainAverage.assign (385, {}); r.combined.assign (385, {});
    for (auto& output : r.outputs)
    {
        if (! juce::isPositiveAndBelow (output.outputIndex, (int) routing.outputChannels.size())) return false;
        output.predicted = makeRoomCorrectionSystemResponse (output.measurement, output.composed,
            feeds.outputs[(size_t) output.outputIndex].source, output.mixDelayMs, output.userGainDb, renderMix);
        if (output.predicted.correctedComplex.empty()) return false;
        if (output.inverted) for (auto& x : output.predicted.correctedComplex) x = -x;
    }
    for (size_t i = 0; i < r.frequenciesHz.size(); ++i)
    {
        const auto f = 20.0 * std::pow (1000.0, (double) i / (r.frequenciesHz.size() - 1)); r.frequenciesHz[i] = f;
        for (const auto& out : r.outputs)
        {
            const auto x = sampleAt (out.predicted, f);
            if (out.measurement.outputRole == OutputRole::lfe)
            {
                const auto amount = feeds.outputs[(size_t) out.outputIndex].frontAverage();
                r.integratedLfe[i] += x * amount;
            }
            else if (out.speakerPosition == "FL" || out.speakerPosition == "FR") r.mainAverage[i] += .5 * x;
        }
        r.combined[i] = r.mainAverage[i] + r.integratedLfe[i];
    }
    return true;
}
bool integratedSubAnalysis (const RoomCorrectionStageResult& r, const RoutingState& routing,
    const CorrectionSettings& settings, CorrectionDesignResult& analysis, std::vector<double>& priorBudget,
    const Cancel& cancel, bool directReference, bool legacyConditioning = false)
{
    const auto first = std::find_if (r.outputs.begin(), r.outputs.end(), [] (const auto& x)
        { return x.measurement.outputRole == OutputRole::lfe; });
    if (first == r.outputs.end()) return false;
    analysis = first->composed;
    std::fill (analysis.measuredComplex.begin(), analysis.measuredComplex.end(), Complex {});
    priorBudget.assign (analysis.frequenciesHz.size(), -240.0);
    const auto feeds = resolveRoomCorrectionFeeds (routing, r.feedSettings);
    if (feeds.error.isNotEmpty()) return false;
    bool routed = false;
    for (const auto& out : r.outputs)
    {
        if (out.measurement.outputRole != OutputRole::lfe) continue;
        const auto& config = routing.outputChannels[(size_t) out.outputIndex];
        const auto scale = feeds.outputs[(size_t) out.outputIndex].frontAverage();
        routed |= scale > 0;
        const auto coefficients = prepareEq (config.dsp, analysis.sampleRate);
        RoomCorrectionSystemResponse filterResponse;
        filterResponse.frequenciesHz = out.composed.frequenciesHz;
        filterResponse.correctedComplex = out.composed.filterComplex;
        for (size_t i = 0; i < analysis.frequenciesHz.size(); ++i)
        {
            if ((i & 255U) == 0 && stop (cancel)) return false;
            const auto f = analysis.frequenciesHz[i];
            analysis.measuredComplex[i] += scale * sampleAt (out.predicted, f);
            // One common filter must respect the most restrictive SUB chain's
            // budget; user gains affect the acoustic plant, not the FIR ceiling.
            priorBudget[i] = std::max (priorBudget[i], db (std::abs (sampleAt (filterResponse, f))
                * eqMagnitude (coefficients, f, analysis.sampleRate)));
        }
    }
    if (! routed) return false;
    std::vector<double> magnitudeDb (analysis.frequenciesHz.size());
    for (size_t i = 0; i < magnitudeDb.size(); ++i) magnitudeDb[i] = db (std::abs (analysis.measuredComplex[i]));
    analysis.designConditionedDb = legacyConditioning
        ? smoothRoomCorrectionSpectrum (analysis.frequenciesHz, magnitudeDb, settings.smoothingMode, settings.correctionLowHz, false, cancel, directReference)
        : smoothRoomCorrectionLogSpectrum (analysis.frequenciesHz, magnitudeDb, settings.smoothingMode, settings.correctionLowHz, true, cancel, directReference);
    analysis.measuredSmoothedDb = analysis.designConditionedDb;
    return ! stop (cancel);
}
bool validSettings (const RoomCorrectionStageSettings& s)
{
    const auto valid = [] (const CorrectionSettings& x)
    { return x.firLength >= 256 && x.firLength <= 16384 && std::isfinite (x.maximumBoostDb)
        && x.maximumBoostDb >= 0 && x.maximumBoostDb <= 30 && std::isfinite (x.maximumCutDb)
        && x.maximumCutDb >= 0 && x.maximumCutDb <= 120 && std::isfinite (x.correctionLowHz)
        && std::isfinite (x.correctionHighHz) && x.correctionLowHz > 0 && x.correctionHighHz > x.correctionLowHz
        && x.correctionHighHz <= technicalCorrectionSampleRate * .5
        && std::isfinite (x.stableFdwCycles) && x.stableFdwCycles > 0
        && std::isfinite (x.crossoverFrequencyHz) && x.crossoverFrequencyHz > 0
        && (int) x.smoothingMode >= (int) FractionalOctaveSmoothingMode::off
        && (int) x.smoothingMode <= (int) FractionalOctaveSmoothingMode::octave3; };
    return valid (s.crossover) && valid (s.correction) && s.fullRangeTarget.isValid()
        && std::isfinite (s.targetLevelDb) && std::isfinite (s.crossover.crossoverFrequencyHz)
        && s.crossover.crossoverFrequencyHz >= 20 && s.crossover.crossoverFrequencyHz <= 1000
        && (s.crossover.linkwitzRileyOrder == 2 || s.crossover.linkwitzRileyOrder == 4
            || s.crossover.linkwitzRileyOrder == 6 || s.crossover.linkwitzRileyOrder == 8)
        && std::isfinite (s.alignment.searchRangeMs) && s.alignment.searchRangeMs > 0 && s.alignment.searchRangeMs <= 250
        && std::isfinite (s.alignment.coarseStepMs) && s.alignment.coarseStepMs >= .02
        && std::isfinite (s.alignment.fineStepMs) && s.alignment.fineStepMs >= .005;
}
RoomCorrectionStageResult initialise (const std::vector<MeasurementPath>& paths, const RoutingState& routing,
    const RoomCorrectionStageSettings& settings, const Cancel& cancel, const MicrophoneCalibrationState* mic)
{
    RoomCorrectionStageResult r;
    if (! validSettings (settings) || routing.outputChannels.size() > 16) { r.error = juce::String::fromUTF8 ("출력은 최대 16개입니다. 출력 수와 보정 대역을 확인하세요."); return r; }
    r.plantSignature = stagePlantSignature (routing);
    r.crossoverRecipe = settings.crossover; r.crossoverTargetLevelDb = settings.targetLevelDb;
    if (mic) r.microphoneCalibration = *mic;
    r.alignmentRecipe = settings.alignment;
    r.feedSettings = settings.feeds;
    const auto feeds = resolveRoomCorrectionFeeds (routing, settings.feeds);
    if (feeds.error.isNotEmpty()) { r.error = feeds.error; return r; }
    std::vector<const MeasurementPath*> used;
    int fl = -1, fr = -1;
    for (size_t index = 0; index < routing.outputChannels.size(); ++index)
    {
        if (stop (cancel)) { r.cancelled = true; r.error = "Stage generation cancelled."; return r; }
        const auto& config = routing.outputChannels[index];
        if (config.role != OutputRole::speaker && config.role != OutputRole::lfe) continue;
        auto position = config.speakerPosition;
        if (position == "None" || position == "TR") continue;
        if (position.isEmpty()) position = config.role == OutputRole::lfe ? "SUB" + juce::String ((int) index + 1)
            : config.source == OutputSourceSelect::programBusLeft ? "FL" : config.source == OutputSourceSelect::programBusRight ? "FR" : "";
        if (position == "FL") { if (fl >= 0) { r.error = "Duplicate FL output."; return r; } fl = (int) index; }
        if (position == "FR") { if (fr >= 0) { r.error = "Duplicate FR output."; return r; } fr = (int) index; }
        const MeasurementPath* found = nullptr;
        for (const auto& path : paths) if (path.routingOutputIndex == (int) index
            && path.key.receiver == MeasurementReceiverRole::omnidirectionalMicrophone)
        { if (found != nullptr) { r.error = "Duplicate output measurement."; return r; } found = &path; }
        const auto label = juce::String::fromUTF8 ("출력 ") + juce::String ((int) index + 1) + " " + position + " · ";
        const auto refuse = [&] (const char* text) { r.error = label + juce::String::fromUTF8 (text); return std::move (r); };
        if (! found || found->impulseSamples.empty()) return refuse ("측정 응답이 없습니다. 이 출력을 측정하세요.");
        if (found->outputRole != config.role) return refuse ("출력 역할이 바뀌었습니다. 다시 측정하세요.");
        if (found->sampleRate != technicalCorrectionSampleRate) return refuse ("48 kHz로 다시 측정하세요.");
        if (! isUsableAcousticTiming (found->acousticTiming)
            || ! hasConsistentRelativeDelay (found->acousticTiming, found->sampleRate)
            || (config.role == OutputRole::speaker && found->acousticTiming.status != AcousticTimingStatus::valid))
            return refuse ("FL 기준 타이밍을 확인하고 다시 측정하세요.");
        if (found->impulseSamples.size() > 262144) return refuse ("응답 길이를 262144 샘플 이하로 줄이세요.");
        if (! std::isfinite (config.dsp.gainDb) || std::abs (config.dsp.gainDb) > 120)
            return refuse ("출력 게인을 확인하세요.");
        if (feeds.outputs[index].source == OutputSourceSelect::off) return refuse ("재생 구성에서 입력 배정을 확인하세요.");
        if (! used.empty() && (! responseCalibrationMatches (used.front()->responseCalibrationIdentity, found->responseCalibrationIdentity)
            || used.front()->physicalMicChannel != found->physicalMicChannel))
            return refuse ("같은 마이크 입력과 스피커 보정으로 다시 측정하세요.");
        used.push_back (found);
        RoomCorrectionStageOutput output; output.measurement = *found; output.speakerPosition = position;
        output.outputIndex = (int) index; output.userGainDb = config.dsp.gainDb;
        std::vector<float> prepared; juce::String error;
        if (! prepareCorrectionInput (*found, prepared, error)) { r.error = label + error; return r; }
        const auto plant = applyCorrectionEq (prepared, config.dsp, found->sampleRate);
        auto analysisSettings = settings.correction;
        analysisSettings.firLength = std::max (settings.crossover.firLength, settings.correction.firLength);
        output.composed = analyse (plant, *found, analysisSettings, cancel, mic, settings.useDirectSmoothingReference, settings.useLegacyDesignConditioning);
        if (! output.composed.valid || ! installDiagnostics (output.composed, { 1.0f }, cancel))
        { r.error = output.composed.error.isNotEmpty() ? output.composed.error : "Measurement analysis failed."; r.cancelled = stop (cancel); return r; }
        r.outputs.push_back (std::move (output));
    }
    if (fl < 0 || fr < 0) { r.error = juce::String::fromUTF8 ("먼저 FL·FR을 배정하고 측정하세요."); return r; }
    for (const auto& output : r.outputs) if (output.measurement.acousticTiming.referenceOutputIndex != fl)
    { r.error = output.speakerPosition + juce::String::fromUTF8 ("의 기준이 다릅니다. 같은 FL 기준으로 다시 측정하세요."); return r; }
    appendWarning (r, roomCorrectionSweepReview (used));
    r.valid = refresh (r, routing); if (! r.valid) r.error = "Could not build common-timing responses.";
    return r;
}
void inspectBoost (RoomCorrectionStageResult& r, const RoutingState& routing, double budget)
{
    for (auto& out : r.outputs)
    {
        const auto& dsp = routing.outputChannels[(size_t) out.outputIndex].dsp;
        out.maximumCombinedBoostDb = roomCorrectionPeakDb (out.composed, dsp);
        out.boostBudgetExceededDb = std::max (0.0, out.maximumCombinedBoostDb - budget);
        if (out.boostBudgetExceededDb > .05)
            appendWarning (r, juce::String::fromUTF8 ("출력 ") + juce::String (out.outputIndex + 1)
                + juce::String::fromUTF8 ("의 PEQ와 FIR 합산 증폭이 한도보다 ") + juce::String (out.boostBudgetExceededDb, 2)
                + juce::String::fromUTF8 (" dB 높습니다. 적용 전에 출력 EQ와 필터 응답을 확인하세요."));
    }
}
void failure (RoomCorrectionStageResult& r, const Cancel& cancel, const juce::String& error)
{ r.valid = false; r.cancelled = stop (cancel); r.error = r.cancelled ? "Stage generation cancelled." : error; }

struct DelayChoice { double delay = 0, score = std::numeric_limits<double>::infinity(); bool inverted = false; };
DelayChoice matchSub (const std::vector<Complex>& sum, const std::vector<Complex>& sub,
    const std::vector<double>& frequencies, const RoomCorrectionAlignmentSettings& settings, const Cancel& cancel)
{
    const auto evaluate = [&] (double delay, bool invert)
    {
        std::vector<double> errors (frequencies.size());
        for (size_t i = 0; i < errors.size(); ++i)
        {
            const auto x = sub[i] * (invert ? -1.0 : 1.0) * std::polar (1.0, -twoPi * frequencies[i] * delay * .001);
            errors[i] = db (std::abs (sum[i]) + std::abs (x)) - db (std::abs (sum[i] + x));
        }
        double score = 0;
        for (size_t i = 0; i < errors.size(); ++i)
        {
            double smooth = 0; int count = 0;
            for (int j = std::max (0, (int) i - 4); j <= std::min ((int) errors.size() - 1, (int) i + 4); ++j) { smooth += errors[(size_t) j]; ++count; }
            score += std::pow (smooth / count, 2);
        }
        return score / errors.size();
    };
    std::vector<DelayChoice> coarse;
    for (int polarity = 0; polarity < 2; ++polarity)
        for (double d = -settings.searchRangeMs; d <= settings.searchRangeMs + 1.e-9; d += settings.coarseStepMs)
        { if (stop (cancel)) return {}; coarse.push_back ({ d, evaluate (d, polarity != 0), polarity != 0 }); }
    const auto less = [] (const DelayChoice& a, const DelayChoice& b)
    { if (std::abs (a.score - b.score) > 1.e-9) return a.score < b.score; return std::abs (a.delay) < std::abs (b.delay); };
    std::sort (coarse.begin(), coarse.end(), less); DelayChoice best = coarse.front();
    std::vector<DelayChoice> seeds;
    for (const auto& candidate : coarse)
    {
        bool nearby = false; for (const auto& seed : seeds) nearby |= seed.inverted == candidate.inverted && std::abs (seed.delay - candidate.delay) < 1.0;
        if (! nearby) seeds.push_back (candidate); if (seeds.size() == 4) break;
    }
    for (const auto& seed : seeds)
        for (double d = std::max (-settings.searchRangeMs, seed.delay - settings.coarseStepMs);
             d <= std::min (settings.searchRangeMs, seed.delay + settings.coarseStepMs) + 1.e-9; d += settings.fineStepMs)
        { if (stop (cancel)) return {}; const DelayChoice candidate { d, evaluate (d, seed.inverted), seed.inverted }; if (less (candidate, best)) best = candidate; }
    return best;
}
} // namespace

CorrectionDesignResult rebuildRoomCorrectionStageDiagnostics (
    const std::vector<float>& preparedMeasurement, double sampleRate,
    const CorrectionSettings& settings, const TargetCurveModel& target,
    double appliedDelayMs, const std::vector<float>& storedFilter,
    const MicrophoneCalibrationState* mic)
{
    CorrectionDesignResult result;
    if (storedFilter.empty() || storedFilter.size() > 65536
        || std::any_of (storedFilter.begin(), storedFilter.end(), [] (float x) { return ! std::isfinite (x); })
        || ! std::isfinite (appliedDelayMs) || appliedDelayMs < 0 || ! target.isValid())
    { result.error = "Invalid composed preset FIR or timing."; return result; }
    RoomCorrectionStageSettings validation; validation.correction = settings;
    if (! validSettings (validation) || sampleRate != technicalCorrectionSampleRate)
    { result.error = "Invalid composed preset analysis settings."; return result; }
    auto analysisSettings = settings;
    // A complete composed FIR can exceed either stage's length. The plot FFT
    // must fit all saved coefficients, including short-IR/long-filter presets.
    analysisSettings.firLength = std::max (settings.firLength, (int) ((storedFilter.size() + 3) / 4));
    MeasurementPath path; path.sampleRate = sampleRate;
    result = analyse (preparedMeasurement, path, analysisSettings, {}, mic, false);
    if (! installDiagnostics (result, storedFilter, {}))
    { result.valid = false; result.error = "Could not reconstruct the complete stored FIR response."; return result; }
    for (size_t i = 0; i < result.frequenciesHz.size(); ++i)
    {
        const auto f = result.frequenciesHz[i];
        result.targetDb[i] = target.evaluateDb (std::max (1.0, f), sampleRate,
            settings.correctionLowHz, settings.correctionHighHz);
        result.predictedComplex[i] *= std::polar (1.0, -twoPi * f * appliedDelayMs * .001);
        // Retain the existing preset diagnostic floor, and represent the stored
        // FIR itself rather than an unused newly designed replacement.
        result.actualFilterDb[i] = 20 * std::log10 (std::max (1.e-9, std::abs (result.filterComplex[i])));
        result.predictedDb[i] = 20 * std::log10 (std::max (1.e-9, std::abs (result.predictedComplex[i])));
        result.requestedFilterDb[i] = result.actualFilterDb[i];
    }
    result.referenceLevelDb = target.targetLevelDb;
    return result;
}

bool RoomCorrectionStageResult::matchesIntegration (const RoomCorrectionStageSettings& s) const noexcept
{
    return crossoverRecipe.correctionLowHz == s.crossover.correctionLowHz
        && crossoverRecipe.correctionHighHz == s.crossover.correctionHighHz
        && alignmentRecipe == s.alignment && feedSettings == s.feeds;
}

RoomCorrectionStageResult designRoomCorrectionSubIntegration (const std::vector<MeasurementPath>& paths,
    const RoutingState& routing, const RoomCorrectionStageSettings& settings, const Cancel& cancel,
    const MicrophoneCalibrationState* mic)
{
    auto r = initialise (paths, routing, settings, cancel, mic); if (! r.valid) return r;
    std::vector<size_t> subs; for (size_t i = 0; i < r.outputs.size(); ++i) if (r.outputs[i].measurement.outputRole == OutputRole::lfe) subs.push_back (i);
    if (subs.empty()) { failure (r, cancel, juce::String::fromUTF8 ("SUB를 하나 이상 배정하고 측정하세요.")); return r; }
    const auto feeds = resolveRoomCorrectionFeeds (routing, r.feedSettings);
    if (feeds.error.isNotEmpty()) { failure (r, cancel, feeds.error); return r; }
    std::vector<double> frequencies (193); std::vector<Complex> sum (193), next (193);
    for (size_t i = 0; i < frequencies.size(); ++i) frequencies[i] = settings.crossover.correctionLowHz * std::pow (settings.crossover.correctionHighHz / settings.crossover.correctionLowHz, (double) i / 192);
    for (size_t s = 0; s < subs.size(); ++s)
    {
        auto& output = r.outputs[subs[s]];
        const auto weight = feeds.outputs[(size_t) output.outputIndex].frontAverage();
        for (size_t i = 0; i < next.size(); ++i) next[i] = weight * sampleAt (output.predicted, frequencies[i]);
        const auto choice = s == 0 ? DelayChoice { 0, 0, false } : matchSub (sum, next, frequencies, settings.alignment, cancel);
        if (stop (cancel)) { failure (r, cancel, {}); return r; }
        output.mixDelayMs = choice.delay; output.inverted = choice.inverted;
        for (size_t i = 0; i < sum.size(); ++i) sum[i] += next[i] * (choice.inverted ? -1.0 : 1.0) * std::polar (1.0, -twoPi * frequencies[i] * choice.delay * .001);
        if (std::abs (choice.delay) >= settings.alignment.searchRangeMs - settings.alignment.fineStepMs)
            appendWarning (r, juce::String::fromUTF8 ("SUB 지연이 탐색 한계에 닿았습니다. 범위를 넓혀 확인하세요."));
    }
    double minimum = 0; for (auto i : subs) minimum = std::min (minimum, r.outputs[i].mixDelayMs);
    for (auto i : subs) r.outputs[i].mixDelayMs -= minimum;
    r.valid = refresh (r, routing, true); return r;
}

RoomCorrectionStageResult designRoomCorrectionCrossover (const std::vector<MeasurementPath>& paths,
    const RoutingState& routing, const RoomCorrectionStageSettings& settings, const Cancel& cancel,
    const MicrophoneCalibrationState* mic, const RoomCorrectionStageResult* integratedSubs)
{
    auto r = initialise (paths, routing, settings, cancel, mic); if (! r.valid) return r;
    if (integratedSubs && (integratedSubs->plantSignature != r.plantSignature
        || integratedSubs->microphoneCalibration != r.microphoneCalibration))
    { failure (r, cancel, juce::String::fromUTF8 ("SUB의 배정, 게인, EQ 또는 보정이 바뀌었습니다. SUB 통합을 다시 실행하세요.")); return r; }
    if (integratedSubs && ! integratedSubs->valid) { failure (r, cancel, "The saved SUB integration is invalid."); return r; }
    if (integratedSubs && ! integratedSubs->matchesIntegration (settings))
    { failure (r, cancel, juce::String::fromUTF8 ("저역 전달, 통합 대역 또는 지연 탐색 설정이 바뀌었습니다. SUB 통합을 다시 실행하세요.")); return r; }
    const auto arrivalMs = [] (const MeasurementPath& path)
    { return path.acousticTiming.relativeDelaySamples * 1000.0 / path.sampleRate; };
    double latestSpeaker = -std::numeric_limits<double>::infinity(); bool hasSub = false;
    for (auto& out : r.outputs)
    {
        const bool sub = out.measurement.outputRole == OutputRole::lfe; hasSub |= sub;
        if (! sub) latestSpeaker = std::max (latestSpeaker, arrivalMs (out.measurement));
        else if (integratedSubs)
        {
            const auto saved = std::find_if (integratedSubs->outputs.begin(), integratedSubs->outputs.end(), [&] (const auto& x) { return x.outputIndex == out.outputIndex; });
            if (saved == integratedSubs->outputs.end() || saved->measurement.analysisRevision != out.measurement.analysisRevision
                || saved->userGainDb != out.userGainDb || saved->measurement.capturedUtc != out.measurement.capturedUtc)
            { failure (r, cancel, "SUB measurements or gains changed; regenerate SUB integration."); return r; }
            out.mixDelayMs = saved->mixDelayMs; out.inverted = saved->inverted;
        }
    }
    for (auto& out : r.outputs) if (out.measurement.outputRole == OutputRole::speaker)
        out.mixDelayMs = latestSpeaker - arrivalMs (out.measurement);
    r.commonSpeakerDelayMs = latestSpeaker;
    if (! refresh (r, routing)) { failure (r, cancel, "Integrated input prediction failed."); return r; }
    std::vector<float> commonSubRoom;
    if (hasSub)
    {
        CorrectionDesignResult group; std::vector<double> budget;
        if (! integratedSubAnalysis (r, routing, settings.crossover, group, budget, cancel, settings.useDirectSmoothingReference, settings.useLegacyDesignConditioning))
        { failure (r, cancel, "The integrated SUB group has no usable L/R response."); return r; }
        auto target = TargetCurveModel::makeFlat(); target.targetLevelDb = settings.targetLevelDb;
        commonSubRoom = residual (group, settings.crossover, target, false, true, settings.crossover,
            cancel, ChannelDspConfig {}, { 1.0f }, &budget, settings.useLegacyDesignConditioning);
        if (commonSubRoom.empty()) { failure (r, cancel, "Integrated SUB correction failed."); return r; }
    }
    for (auto& out : r.outputs)
    {
        const bool sub = out.measurement.outputRole == OutputRole::lfe;
        auto analysis = out.composed;
        auto target = TargetCurveModel::makeFlat(); target.targetLevelDb = settings.targetLevelDb - out.userGainDb;
        const auto room = ! hasSub ? std::vector<float> { 1.0f } : sub ? commonSubRoom
            : residual (analysis, settings.crossover, target, false, false, settings.crossover, cancel,
                routing.outputChannels[(size_t) out.outputIndex].dsp, { 1.0f }, nullptr, settings.useLegacyDesignConditioning);
        const auto branch = hasSub ? lrImpulse (sub, settings.crossover, out.measurement.sampleRate) : std::vector<float> { 1.0f };
        double totalEnergy = 0, tailEnergy = 0;
        for (size_t i = 0; i < branch.size(); ++i)
        { const auto e = (double) branch[i] * branch[i]; totalEnergy += e; if (branch.size() > 1 && i >= branch.size() * 7 / 8) tailEnergy += e; }
        out.crossoverTailEnergyFraction = tailEnergy / std::max (1.e-30, totalEnergy);
        if (out.crossoverTailEnergyFraction > 1.e-5)
            appendWarning (r, juce::String::fromUTF8 ("출력 ") + juce::String (out.outputIndex + 1)
                + juce::String::fromUTF8 ("의 LR 필터 끝에 에너지가 남았습니다 (")
                + juce::String (out.crossoverTailEnergyFraction * 100.0, 4) + juce::String::fromUTF8 ("%). 실제 응답을 확인하세요."));
        const auto fir = convolve (room, branch, cancel);
        if (! installDiagnostics (analysis, fir, cancel)) { failure (r, cancel, "Crossover FIR generation failed."); return r; }
        out.crossover = std::move (analysis); out.composed = out.crossover;
    }
    if (! refresh (r, routing)) { failure (r, cancel, "Crossover prediction failed."); return r; }
    if (hasSub && settings.alignSubwoofers)
    {
        std::vector<RoomCorrectionSystemResponse> inputs;
        for (const auto& out : r.outputs) if (out.speakerPosition == "FL" || out.speakerPosition == "FR")
        { auto response = out.predicted; response.source = out.speakerPosition == "FL" ? OutputSourceSelect::programBusLeft : OutputSourceSelect::programBusRight; inputs.push_back (std::move (response)); }
        const auto feeds = resolveRoomCorrectionFeeds (routing, r.feedSettings);
        // Keep Both on the original grid, but do not average away one-sided cancellations.
        std::array<RoomCorrectionSystemResponse, 3> groups;
        for (const auto& out : r.outputs) if (out.measurement.outputRole == OutputRole::lfe)
        {
            const auto& feed = feeds.outputs[(size_t) out.outputIndex];
            const auto mask = outputSourceInputMask (feed.source) & 3U;
            if (mask == 0) continue;
            auto& group = groups[mask - 1];
            if (group.frequenciesHz.empty())
            {
                group.source = (OutputSourceSelect) mask;
                group.isSubwoofer = true;
                group.frequenciesHz = r.outputs.front().predicted.frequenciesHz;
                group.correctedComplex.assign (group.frequenciesHz.size(), {});
            }
            for (size_t i = 0; i < group.frequenciesHz.size(); ++i)
                group.correctedComplex[i] += feed.bassGain * sampleAt (out.predicted, group.frequenciesHz[i]);
        }
        for (auto& group : groups) if (group.isSubwoofer) inputs.push_back (std::move (group));
        const auto alignment = alignRoomCorrectionSystem (inputs, settings.crossover.crossoverFrequencyHz, settings.targetLevelDb, settings.alignment, cancel);
        if (! alignment.valid) { failure (r, cancel, alignment.error); return r; }
        const auto mainAddition = std::max (0.0, -alignment.relativeSubDelayMs);
        r.commonSpeakerDelayMs += mainAddition;
        for (auto& out : r.outputs)
        {
            if (out.measurement.outputRole == OutputRole::speaker) out.mixDelayMs += mainAddition;
            else { out.mixDelayMs += std::max (0.0, alignment.relativeSubDelayMs); out.inverted ^= alignment.invertSubwoofer; }
        }
        appendWarning (r, alignment.warning);
    }
    for (const auto& out : r.outputs) if (! std::isfinite (out.mixDelayMs) || out.mixDelayMs < 0 || out.mixDelayMs > 999.0)
    { failure (r, cancel, juce::String::fromUTF8 ("필요한 정렬 지연이 출력 지연 한도를 넘습니다. 측정 타이밍과 지연 탐색 범위를 확인하세요.")); return r; }
    inspectBoost (r, routing, settings.crossover.maximumBoostDb);
    r.hasCrossover = true;
    r.valid = refresh (r, routing, true); return r;
}

RoomCorrectionStageResult designRoomCorrectionFullCorrection (const RoomCorrectionStageResult& crossover,
    const RoutingState& routing, const RoomCorrectionStageSettings& settings, const Cancel& cancel,
    const MicrophoneCalibrationState* mic)
{
    auto r = crossover;
    if (! crossover.valid || ! crossover.hasCrossover || ! validSettings (settings)
        || crossover.plantSignature != stagePlantSignature (routing)
        || crossover.crossoverRecipe != settings.crossover
        || ! crossover.matchesIntegration (settings)
        || crossover.crossoverTargetLevelDb != settings.targetLevelDb
        || crossover.microphoneCalibration != (mic ? *mic : MicrophoneCalibrationState {})) { failure (r, cancel, juce::String::fromUTF8 ("크로스오버를 먼저 생성하세요.")); return r; }
    // A previously completed result still carries its crossover stage. Always
    // rebuild this plant, so regenerating full correction never stacks it twice.
    for (auto& out : r.outputs) { out.composed = out.crossover; out.directSoundFrequenciesHz.clear(); out.directSoundMagnitudeDb.clear(); }
    if (! refresh (r, routing)) { failure (r, cancel, "Crossover plant is unavailable."); return r; }
    const auto hasSub = std::any_of (r.outputs.begin(), r.outputs.end(), [] (const auto& x)
        { return x.measurement.outputRole == OutputRole::lfe; });
    const bool directHigh = settings.useCommonDirectSoundHighFrequency && settings.correction.correctionHighHz > 500.0;
    r.commonHighFrequencyFilter.clear(); r.prediction.reset();
    if (directHigh && ! prepareDirectSound (r, routing, cancel, mic))
    { failure (r, cancel, juce::String::fromUTF8 ("모든 메인 스피커의 직접음 시점이 필요합니다. 타이밍을 확인하고 다시 측정하세요.")); return r; }
    const int commonLength = std::min (512, settings.correction.firLength / 4);
    std::vector<float> commonSubCorrection;
    if (hasSub)
    {
        CorrectionDesignResult group; std::vector<double> budget;
        if (! integratedSubAnalysis (r, routing, settings.correction, group, budget, cancel, settings.useDirectSmoothingReference, settings.useLegacyDesignConditioning))
        { failure (r, cancel, "The crossover SUB group has no usable L/R response."); return r; }
        commonSubCorrection = residual (group, settings.correction, settings.fullRangeTarget, true, true,
            settings.crossover, cancel, ChannelDspConfig {}, { 1.0f }, &budget, settings.useLegacyDesignConditioning);
        if (commonSubCorrection.empty()) { failure (r, cancel, "Integrated SUB full correction failed."); return r; }
    }
    for (auto& out : r.outputs)
    {
        if (stop (cancel)) { failure (r, cancel, {}); return r; }
        if (! juce::isPositiveAndBelow (out.outputIndex, (int) routing.outputChannels.size())
            || routing.outputChannels[(size_t) out.outputIndex].dsp.gainDb != out.userGainDb)
        { failure (r, cancel, "Output routing or user gain changed after crossover generation."); return r; }
        std::vector<float> prepared; juce::String error;
        if (! prepareCorrectionInput (out.measurement, prepared, error)) { failure (r, cancel, error); return r; }
        auto plant = applyCorrectionEq (prepared, routing.outputChannels[(size_t) out.outputIndex].dsp, out.measurement.sampleRate);
        const auto crossoverPlant = convolve (plant, out.crossover.impulseResponse, cancel);
        auto analysis = analyse (crossoverPlant, out.measurement, settings.correction, cancel, mic, settings.useDirectSmoothingReference, settings.useLegacyDesignConditioning);
        if (! analysis.valid) { failure (r, cancel, analysis.error); return r; }
        auto target = settings.fullRangeTarget; target.targetLevelDb -= out.userGainDb;
        auto correction = out.measurement.outputRole == OutputRole::lfe ? commonSubCorrection
            : residual (analysis, settings.correction, target, hasSub, false, settings.crossover, cancel,
                routing.outputChannels[(size_t) out.outputIndex].dsp, out.crossover.impulseResponse, nullptr, settings.useLegacyDesignConditioning);
        if (directHigh && out.measurement.outputRole == OutputRole::speaker)
        {
            std::vector<double> lowMagnitude (analysis.frequenciesHz.size());
            for (size_t i=0; i<lowMagnitude.size(); ++i)
                lowMagnitude[i] = std::pow (10.0, analysis.requestedFilterDb[i]
                    * (1.0 - highFrequencyWeight (analysis.frequenciesHz[i])) / 20.0);
            correction = minimumPhase (lowMagnitude, settings.correction.firLength - commonLength + 1, cancel);
        }
        if (! installDiagnostics (analysis, correction, cancel)) { failure (r, cancel, "Full correction FIR generation failed."); return r; }
        out.correction = std::move (analysis);
        const auto finalFir = convolve (out.crossover.impulseResponse, correction, cancel);
        auto analysisSettings = settings.correction;
        analysisSettings.firLength = std::max (settings.crossover.firLength, settings.correction.firLength);
        auto composed = analyse (plant, out.measurement, analysisSettings, cancel, mic, settings.useDirectSmoothingReference, settings.useLegacyDesignConditioning);
        if (! installDiagnostics (composed, finalFir, cancel)) { failure (r, cancel, "Exact FIR composition failed."); return r; }
        out.composed = std::move (composed);
    }
    if (directHigh)
    {
        constexpr int n = 65536;
        std::vector<double> magnitude (n/2+1, 1.0);
        std::vector<std::vector<Complex>> prior;
        for (const auto& out : r.outputs)
            prior.push_back (spectrum (out.composed.impulseResponse, n, cancel));
        for (size_t i=0; i<magnitude.size(); ++i)
        {
            if ((i & 255U) == 0 && stop (cancel)) { failure (r, cancel, {}); return r; }
            const double f = 48000.0*i/n;
            double sum=0, budget=-240; int count=0;
            for (size_t j=0; j<r.outputs.size(); ++j)
            {
                const auto& out=r.outputs[j]; if (out.directSoundMagnitudeDb.empty()) continue;
                if (prior[j].empty()) { failure (r, cancel, "Common HF spectrum capacity exceeded."); return r; }
                sum += interpolateDb (out.directSoundFrequenciesHz, out.directSoundMagnitudeDb, f); ++count;
                budget = std::max (budget, db (std::abs (prior[j][i] * correctionEqResponse (
                    routing.outputChannels[(size_t)out.outputIndex].dsp, f, 48000.0))));
            }
            if (! count) { failure (r, cancel, "No main speaker for common HF correction."); return r; }
            const auto target = settings.fullRangeTarget.evaluateDb (std::max (1.0,f), 48000.0,
                settings.correction.correctionLowHz, settings.correction.correctionHighHz)
                + (hasSub ? db (linkwitzRileyMagnitude (CrossoverType::highPass, settings.crossover.linkwitzRileyOrder,
                    f, settings.crossover.crossoverFrequencyHz, 48000.0)) : 0.0);
            const auto w = highFrequencyWeight (f) * weight (f, settings.correction.correctionLowHz, settings.correction.correctionHighHz);
            const auto delta = juce::jlimit (-settings.correction.maximumCutDb, settings.correction.maximumBoostDb, target - sum/count);
            const auto bounded = std::max (-settings.correction.maximumCutDb, std::min (delta, settings.correction.maximumBoostDb-budget));
            magnitude[i] = std::pow (10.0, w * bounded / 20.0);
        }
        r.commonHighFrequencyFilter = minimumPhase (magnitude, commonLength, cancel);
        for (auto& out : r.outputs) if (out.measurement.outputRole == OutputRole::speaker)
        {
            const auto correction = convolve (out.correction.impulseResponse, r.commonHighFrequencyFilter, cancel);
            const auto composed = convolve (out.crossover.impulseResponse, correction, cancel);
            if (! installDiagnostics (out.correction, correction, cancel) || ! installDiagnostics (out.composed, composed, cancel))
            { failure (r, cancel, "Common direct-sound HF composition failed."); return r; }
        }
        appendWarning (r, juce::String::fromUTF8 ("스피커 공통 고역은 직접음 6주기를 1/6옥타브로 평활해 설계했습니다. 전환 대역 500~2000 Hz."));
    }
    inspectBoost (r, routing, settings.correction.maximumBoostDb);
    if (! settings.useLegacyDesignConditioning) appendWarning (r, juce::String::fromUTF8 ("메인과 SUB에 공통 평활 대역을 사용하고 저역 피크를 세밀하게 줄였습니다."));
    appendWarning (r, juce::String::fromUTF8 ("크로스오버 지연과 극성을 유지합니다. 적용 전 합산 응답을 확인하세요."));
    r.valid = refresh (r, routing, true); return r;
}
} // namespace xtc::measurements
