#include "Measurements/RoomCorrectionPrediction.h"
#include "Measurements/RoomCorrectionStages.h"
#include "Routing/CorrectionEq.h"
#include "Spatialization/FftPlanCache.h"
#include "Spatialization/Scene.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>

namespace xtc::measurements
{
namespace
{
using Complex = std::complex<float>;
using Cancel = std::function<bool()>;
constexpr size_t maximumSamples = 1U << 20;
constexpr size_t maximumPeqTail = 480000;
constexpr double fs = 48000.0;
bool stopped (const Cancel& cancel) { return cancel && cancel(); }
bool finite (const std::vector<float>& signal)
{ return std::all_of (signal.begin(), signal.end(), [] (float x) { return std::isfinite (x); }); }
int orderFor (size_t length)
{ int order = 1; while (((size_t) 1 << order) < length && order < 20) ++order; return order; }
std::vector<float> convolve (const std::vector<float>& a, const std::vector<float>& b,
                            const Cancel& cancel, juce::String& error)
{
    if (a.empty() || b.empty() || a.size() + b.size() - 1 > maximumSamples)
    { error = "Prediction linear convolution exceeds the 1048576-sample capacity."; return {}; }
    const auto length = a.size() + b.size() - 1;
    if (b.size() == 1)
    {
        auto result = a;
        for (auto& x : result) x *= b[0];
        if (! finite (result)) { error = "Prediction convolution became nonfinite."; return {}; }
        return result;
    }
    if (stopped (cancel)) { error = "Prediction cancelled."; return {}; }
    const auto order = orderFor (length); const auto n = (size_t) 1 << order;
    std::vector<Complex> time (n), left (n), right (n);
    for (size_t i = 0; i < a.size(); ++i) time[i] = { a[i], 0 };
    const xtc::spatial::FftPlanCache::Lease fftPlan (order);
    const auto& fft = fftPlan.fft();
    fft.perform (time.data(), left.data(), false);
    if (stopped (cancel)) { error = "Prediction cancelled."; return {}; }
    std::fill (time.begin(), time.end(), Complex {});
    for (size_t i = 0; i < b.size(); ++i) time[i] = { b[i], 0 };
    fft.perform (time.data(), right.data(), false);
    for (size_t i = 0; i < n; ++i) left[i] *= right[i];
    fft.perform (left.data(), time.data(), true);
    if (stopped (cancel)) { error = "Prediction cancelled."; return {}; }
    std::vector<float> result (length);
    for (size_t i = 0; i < length; ++i) result[i] = time[i].real();
    if (! finite (result)) { error = "Prediction convolution became nonfinite."; return {}; }
    return result;
}

std::vector<float> outputDsp (const std::vector<float>& raw, const ChannelDspConfig& dsp,
                             const Cancel& cancel, juce::String& error)
{
    if (! std::isfinite (dsp.gainDb) || ! std::isfinite (dsp.delayMs)
        || dsp.peqBands.size() > maximumPeqBandCount)
    { error = "Prediction received invalid output gain, delay or PEQ capacity."; return {}; }
    const auto gain = juce::Decibels::decibelsToGain ((float) std::clamp (dsp.gainDb, -120.0, 24.0));
    // Match MonoDspChain's float delay after its double clamp. A linear delay is
    // intentionally NOT used for acoustic origin registration below.
    const auto delay = (float) std::clamp (dsp.delayMs * fs / 1000.0, 0.0, 47999.0);
    const auto integer = (size_t) std::floor (delay); const auto fraction = delay - (float) integer;
    const auto length = raw.size() + integer + (fraction > 0 ? 1U : 0U);
    if (length > maximumSamples) { error = "Prediction Mix delay exceeds sample capacity."; return {}; }
    std::vector<float> result (length, 0);
    for (size_t i = 0; i < length; ++i)
    {
        if ((i & 4095U) == 0 && stopped (cancel)) { error = "Prediction cancelled."; return {}; }
        const auto source = (long long) i - (long long) integer;
        const auto value1 = source >= 0 && source < (long long) raw.size() ? raw[(size_t) source] * gain : 0.0f;
        const auto value2 = source > 0 && source <= (long long) raw.size() ? raw[(size_t) source - 1] * gain : 0.0f;
        result[i] = fraction > 0 ? value1 + fraction * (value2 - value1) : value1;
    }
    std::vector<std::unique_ptr<juce::dsp::IIR::Filter<float>>> filters;
    for (const auto& band : dsp.peqBands)
        if (band.enabled)
        {
            if (! std::isfinite (band.frequencyHz) || ! std::isfinite (band.gainDb) || ! std::isfinite (band.q))
            { error = "Prediction received nonfinite PEQ parameters."; return {}; }
            auto filter = std::make_unique<juce::dsp::IIR::Filter<float>>();
            filter->coefficients = correctionEqCoefficients (fs, band); filter->reset(); filters.push_back (std::move (filter));
        }
    if (filters.empty()) return result;
    const auto process = [&] (float sample)
    { for (auto& filter : filters) sample = filter->processSample (sample); return sample; };
    double energy = 0, peak = 0;
    for (size_t i = 0; i < result.size(); ++i)
    {
        if ((i & 1023U) == 0 && stopped (cancel)) { error = "Prediction cancelled."; return {}; }
        const auto x = result[i] = process (result[i]);
        if (! std::isfinite (x)) { error = "Prediction PEQ became nonfinite."; return {}; }
        energy += (double) x * x; peak = std::max (peak, std::abs ((double) x));
    }
    // Keep the entire raw IR and explicitly grow the IIR response. Requiring two
    // quiet 4096-sample blocks avoids clipping a low-frequency ringing tail.
    constexpr size_t block = 4096;
    int quietBlocks = 0;
    for (size_t tail = 0; tail < maximumPeqTail && result.size() + block <= maximumSamples; tail += block)
    {
        if (stopped (cancel)) { error = "Prediction cancelled."; return {}; }
        double blockEnergy = 0, blockPeak = 0;
        for (size_t i = 0; i < block; ++i)
        {
            const auto x = process (0);
            if (! std::isfinite (x)) { error = "Prediction PEQ tail became nonfinite."; return {}; }
            result.push_back (x); blockEnergy += (double) x * x;
            blockPeak = std::max (blockPeak, std::abs ((double) x));
        }
        energy += blockEnergy; peak = std::max (peak, blockPeak);
        const bool quiet = blockPeak <= std::max (1.e-30, peak * 1.e-7)
            && blockEnergy <= std::max (1.e-60, energy * 1.e-12);
        quietBlocks = quiet ? quietBlocks + 1 : 0;
        if (quietBlocks >= 2) return result;
    }
    error = juce::String::fromUTF8 ("출력 PEQ의 울림이 너무 길어 예측할 수 없습니다. PEQ의 Q를 낮추세요.");
    return {};
}

std::vector<float> acousticFraction (double fraction, juce::String& error)
{
    std::vector<float> kernel ((size_t) acousticSincRadius * 2 + 1);
    double sum = 0; const auto pi = juce::MathConstants<double>::pi;
    for (int i = -acousticSincRadius; i <= acousticSincRadius; ++i)
    {
        const auto x = i - fraction;
        const auto sinc = std::abs (x) < 1.e-12 ? 1.0 : std::sin (pi * x) / (pi * x);
        const auto u = x / (acousticSincRadius + 1.0);
        const auto window = std::abs (u) >= 1 ? 0.0 : .42 + .5 * std::cos (pi * u) + .08 * std::cos (2 * pi * u);
        kernel[(size_t) (i + acousticSincRadius)] = (float) (sinc * window); sum += sinc * window;
    }
    if (! std::isfinite (sum) || std::abs (sum) < .5) { error = "Acoustic origin interpolation is invalid."; return {}; }
    // Unity-DC interpolation-kernel normalisation, never measurement peak/level
    // normalisation. Validate the actual float taps against an ideal delay.
    for (auto& x : kernel) x = (float) (x / sum);
    for (int bin = 0; bin <= 256; ++bin)
    {
        const auto frequency = 20000.0 * bin / 256;
        const auto omega = 2 * pi * frequency / fs;
        std::complex<double> actual {};
        for (size_t i = 0; i < kernel.size(); ++i) actual += (double) kernel[i] * std::polar (1.0, -omega * i);
        const auto ideal = std::polar (1.0, -omega * (acousticSincRadius + fraction));
        if (std::abs (actual - ideal) > 2.e-4)
        { error = "Acoustic fractional-origin interpolation exceeds the 20 Hz-20 kHz error gate."; return {}; }
    }
    return kernel;
}
struct OutputPrediction { int index = -1; juce::String label; unsigned mask = 0; double shift = 0; int sincGuard = 0; std::vector<float> samples; };

bool write16 (juce::OutputStream& stream, uint16_t n)
{ const uint8_t b[] { (uint8_t) n, (uint8_t) (n >> 8) }; return stream.write (b, 2); }
bool write32 (juce::OutputStream& stream, uint32_t n)
{ const uint8_t b[] { (uint8_t) n, (uint8_t) (n >> 8), (uint8_t) (n >> 16), (uint8_t) (n >> 24) }; return stream.write (b, 4); }
}

double RoomCorrectionFeed::frontAverage() const noexcept
{
    const auto mask = outputSourceInputMask (source);
    return .5 * ((mask & 1U ? 1 : 0) + (mask & 2U ? 1 : 0)) * bassGain;
}

RoomCorrectionFeeds resolveRoomCorrectionFeeds (const RoutingState& routing, const RoomCorrectionFeedSettings& settings)
{
    using Mode = RoomCorrectionFeedSettings::Mode;
    RoomCorrectionFeeds result;
    const auto& outputs = routing.outputChannels;
    result.outputs.resize (outputs.size());
    bool assignedFront = false, explicitFront = false;
    double norm = 0;
    for (const auto& o : outputs)
    {
        if (o.role == OutputRole::speaker && (o.speakerPosition == "FL" || o.speakerPosition == "FR"))
        {
            assignedFront = true;
            explicitFront |= o.source != OutputSourceSelect::off;
        }
        if (o.role == OutputRole::lfe || (o.role == OutputRole::speaker && o.endpoint.bassSupport))
            norm += o.endpoint.bassWeight * o.endpoint.bassWeight;
    }
    norm = std::sqrt (norm);
    const bool scene = settings.mode == Mode::automatic ? assignedFront && ! explicitFront
                                                        : settings.mode != Mode::legacy;
    const bool redirect = scene && settings.mode != Mode::bypass && settings.redirectBass && norm > 0;
    const auto lanes = spatial::pcmScene (maximumProcessorInputChannels, settings.sideFirst);
    unsigned redirected = 0;
    for (size_t i = 0; i < outputs.size(); ++i)
    {
        const auto& o = outputs[i];
        auto& feed = result.outputs[i];
        feed.source = o.source;
        if (o.role != OutputRole::speaker) continue;
        if (o.source == OutputSourceSelect::off && (settings.mode != Mode::legacy
            || o.speakerPosition == "FL" || o.speakerPosition == "FR"))
            for (const auto& lane : lanes)
                if (lane.id == o.speakerPosition && lane.kind != spatial::SceneSourceKind::lfe)
                    feed.source = outputSourceForInputChannel (lane.input);
        if (redirect && (o.endpoint.redirectBass || o.endpoint.bassSupport))
            redirected |= outputSourceInputMask (feed.source);
    }
    if (settings.mode == Mode::stereo) redirected &= 3U;
    for (size_t i = 0; i < outputs.size(); ++i)
    {
        const auto& o = outputs[i];
        if (o.role != OutputRole::lfe) continue;
        auto& feed = result.outputs[i];
        const auto label = o.speakerPosition.isNotEmpty() ? o.speakerPosition
            : juce::String::fromUTF8 ("출력 ") + juce::String ((int) i + 1);
        if (settings.mode == Mode::bypass)
        {
            result.error = label + juce::String::fromUTF8 ("은 LFE 전용입니다. 공간 우회를 끄고 스피커 저역 전달을 켜세요.");
            break;
        }
        if (scene && o.endpoint.direct == 0 && o.endpoint.early == 0 && o.endpoint.late == 0)
        {
            result.error = label + juce::String::fromUTF8 ("의 출력 성분이 모두 0입니다. 장면 믹스에서 직접음이나 반사음의 레벨을 올리세요.");
            break;
        }
        // A new Scene layout stores the discrete LFE selector separately from redirected bass.
        if (scene && (o.source == outputSourceForInputChannel (3) || o.source == OutputSourceSelect::off))
        {
            feed.bassGain = norm > 0 ? o.endpoint.bassWeight / norm : 0;
            if (settings.mode == Mode::stereo) feed.bassGain *= .5;
            feed.lfeGain = feed.bassGain * o.endpoint.lfe;
            if (feed.bassGain > 0)
                for (int bus = 0; bus < maximumProcessorInputChannels; ++bus)
                    if ((redirected & (1U << bus)) != 0)
                        feed.source = setOutputSourceProgramBusAssignment (feed.source, bus, true);
        }
        if (feed.frontAverage() <= 0 || ! std::isfinite (feed.bassGain))
        {
            result.error = label + (scene
                ? juce::String::fromUTF8 ("에 좌우 저역이 없습니다. 스피커 저역 전달, FL·FR 저역 재분배와 SUB 가중치를 확인하세요.")
                : juce::String::fromUTF8 ("에 좌우 저역이 없습니다. 이 출력에 L 또는 R을 연결하세요."));
            break;
        }
    }
    return result;
}

bool hasConsistentRelativeDelay (const AcousticTimingMetadata& timing, double sampleRate) noexcept
{
    if (timing.status != AcousticTimingStatus::valid) return true;
    // Match the project loader's half-sample tolerance for rounded metadata.
    // Use samples, including their fractional part, as the authoritative value.
    return std::isfinite (sampleRate) && sampleRate > 0
        && std::abs (timing.relativeDelaySamples - timing.relativeDelayMs * (sampleRate / 1000.)) <= .5;
}

std::vector<float> delayAcousticFraction (const std::vector<float>& signal, double fraction,
    const std::function<bool()>& cancel, juce::String& error)
{
    if (! std::isfinite (fraction) || fraction < 0 || fraction >= 1)
    { error = juce::String::fromUTF8 ("측정 시간 기준을 다시 확인하세요."); return {}; }
    const auto kernel = acousticFraction (fraction, error);
    if (kernel.empty()) return {};
    return convolve (signal, kernel, cancel, error);
}

RoomCorrectionPrediction predictRoomCorrectionMeasurement (const RoomCorrectionStageResult& stage,
    const RoutingState& routing, const std::function<bool()>& cancel)
{
    RoomCorrectionPrediction result;
    const auto fail = [&] (const juce::String& message)
    { result.valid = false; result.error = message; result.channels.clear(); result.outputs.clear(); result.frequenciesHz.clear(); return result; };
    if (! stage.valid || stage.outputs.empty() || stage.outputs.size() > 16 || routing.outputChannels.size() > 16)
        return fail ("A valid bounded correction stage and output snapshot are required.");
    const auto feeds = resolveRoomCorrectionFeeds (routing, stage.feedSettings);
    if (feeds.error.isNotEmpty()) return fail (feeds.error);
    std::vector<OutputPrediction> rendered;
    std::array<bool, 16> seen {};
    unsigned activeInputs = 0; int reference = -1;
    double minimumShift = 0; int maximumGuard = 0;
    juce::String error;
    for (const auto& output : stage.outputs)
    {
        if (stopped (cancel)) return fail ("Prediction cancelled.");
        if (output.outputIndex < 0 || (size_t) output.outputIndex >= routing.outputChannels.size()
            || seen[(size_t) output.outputIndex]) return fail ("Prediction has duplicate or missing output bindings.");
        seen[(size_t) output.outputIndex] = true;
        const auto& config = routing.outputChannels[(size_t) output.outputIndex];
        const auto source = feeds.outputs[(size_t) output.outputIndex].source;
        if (source == OutputSourceSelect::off || config.role == OutputRole::tr || config.role == OutputRole::none) continue;
        if (config.role != OutputRole::speaker && config.role != OutputRole::lfe)
            return fail ("Acoustic prediction supports measured Speaker and LFE outputs only.");
        const auto& path = output.measurement;
        const auto& fir = output.composed.impulseResponse;
        if (path.sampleRate != fs || output.composed.sampleRate != fs || ! output.composed.valid
            || path.outputRole != config.role || path.impulseSamples.empty() || path.impulseSamples.size() > 262144
            || fir.empty() || fir.size() > 65536 || ! finite (path.impulseSamples) || ! finite (fir))
            return fail ("Prediction requires finite raw 48 kHz IRs and complete composed FIRs matching each output role.");
        if (! isValidOutputSource (source)) return fail ("Prediction output source is invalid.");
        const auto mask = outputSourceInputMask (source);
        if (mask == 0 || (mask & ~0xffffU)) return fail ("Prediction output source exceeds the post-bus channel capacity.");
        if (! isUsableAcousticTiming (path.acousticTiming) || path.acousticTiming.referenceOutputIndex < 0
            || (reference >= 0 && reference != path.acousticTiming.referenceOutputIndex))
            return fail ("Prediction responses must share one valid acoustic timing reference.");
        reference = path.acousticTiming.referenceOutputIndex;
        double shift;
        if (path.acousticTiming.status == AcousticTimingStatus::valid)
        {
            if (path.validatedDirectPeakSample < 0 || (size_t) path.validatedDirectPeakSample >= path.impulseSamples.size())
                return fail ("Prediction direct-arrival timing is unavailable.");
            if (! hasConsistentRelativeDelay (path.acousticTiming, path.sampleRate))
                return fail ("Measured relative delay in samples and milliseconds disagrees.");
            shift = path.acousticTiming.relativeDelaySamples - path.validatedDirectPeakSample;
        }
        else if (path.acousticTiming.status == AcousticTimingStatus::referenceAligned && config.role == OutputRole::lfe)
        {
            if (! std::isfinite (path.acousticTiming.referenceOriginSample))
                return fail ("Prediction reference-aligned LFE origin is invalid.");
            shift = -path.acousticTiming.referenceOriginSample;
        }
        else return fail ("Prediction requires verified direct timing or reference-aligned LFE timing.");
        if (! std::isfinite (shift) || std::abs (shift) > 480000)
            return fail ("Acoustic timing exceeds the prediction origin capacity.");
        auto signal = outputDsp (path.impulseSamples, config.dsp, cancel, error);
        if (signal.empty()) return fail (error);
        signal = convolve (signal, fir, cancel, error);
        if (signal.empty()) return fail (error);
        if (output.inverted) for (auto& x : signal) x = -x;
        int guard = 0;
        if (std::abs (shift - std::round (shift)) < 1.e-9) shift = std::round (shift);
        else
        {
            signal = delayAcousticFraction (signal, shift - std::floor (shift), cancel, error);
            if (signal.empty()) return fail (error);
            guard = acousticSincRadius;
        }
        minimumShift = std::min (minimumShift, std::floor (shift)); maximumGuard = std::max (maximumGuard, guard);
        activeInputs |= mask; rendered.push_back ({ output.outputIndex, output.speakerPosition.isNotEmpty() ? output.speakerPosition
            : "Output " + juce::String (output.outputIndex + 1), mask, shift, guard, std::move (signal) });
    }
    for (size_t i = 0; i < routing.outputChannels.size(); ++i)
        if (! seen[i] && feeds.outputs[i].source != OutputSourceSelect::off
            && (routing.outputChannels[i].role == OutputRole::speaker || routing.outputChannels[i].role == OutputRole::lfe))
            return fail ("An active Speaker/LFE route has no measured response in the correction stage.");
    if (rendered.empty()) return fail ("No active measured Speaker/LFE output is routed to a post-bus input.");
    result.timeOriginSamples = -minimumShift + maximumGuard;
    size_t length = 0;
    for (const auto& output : rendered)
    {
        const auto offset = (long long) (std::floor (output.shift) + result.timeOriginSamples - output.sincGuard);
        if (offset < 0 || output.samples.size() + (size_t) offset > maximumSamples)
            return fail ("Prediction common timing origin exceeds linear storage capacity.");
        length = std::max (length, output.samples.size() + (size_t) offset);
    }
    for (int input = 0; input < maximumProcessorInputChannels; ++input)
        if (activeInputs & (1U << input))
        {
            RoomCorrectionPredictedChannel channel; channel.programBusIndex = input;
            channel.label = input == 0 ? "L + routed LFE" : input == 1 ? "R + routed LFE"
                : "Input " + juce::String (input + 1) + " + routed LFE";
            channel.impulse.assign (length, 0);
            for (const auto& output : rendered)
                if (output.mask & (1U << input))
                {
                    const auto& feed = feeds.outputs[(size_t) output.index];
                    const auto gain = (float) (input == 3 ? feed.lfeGain : feed.bassGain);
                    const auto offset = (size_t) (std::floor (output.shift) + result.timeOriginSamples - output.sincGuard);
                    for (size_t i = 0; i < output.samples.size(); ++i)
                    {
                        if ((i & 4095U) == 0 && stopped (cancel)) return fail ("Prediction cancelled.");
                        channel.impulse[i + offset] += output.samples[i] * gain;
                    }
                }
            if (! finite (channel.impulse)) return fail ("Summed prediction became nonfinite.");
            result.channels.push_back (std::move (channel));
        }
    const auto order = orderFor (length); const auto n = (size_t) 1 << order;
    // Preserve exact FFT-bin complex samples while bounding UI revision work.
    // WAV time samples remain complete; no complex phase interpolation is used.
    std::vector<size_t> displayBins { 0 };
    for (size_t i = 0; i < 4094; ++i)
    {
        const auto f = 20.0 * std::pow (1000.0, i / 4093.0);
        const auto bin = std::min (n / 2, (size_t) std::llround (f * n / fs));
        if (bin > displayBins.back()) displayBins.push_back (bin);
    }
    if (displayBins.back() != n / 2) displayBins.push_back (n / 2);
    result.frequenciesHz.resize (displayBins.size());
    for (size_t i = 0; i < displayBins.size(); ++i) result.frequenciesHz[i] = fs * displayBins[i] / n;
    const xtc::spatial::FftPlanCache::Lease fftPlan (order);
    const auto& fft = fftPlan.fft();
    std::vector<Complex> time (n), spectrum (n);
    for (auto& channel : result.channels)
    {
        if (stopped (cancel)) return fail ("Prediction cancelled.");
        std::fill (time.begin(), time.end(), Complex {});
        for (size_t i = 0; i < channel.impulse.size(); ++i) time[i] = { channel.impulse[i], 0 };
        fft.perform (time.data(), spectrum.data(), false);
        channel.complexResponse.resize (result.frequenciesHz.size());
        for (size_t i = 0; i < channel.complexResponse.size(); ++i)
        {
            const auto value = spectrum[displayBins[i]];
            if (! std::isfinite (value.real()) || ! std::isfinite (value.imag())) return fail ("Prediction spectrum became nonfinite.");
            channel.complexResponse[i] = std::complex<double> (value.real(), value.imag())
                * std::polar (1.0, juce::MathConstants<double>::twoPi * result.frequenciesHz[i] * result.timeOriginSamples / fs);
        }
    }
    for (const auto& output : rendered)
    {
        if (stopped (cancel)) return fail ("Prediction cancelled.");
        std::fill (time.begin(), time.end(), Complex {});
        const auto offset = (size_t) (std::floor (output.shift) + result.timeOriginSamples - output.sincGuard);
        for (size_t i = 0; i < output.samples.size(); ++i) time[i + offset] = { output.samples[i], 0 };
        fft.perform (time.data(), spectrum.data(), false);
        RoomCorrectionPredictedChannel channel; channel.programBusIndex = output.index; channel.label = output.label;
        channel.complexResponse.resize (result.frequenciesHz.size());
        for (size_t i = 0; i < channel.complexResponse.size(); ++i)
        {
            const auto value = spectrum[displayBins[i]];
            if (! std::isfinite (value.real()) || ! std::isfinite (value.imag())) return fail ("Prediction spectrum became nonfinite.");
            channel.complexResponse[i] = std::complex<double> (value.real(), value.imag())
                * std::polar (1.0, juce::MathConstants<double>::twoPi * result.frequenciesHz[i] * result.timeOriginSamples / fs);
        }
        result.outputs.push_back (std::move (channel));
    }
    if (stopped (cancel)) return fail ("Prediction cancelled.");
    result.warning = "Full raw retained IR prediction at the original acquisition scale; capture excitation gain is not recoverable here. "
        "Compare at the same acquisition level. No microphone calibration, input/preamp/XTC, limiter or common device latency is included. "
        "Mix fractional delay uses runtime Linear interpolation; acoustic fractional origins use validated 257-tap windowed-sinc interpolation (20 Hz-20 kHz). "
        "PEQ tails are retained until two quiet blocks; room changes and nonlinear hardware are not predicted.";
    result.valid = true;
    return result;
}

bool exportRoomCorrectionPredictionWav (const RoomCorrectionPrediction& prediction,
    const juce::File& destination, juce::String& error, const std::function<bool()>& cancel)
{
    error.clear();
    if (stopped (cancel)) { error = "Prediction export cancelled; destination preserved."; return false; }
    if (! prediction.valid || prediction.sampleRate != fs || prediction.channels.empty() || prediction.channels.size() > 16
        || ! std::isfinite (prediction.timeOriginSamples) || prediction.timeOriginSamples < 0)
    { error = "A valid 48 kHz prediction is required for export."; return false; }
    const auto samples = prediction.channels.front().impulse.size();
    if (samples == 0 || samples > maximumSamples || prediction.timeOriginSamples > maximumSamples)
    { error = "Prediction WAV timing or length is invalid."; return false; }
    juce::Array<juce::var> labels;
    for (const auto& channel : prediction.channels)
    {
        if (channel.impulse.size() != samples || ! finite (channel.impulse))
        { error = "Prediction WAV channels must have one finite common length."; return false; }
        auto* item = new juce::DynamicObject(); item->setProperty ("programBusIndex", channel.programBusIndex);
        item->setProperty ("label", channel.label); labels.add (juce::var (item));
    }
    auto* metadataObject = new juce::DynamicObject(); juce::var metadata (metadataObject);
    metadataObject->setProperty ("format", "SPARC DSP predicted raw acoustic IR");
    metadataObject->setProperty ("schema", 1); metadataObject->setProperty ("sampleRate", fs);
    metadataObject->setProperty ("timeOriginSamples", prediction.timeOriginSamples);
    metadataObject->setProperty ("timeAxis", "seconds = (sampleIndex - timeOriginSamples) / sampleRate");
    metadataObject->setProperty ("excitation", "independent unit post-bus input; routed Both contributes unity per input");
    metadataObject->setProperty ("normalised", false); metadataObject->setProperty ("microphoneCalibrationApplied", false);
    metadataObject->setProperty ("channels", labels); metadataObject->setProperty ("warning", prediction.warning);
    const auto json = juce::JSON::toString (metadata, true);
    const auto textBytes = (uint32_t) json.getNumBytesAsUTF8() + 1;
    if (textBytes > 65536) { error = "Prediction WAV metadata exceeds capacity."; return false; }
    const auto paddedText = textBytes + (textBytes & 1U);
    const auto dataBytes = (uint32_t) (samples * prediction.channels.size() * sizeof (float));
    const uint32_t listBytes = 4 + 8 + paddedText;
    const uint32_t riffBytes = 4 + (8 + 16) + (8 + 4) + (8 + listBytes) + (8 + dataBytes);
    juce::TemporaryFile temporary (destination);
    {
        juce::FileOutputStream stream (temporary.getFile());
        if (! stream.openedOk()) { error = "Could not create the temporary prediction WAV."; return false; }
        stream.setPosition (0); stream.truncate();
        const auto channels = (uint16_t) prediction.channels.size();
        bool ok = stream.write ("RIFF", 4) && write32 (stream, riffBytes) && stream.write ("WAVEfmt ", 8)
            && write32 (stream, 16) && write16 (stream, 3) && write16 (stream, channels)
            && write32 (stream, 48000) && write32 (stream, 48000U * channels * 4U)
            && write16 (stream, (uint16_t) (channels * 4)) && write16 (stream, 32)
            && stream.write ("fact", 4) && write32 (stream, 4) && write32 (stream, (uint32_t) samples)
            && stream.write ("LIST", 4) && write32 (stream, listBytes) && stream.write ("INFOICMT", 8)
            && write32 (stream, textBytes) && stream.write (json.toRawUTF8(), textBytes);
        if (textBytes & 1U) ok = ok && stream.writeByte (0);
        ok = ok && stream.write ("data", 4) && write32 (stream, dataBytes);
        std::array<uint8_t, 4096 * 16 * 4> block {};
        for (size_t first = 0; ok && first < samples; first += 4096)
        {
            if (stopped (cancel)) { error = "Prediction export cancelled; destination preserved."; return false; }
            const auto count = std::min ((size_t) 4096, samples - first); size_t offset = 0;
            for (size_t i = 0; i < count; ++i)
                for (const auto& channel : prediction.channels)
                {
                    uint32_t bits; const auto sample = channel.impulse[first + i]; std::memcpy (&bits, &sample, sizeof (bits));
                    block[offset++] = (uint8_t) bits; block[offset++] = (uint8_t) (bits >> 8);
                    block[offset++] = (uint8_t) (bits >> 16); block[offset++] = (uint8_t) (bits >> 24);
                }
            ok = stream.write (block.data(), offset);
        }
        stream.flush();
        if (! ok || stream.getStatus().failed()) { error = "Prediction WAV write failed; existing destination was preserved."; return false; }
    }
    if (stopped (cancel)) { error = "Prediction export cancelled; destination preserved."; return false; }
    if (! temporary.overwriteTargetFileWithTemporary())
    { error = "Could not replace the prediction WAV with its completed temporary file."; return false; }
    return true;
}
} // namespace xtc::measurements
