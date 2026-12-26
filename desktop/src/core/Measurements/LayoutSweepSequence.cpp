#include "LayoutSweepSequence.h"
#include "CommonClockSampler.h"
#include "Brir/BrirData.h"
#include "Spatialization/FftPlanCache.h"

#include <juce_cryptography/juce_cryptography.h>
#include <algorithm>
#include <cmath>
#include <complex>
#include <cstring>
#include <set>
#include <stdexcept>

namespace xtc::measurements
{
spatial::SpatialLayout layoutWithMeasuredSubwoofers(const spatial::SpatialLayout& source,int count)
{
    if(count<0||count>4)return {};
    auto result=source;result.channels.clear();
    for(const auto& channel:source.channels)if(!channel.isLfe)result.channels.push_back(channel);
    for(int i=1;i<=count;++i)
    {
        const auto id="SUB"+std::to_string(i);
        auto previous=std::find_if(source.channels.begin(),source.channels.end(),[&](const auto& d){return d.isLfe&&(d.id==id||(i==1&&d.id=="LFE"));});
        auto sub=previous==source.channels.end()?spatial::SpeakerDirection{id,"Subwoofer "+std::to_string(i),0,0,1,true}:*previous;
        sub.id=id;result.channels.push_back(std::move(sub));
    }
    result.label=source.label.substr(0,source.label.find(" / "))+" / "+std::to_string(count)+" measured subwoofers";
    if(!spatial::validateLayout(result).empty())return {};
    return result;
}
namespace
{
constexpr int rate = 48000, maxSamples = rate * 600, maxResponse = rate * 4;
constexpr const char* referenceNames[] { "reference-broadband.wav", "reference-lfe.wav", "reference-marker.wav" };
void need (bool condition, const juce::String& text)
{
    if (! condition) throw std::runtime_error (text.toStdString());
}
void cancellation (const LayoutSweepCancel& cancel)
{
    need (! cancel || ! cancel(), "Cancelled; no recovered response was installed.");
}
bool finite (const std::vector<float>& data)
{
    return ! data.empty() && std::all_of (data.begin(), data.end(), [] (float v) { return std::isfinite (v); });
}
juce::var object() { return juce::var (new juce::DynamicObject()); }
void put (juce::var& v, const char* key, const juce::var& value) { v.getDynamicObject()->setProperty (key, value); }
double number (const juce::var& v, const char* key)
{
    const auto n = v.getProperty (key, juce::var());
    need ((n.isInt() || n.isInt64() || n.isDouble()) && std::isfinite ((double) n), juce::String ("Invalid manifest number: ") + key);
    return (double) n;
}
int integer (const juce::var& v, const char* key)
{
    const auto n = number (v, key);
    need (n >= -1 && n <= maxSamples && n == std::floor (n), juce::String ("Invalid manifest integer: ") + key);
    return (int) n;
}
void writeMono (const juce::File& file, int samples,
                const std::function<void(int, int, float*)>& fill, const LayoutSweepCancel& cancel)
{
    auto stream = file.createOutputStream();
    need (stream != nullptr, "Cannot create PCM WAV: " + file.getFileName());
    stream->write ("RIFF", 4); stream->writeInt (36 + samples * 4); stream->write ("WAVEfmt ", 8);
    stream->writeInt (16); stream->writeShort (3); stream->writeShort (1);
    stream->writeInt (rate); stream->writeInt (rate * 4); stream->writeShort (4); stream->writeShort (32);
    stream->write ("data", 4); stream->writeInt (samples * 4);
    std::array<float, 4096> buffer {};
    for (int start = 0; start < samples; start += (int) buffer.size())
    {
        cancellation (cancel);
        const int count = std::min ((int) buffer.size(), samples - start);
        std::fill (buffer.begin(), buffer.end(), 0.0f);
        fill (start, count, buffer.data());
       #if JUCE_BIG_ENDIAN
        for (int i = 0; i < count; ++i) stream->writeFloat (buffer[(size_t) i]);
       #else
        stream->write (buffer.data(), (size_t) count * sizeof (float));
       #endif
    }
    stream->flush();
    need (stream->getStatus().wasOk(), "PCM WAV write failed: " + file.getFileName());
}
std::vector<std::vector<float>> readWav (const juce::File& file, int maximum, const LayoutSweepCancel& cancel)
{
    cancellation (cancel);
    need (hasCompleteMeasurementPayload (file), juce::String::fromUTF8 ("녹음 WAV가 불완전합니다. 원본을 다시 복사하세요."));
    juce::AudioFormatManager formats; formats.registerBasicFormats();
    std::unique_ptr<juce::AudioFormatReader> reader (formats.createReaderFor (file));
    need (reader && reader->sampleRate == rate && reader->numChannels >= 1 && reader->numChannels <= 2
          && reader->lengthInSamples > 0 && reader->lengthInSamples <= maximum,
          "WAV must contain one/two channels at 48 kHz within the recording length limit.");
    const int channels = (int) reader->numChannels, samples = (int) reader->lengthInSamples;
    std::vector<std::vector<float>> result ((size_t) channels, std::vector<float> ((size_t) samples));
    juce::AudioBuffer<float> block (channels, 4096);
    for (int start = 0; start < samples; start += block.getNumSamples())
    {
        cancellation (cancel);
        const int count = std::min (block.getNumSamples(), samples - start);
        need (reader->read (&block, 0, count, start, true, true), "Could not read PCM WAV.");
        for (int channel = 0; channel < channels; ++channel)
            std::copy_n (block.getReadPointer (channel), count, result[(size_t) channel].begin() + start);
    }
    for (const auto& channel : result) need (finite (channel), "Recording contains non-finite samples.");
    return result;
}
juce::var manifestFor (const LayoutSweepSequence& sequence)
{
    auto root = object();
    put (root, "format", "sparc-layout-sweep"); put (root, "version", 1);
    put (root, "transport", "PCM stems; external Atmos encoder required");
    put (root, "layoutId", juce::String (sequence.layout.id));
    put (root, "layoutLabel", juce::String (sequence.layout.label));
    put(root,"subwooferCount",(int)std::count_if(sequence.layout.channels.begin(),sequence.layout.channels.end(),[](const auto& d){return d.isLfe;}));
    put(root,"measurementOrder","Recorded directions array and events are authoritative; new acquisitions place SUB1..N last.");
    put(root,"coordinateFrame","Listener relative: front 0 degrees, left positive azimuth, up positive elevation. Angles describe physical measurement positions; channelId retains source/AVR role.");
    put (root, "totalSamples", sequence.totalSamples);
    const auto& s = sequence.settings; auto settings = object();
    put (settings, "sampleRate", s.sampleRate); put (settings, "durationSeconds", s.durationSeconds);
    put (settings, "startHz", s.startHz); put (settings, "endHz", s.endHz);
    put (settings, "lfeStartHz", s.lfeStartHz); put (settings, "lfeEndHz", s.lfeEndHz);
    put (settings, "levelDb", s.levelDb); put (settings, "initialSilenceSeconds", s.initialSilenceSeconds);
    put (settings, "tailSeconds", s.tailSeconds); put (settings, "responseSamples", s.responseSamples);
    put (settings, "responsePreSamples", s.responsePreSamples);
    put (settings, "referenceChannelId", juce::String (s.referenceChannelId)); put (root, "settings", settings);
    juce::Array<juce::var> directions, events;
    for (size_t i = 0; i < sequence.mapping.size(); ++i)
    {
        const auto& mapping = sequence.mapping[i];
        const auto& direction = sequence.layout.channels[(size_t) spatial::findChannel (sequence.layout, mapping.channelId)];
        auto value = object(); put (value, "channelId", juce::String (direction.id));
        put(value,"sourceRoleId",juce::String(direction.id));
        put (value, "label", juce::String (direction.label)); put (value, "azimuthDegrees", direction.azimuthDegrees);
        put (value, "elevationDegrees", direction.elevationDegrees); put (value, "distanceMetres", direction.distanceMetres);
        put (value, "measurementTrimDb", mapping.measurementTrimDb);
        put (value, "isLfe", direction.isLfe); put (value, "outputChannel", mapping.outputChannel); directions.add (value);
    }
    for (const auto& event : sequence.events)
    {
        auto value = object(); put (value, "kind", (int) event.kind); put (value, "targetIndex", event.targetIndex);
        put (value, "referenceIndex", event.referenceIndex); put (value, "outputChannel", event.outputChannel);
        put (value, "startSample", event.startSample); events.add (value);
    }
    put (root, "directions", directions); put (root, "events", events);
    return root;
}
void validateSequence (const LayoutSweepSequence& sequence)
{
    need ((bool) sequence, "No valid layout sweep sequence.");
    const auto canonical = prepareLayoutSweepSequence (sequence.layout, sequence.mapping, sequence.settings);
    need ((bool) canonical, canonical.error);
    need (sequence.totalSamples == canonical.totalSamples
          && juce::JSON::toString (manifestFor (sequence)["events"], true)
             == juce::JSON::toString (manifestFor (canonical)["events"], true),
          "Sequence events were changed after preparation.");
    need(sequence.eventSignals == canonical.eventSignals, "Sequence emitted references changed after preparation.");
    for (size_t i = 0; i < sequence.references.size(); ++i)
    {
        const auto& actual = sequence.references[i]; const auto& expected = canonical.references[i];
        need (actual.playbackSignal == expected.playbackSignal && actual.sweepCore == expected.sweepCore
              && actual.inverseFilter == expected.inverseFilter && actual.definition.sampleRate == expected.definition.sampleRate
              && actual.definition.preRollSamples == 0 && actual.definition.tailSamples == 0,
              "Sequence reference changed after preparation.");
    }
}

using detail::CommonClockSampler;
std::vector<float> inverse (const std::vector<float>& capture, const std::vector<float>& reference,
                            int responseSamples, const LayoutSweepCancel& cancel)
{
    cancellation (cancel);
    int order = 0; size_t n = 1;
    while (n < capture.size() + reference.size() - 1) { n <<= 1; ++order; }
    need (order <= 21, "Deconvolution exceeds the bounded FFT workspace.");
    const xtc::spatial::FftPlanCache::Lease fftPlan (order);
    const auto& fft = fftPlan.fft();
    std::vector<std::complex<float>> input (n), observed (n), spectrum (n);
    for (size_t i = 0; i < capture.size(); ++i) input[i] = capture[i];
    fft.perform (input.data(), observed.data(), false);
    std::fill (input.begin(), input.end(), std::complex<float>());
    for (size_t i = 0; i < reference.size(); ++i) input[i] = reference[i];
    fft.perform (input.data(), spectrum.data(), false);
    float peak = 0; for (const auto v : spectrum) peak = std::max (peak, std::norm (v));
    need (peak > 0, "Sweep reference is silent.");
    // Numerical inversion floor only; outside the excited band recovery is not calibrated.
    const float floor = peak * 1.0e-8f;
    for (size_t k = 0; k < n; ++k) observed[k] *= std::conj (spectrum[k]) / (std::norm (spectrum[k]) + floor);
    cancellation (cancel);
    fft.perform (observed.data(), input.data(), true);
    std::vector<float> result ((size_t) responseSamples);
    for (int i = 0; i < responseSamples; ++i) result[(size_t) i] = input[(size_t) i].real();
    need (finite (result), "Deconvolution produced non-finite data.");
    return result;
}
struct MarkerCandidate { double position = 0.0, similarity = 0.0; };

std::vector<float> clockedMarker (const std::vector<float>& reference, double ratio)
{
    if (ratio == 1.0) return reference;
    const CommonClockSampler sampler (1.0 / ratio);
    std::vector<float> padded (reference.size() + 128);
    std::copy (reference.begin(), reference.end(), padded.begin() + 64);
    std::vector<float> result ((size_t) std::ceil (reference.size() * ratio));
    for (size_t i = 0; i < result.size(); ++i) result[i] = sampler.sample (padded, 64.0 + i / ratio);
    return result;
}

// Exact-emitted-template correlation uses an explicit N-1 convolution lag. It
// therefore calibrates its own timing origin, independent of legacy inverse
// cropping conventions and odd/even inverse-length rounding.
std::vector<MarkerCandidate> markerCandidates (const std::vector<float>& recording,
    const std::vector<float>& marker, double minimumStart, double maximumStart,
    int maximumCandidates, const LayoutSweepCancel& cancel)
{
    cancellation (cancel);
    std::vector<MarkerCandidate> candidates;
    maximumStart = std::min (maximumStart, (double) recording.size() - marker.size() - 65);
    minimumStart = std::max (minimumStart, 0.0);
    if (maximumStart < minimumStart) return candidates;
    const int begin = std::max (0, (int) std::floor (minimumStart) - 65);
    const int end = (int) std::ceil (maximumStart) + (int) marker.size() + 65;
    const int count = end - begin;
    int order = 0; size_t n = 1;
    while (n < (size_t) count + marker.size() - 1) { n <<= 1; ++order; }
    need (order <= 22, "Timing correlation exceeds the bounded search workspace.");
    const xtc::spatial::FftPlanCache::Lease fftPlan (order);
    const auto& fft = fftPlan.fft();
    std::vector<std::complex<float>> input (n), observed (n), reference (n);
    for (int i = 0; i < count; ++i) input[(size_t) i] = recording[(size_t) (begin + i)];
    fft.perform (input.data(), observed.data(), false);
    std::fill (input.begin(), input.end(), std::complex<float>());
    double referenceEnergy = 0;
    for (size_t i = 0; i < marker.size(); ++i)
    { input[i] = marker[marker.size() - 1 - i]; referenceEnergy += (double) marker[i] * marker[i]; }
    need (referenceEnergy > 0, "Timing reference is silent.");
    fft.perform (input.data(), reference.data(), false);
    for (size_t i = 0; i < n; ++i) observed[i] *= reference[i];
    fft.perform (observed.data(), input.data(), true);
    std::vector<float> correlation (n);
    for (size_t i = 0; i < n; ++i) correlation[i] = input[i].real();
    std::vector<double> energy ((size_t) count + 1);
    for (int i = 0; i < count; ++i)
        energy[(size_t) i + 1] = energy[(size_t) i] + (double) recording[(size_t) (begin + i)] * recording[(size_t) (begin + i)];
    const int lag = (int) marker.size() - 1;
    const int first = (int) std::ceil (minimumStart) - begin + lag;
    const int last = (int) std::floor (maximumStart) - begin + lag;
    const CommonClockSampler interpolator (1.0);
    std::vector<int> excluded;
    float greatest = 0.0f;
    for (int attempt = 0; attempt < maximumCandidates * 8; ++attempt)
    {
        cancellation (cancel);
        int best = -1; float magnitude = 0;
        for (int i = first; i <= last; ++i)
        {
            if (std::any_of (excluded.begin(), excluded.end(), [i] (int p) { return std::abs (i - p) <= 48; })) continue;
            if (std::abs (correlation[(size_t) i]) > magnitude) { magnitude = std::abs (correlation[(size_t) i]); best = i; }
        }
        if (best < 0 || magnitude < std::max (1.0e-10f, greatest * .20f)) break;
        greatest = std::max (greatest, magnitude); excluded.push_back (best);
        const double sign = correlation[(size_t) best] >= 0 ? 1.0 : -1.0;
        double lo = best - 1.0, hi = best + 1.0;
        // Correlation is band-limited by the marker. Sinc refinement, rather
        // than a three-point parabola, retains sub-sample phase at 20 kHz.
        for (int iteration = 0; iteration < 34; ++iteration)
        {
            const double a = lo + (hi - lo) / 3, b = hi - (hi - lo) / 3;
            if (sign * interpolator.sample (correlation, a) < sign * interpolator.sample (correlation, b)) lo = a;
            else hi = b;
        }
        const double peak = (lo + hi) * .5;
        const int start = best - lag;
        const double capturedEnergy = energy[(size_t) (start + marker.size())] - energy[(size_t) start];
        const double similarity = std::abs (interpolator.sample (correlation, peak))
            / std::sqrt (std::max (1.0e-30, referenceEnergy * capturedEnergy));
        // This rejects a different broadband sweep that happens to produce a
        // local correlation maximum; timing confidence is not loudness alone.
        if (similarity < .35) continue;
        candidates.push_back ({ begin + peak - lag, similarity });
        if ((int) candidates.size() == maximumCandidates) break;
    }
    return candidates;
}

LayoutSweepClockMap detectCommonClock (const LayoutSweepSequence& sequence,
    const std::vector<float>& recording, const LayoutSweepRecoveryOptions& options, const LayoutSweepCancel& cancel)
{
    const double first = sequence.events.front().startSample, last = sequence.events.back().startSample;
    const double span = last - first;
    const auto& marker = layoutSweepEventSignal(sequence, sequence.events.front());
    const auto starts = markerCandidates (recording, marker, first, first + options.maxStartOffsetSeconds * rate, 8, cancel);
    struct Pair { MarkerCandidate first, last; double score = 0; };
    std::vector<Pair> pairs;
    const double tolerance = span * options.maxDriftPpm * 1.0e-6 + 4.0;
    for (const auto& start : starts)
    {
        const auto ends = markerCandidates (recording, marker, start.position + span - tolerance,
                                           start.position + span + tolerance, 4, cancel);
        for (const auto& end : ends)
            pairs.push_back ({ start, end, std::min (start.similarity, end.similarity) });
    }
    need (! pairs.empty(), "Both reference markers must match their exact waveform and declared separation.");
    std::sort (pairs.begin(), pairs.end(), [] (const Pair& a, const Pair& b) { return a.score > b.score; });
    need (pairs.size() == 1 || pairs[0].score >= 2.0 * pairs[1].score,
          "Timing marker correspondence is ambiguous; no common clock was accepted.");
    auto pre = pairs[0].first.position, post = pairs[0].last.position;
    double ratio = (post - pre) / span;
    // Identical chirp stretch gives the same initial bias at both markers, so
    // their difference estimates rate. Match that stretched emitted reference
    // to remove the common chirp bias before deriving the final offset.
    for (int iteration = 0; iteration < 3; ++iteration)
    {
        need (std::isfinite (ratio) && std::abs (ratio - 1.0) * 1.0e6 <= options.maxDriftPpm + 2,
              "Marker clock drift exceeds its bound.");
        const auto reference = clockedMarker (marker, ratio);
        const auto a = markerCandidates (recording, reference, pre - 16, pre + 16, 1, cancel);
        const auto b = markerCandidates (recording, reference, post - 16, post + 16, 1, cancel);
        need (a.size() == 1 && b.size() == 1, "Clock-corrected timing markers failed waveform confidence.");
        pre = a[0].position; post = b[0].position; ratio = (post - pre) / span;
    }
    // Numerical FFT/refinement noise must not invoke resampling on a physically
    // integer clock. This is <0.001 sample over the complete marker baseline.
    if (std::abs ((ratio - 1.0) * span) < .001) ratio = 1.0;
    double offset = pre - first * ratio;
    if (ratio == 1.0 && std::abs (offset - std::round (offset)) < .001) offset = std::round (offset);
    return { offset, ratio };
}
}

LayoutSweepSequence prepareLayoutSweepSequence (const spatial::SpatialLayout& layout,
    const std::vector<LayoutSweepMapping>& mapping, const LayoutSweepSettings& settings)
{
    LayoutSweepSequence result; result.layout = layout; result.mapping = mapping; result.settings = settings;
    try
    {
        need (spatial::validateLayout (layout).empty() && ! mapping.empty() && mapping.size() <= 32
              && mapping.size() == layout.channels.size(), "Choose a valid layout and one explicit route for every direction.");
        const auto& s = settings;
        for (const double value : { s.sampleRate, s.durationSeconds, s.startHz, s.endHz, s.lfeStartHz,
                                   s.lfeEndHz, s.levelDb, s.initialSilenceSeconds, s.tailSeconds })
            need (std::isfinite (value), "Sweep settings must be finite.");
        need (s.sampleRate == rate && s.durationSeconds >= .1 && s.durationSeconds <= 10
              && s.startHz >= 5 && s.endHz <= 21600 && s.endHz > s.startHz
              && s.lfeStartHz >= 5 && s.lfeEndHz <= 250 && s.lfeEndHz > s.lfeStartHz
              && s.levelDb >= -80 && s.levelDb <= -3 && s.initialSilenceSeconds >= .1 && s.initialSilenceSeconds <= 30
              && s.tailSeconds >= .1 && s.tailSeconds <= 5 && s.responseSamples >= 256 && s.responseSamples <= maxResponse
              && s.responsePreSamples >= 0 && s.responsePreSamples < s.responseSamples
              && s.initialSilenceSeconds * rate >= s.responsePreSamples
              && s.tailSeconds * rate >= s.responseSamples,
              "Invalid sweep range/level/timing. Tail must cover the full response; initial silence must cover its prefix.");
        std::set<std::string> identities; std::set<int> outputs; int referenceOutput = -1;
        for (const auto& m : mapping)
        {
            need(std::isfinite(m.measurementTrimDb) && m.measurementTrimDb >= -36 && m.measurementTrimDb <= 12
                && s.levelDb + m.measurementTrimDb <= -3 && s.levelDb + m.measurementTrimDb >= -100,
                "Channel measurement trim must be -36..+12 dB and combined stimulus -100..-3 dBFS.");
            const int index = spatial::findChannel (layout, m.channelId);
            need (index >= 0 && identities.insert (m.channelId).second && m.outputChannel >= 0 && m.outputChannel < 128
                  && outputs.insert (m.outputChannel).second, "Duplicate or invalid direction/output mapping.");
            need (juce::String (m.channelId).containsOnly ("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_-"), "Unsafe direction identifier.");
            if (m.channelId == s.referenceChannelId)
            {
                need (! layout.channels[(size_t) index].isLfe, "Timing reference must be a broadband speaker.");
                referenceOutput = m.outputChannel;
            }
        }
        need (referenceOutput >= 0, "The timing-reference speaker must exist in this layout.");
        for (int index = 0; index < 3; ++index)
        {
            BrirMeasurementProcessor::SweepDefinition definition;
            definition.sampleRate = rate; definition.durationSeconds = index == 2 ? .25 : s.durationSeconds;
            definition.startHz = index == 0 ? s.startHz : index == 1 ? s.lfeStartHz : 5000.0;
            definition.endHz = index == 0 ? s.endHz : index == 1 ? s.lfeEndHz : 15000.0;
            definition.fadeSeconds = .005;
            auto& prepared = result.references[(size_t) index];
            prepared = BrirMeasurementProcessor::prepareSweep (definition);
            need (! prepared.playbackSignal.empty(), "Sweep generation failed.");
            const float gain = (float) std::pow (10.0, s.levelDb / 20.0);
            for (auto& sample : prepared.playbackSignal) sample *= gain;
        }
        int start = (int) std::llround (s.initialSilenceSeconds * rate);
        const int tail = (int) std::ceil (s.tailSeconds * rate);
        result.events.push_back ({ LayoutSweepEventKind::preMarker, -1, 2, referenceOutput, start });
        start += (int) result.references[2].playbackSignal.size() + tail;
        for (size_t index = 0; index < mapping.size(); ++index)
        {
            const auto& m = mapping[index];
            const bool lfe = layout.channels[(size_t) spatial::findChannel (layout, m.channelId)].isLfe;
            result.events.push_back ({ LayoutSweepEventKind::target, (int) index, lfe ? 1 : 0, m.outputChannel, start });
            start += (int) result.references[(size_t) (lfe ? 1 : 0)].playbackSignal.size() + tail;
        }
        result.events.push_back ({ LayoutSweepEventKind::postMarker, -1, 2, referenceOutput, start });
        result.totalSamples = start + (int) result.references[2].playbackSignal.size() + tail;
        need (result.totalSamples <= maxSamples, "Sequence exceeds the ten-minute bound.");
        for(const auto& event:result.events)
        {
            const auto route=std::find_if(mapping.begin(),mapping.end(),[&](const auto& m){return m.outputChannel==event.outputChannel;});
            auto signal=result.references[(size_t)event.referenceIndex].playbackSignal;
            const float trim=(float)std::pow(10.,route->measurementTrimDb/20.);
            for(auto& value:signal)value*=trim;
            result.eventSignals.push_back(std::move(signal));
        }
    }
    catch (const std::exception& exception) { result.error = exception.what(); result.events.clear(); }
    return result;
}

const std::vector<float>& layoutSweepEventSignal (const LayoutSweepSequence& sequence, const LayoutSweepEvent& event)
{
    static const std::vector<float> empty;
    for(size_t i=0;i<sequence.events.size() && i<sequence.eventSignals.size();++i)
    {
        const auto& e=sequence.events[i];
        if(e.startSample==event.startSample && e.referenceIndex==event.referenceIndex && e.outputChannel==event.outputChannel
            && e.kind==event.kind && e.targetIndex==event.targetIndex)return sequence.eventSignals[i];
    }
    return empty;
}

bool exportLayoutSweepPackage (const LayoutSweepSequence& sequence, const juce::File& directory,
                              juce::String& error, const LayoutSweepCancel& cancel)
{
    try
    {
        cancellation (cancel);
        validateSequence (sequence);
        need (! directory.exists() && directory.createDirectory().wasOk(), "Use a new package folder; existing/partial output is preserved.");
        auto manifest = manifestFor (sequence); juce::Array<juce::var> assets;
        const auto addAsset = [&] (const juce::File& file, const char* role)
        {
            auto asset = object(); put (asset, "file", file.getFileName()); put (asset, "role", role);
            put (asset, "sha256", juce::SHA256 (file).toHexString()); put (asset, "bytes", (double) file.getSize()); assets.add (asset);
        };
        for (int i = 0; i < 3; ++i)
        {
            const auto file = directory.getChildFile (referenceNames[i]);
            const auto& samples = sequence.references[(size_t) i].playbackSignal;
            writeMono (file, (int) samples.size(), [&] (int start, int count, float* output) { std::copy_n (samples.data() + start, count, output); }, cancel);
            addAsset (file, "reference");
        }
        for (const auto& mapping : sequence.mapping)
        {
            cancellation (cancel);
            const auto file = directory.getChildFile (juce::String (mapping.channelId) + "-stem.wav");
            writeMono (file, sequence.totalSamples, [&] (int start, int count, float* output)
            {
                for (const auto& event : sequence.events)
                {
                    if (event.outputChannel != mapping.outputChannel) continue;
                    const auto& signal = layoutSweepEventSignal (sequence, event);
                    const int first = std::max (start, event.startSample);
                    const int end = std::min (start + count, event.startSample + (int) signal.size());
                    if (first < end) std::copy_n (signal.data() + first - event.startSample, end - first, output + first - start);
                }
            }, cancel);
            addAsset (file, "PCM stem");
        }
        put (manifest, "assets", assets);
        need (directory.getChildFile ("layout-sweep.json").replaceWithText (juce::JSON::toString (manifest, true)), "Could not write the sequence manifest.");
        // An encoder handoff is distinct from a consumer Atmos bitstream. Keep
        // explicit Dolby input identities independent of interface output order.
        juce::var authoring (new juce::DynamicObject());
        put (authoring, "format", "sparc-atmos-encoder-handoff");
        put (authoring, "version", 1);
        put (authoring, "encodedAtmosFile", false);
        put (authoring, "referenceManifestSha256", juce::SHA256 (directory.getChildFile ("layout-sweep.json")).toHexString());
        put (authoring, "encoderDocumentation", "https://docs.aws.amazon.com/mediaconvert/latest/ug/using-dolby-atmos-encoding.html");
        put (authoring, "encoding", "Dolby Digital Plus JOC (Atmos), MP4; external encoder required");
        put (authoring, "gainPolicy", "MediaConvert Atmos automatically normalizes audio. Measure the complete playback chain; do not assume absolute source gain survives.");
        put (authoring, "timelinePolicy", "Keep identical stem start times and duration, including both reference markers. No individual stem normalization.");
        put(authoring,"geometryPolicy","Encoder selectors retain original channel roles. Measured angles in layout-sweep.json describe the physical installation; they do not retarget an AVR decoder or establish its actual speaker routing.");
        const std::array<const char*,16> sourceIds { "FL","FR","FC","LFE","SL","SR","BL","BR","FWL","FWR","TFL","TFR","TML","TMR","TBL","TBR" };
        const std::array<const char*,16> dolbyIds { "L","R","C","LFE","Ls","Rs","Lrs","Rrs","Lw","Rw","Ltf","Rtf","Ltm","Rtm","Ltr","Rtr" };
        std::set<std::string> selected;
        const bool singleSub = std::count_if(sequence.layout.channels.begin(),sequence.layout.channels.end(),[](const auto& c){return c.isLfe;})==1
            && std::any_of(sequence.layout.channels.begin(),sequence.layout.channels.end(),[](const auto& c){return c.isLfe&&c.id=="SUB1";});
        for (const auto& channel : sequence.layout.channels) selected.insert (singleSub&&channel.id=="SUB1"?"LFE":channel.id);
        juce::String profile;
        for (const auto kind : { spatial::LayoutKind::atmos514, spatial::LayoutKind::atmos714, spatial::LayoutKind::atmos916 })
        {
            const auto candidate = spatial::makeLayout(kind);
            std::set<std::string> required;
            for (const auto& channel : candidate.channels) required.insert(channel.id);
            if (required == selected) profile = candidate.label;
        }
        put (authoring, "channelBasedEncodingSupported", profile.isNotEmpty());
        put (authoring, "channelBasedProfile", profile);
        if(profile.isEmpty())put(authoring,"channelBasedEncodingReason","This explicit physical-output layout is not one of the single-LFE encoder profiles. Multiple measured subwoofer outputs are not independent HDMI LFE tracks.");
        juce::Array<juce::var> selectors;
        if (profile.isNotEmpty()) for (size_t i=0; i<sourceIds.size(); ++i)
        {
            if (selected.count(sourceIds[i]) == 0) continue;
            juce::var item (new juce::DynamicObject());
            const auto actualId = singleSub&&juce::String(sourceIds[i])=="LFE"?juce::String("SUB1"):juce::String(sourceIds[i]);
            const auto name = actualId + "-stem.wav";
            put (item, "selectorIndex", selectors.size()+1);
            put (item, "direction", actualId); put (item, "encoderChannel", dolbyIds[i]); put (item, "file", name);
            put (item, "sha256", juce::SHA256(directory.getChildFile(name)).toHexString());
            selectors.add(item);
        }
        put (authoring, "orderedMonoSelectors", selectors);
        need (directory.getChildFile("atmos-authoring.json").replaceWithText(juce::JSON::toString(authoring,true)),
              "Could not write Atmos encoder handoff.");
        need (directory.getChildFile ("README.txt").replaceWithText (
            "SPARC DSP layout sweep PCM authoring package\n\nThese are PCM stems, NOT an encoded Dolby Atmos file.\n"
            "A separately supplied Atmos authoring/encoding workflow must map each named stem to its intended direction.\n"
            "For 5.1.4 / 7.1.4 / 9.1.6, atmos-authoring.json lists the documented external mono-selector order and hashes.\n"
            "AWS MediaConvert can encode these profiles to DD+ JOC MP4; this export does not upload files or submit a paid job.\n"
            "MediaConvert automatically normalizes Atmos audio. Retain its settings; absolute acoustic gain includes encoder and AVR changes.\n"
            "On Windows after encoding, select mpv.exe, the encoded file and the receiver HDMI output in SPARC; Check bitstream, then Play and record.\n"
            "Preserve start time, duration and relative digital gain; do not normalize individual stems.\n"
            "The manifest records zero-based device/authoring routes, not a Dolby bed-channel order.\n"
            "Record one omni or two ear microphones continuously through both reference markers.\n"
            "Import the recording with this original package. The fixed reference speaker defines one shared time origin.\n"
            "LFE uses its own low-band sweep. Bass management, room correction, loudness metadata and decoder rendering\n"
            "can change measured paths: retain those settings as part of measurement provenance.\n"
            "Actual encoded playback and decoder channel isolation require separate physical verification.\n"), "Could not write package instructions.");
        error.clear(); return true;
    }
    catch (const std::exception& exception) { error = exception.what(); return false; }
}

LayoutSweepSequence loadLayoutSweepPackage (const juce::File& directory, juce::String& error, const LayoutSweepCancel& cancel)
{
    LayoutSweepSequence result;
    try
    {
        cancellation (cancel);
        const auto file = directory.getChildFile ("layout-sweep.json");
        need (file.existsAsFile() && file.getSize() <= 1024 * 1024, "Missing or oversized layout-sweep.json.");
        const auto root = juce::JSON::parse (file);
        need (root["format"].toString() == "sparc-layout-sweep" && integer (root, "version") == 1, "Unsupported layout sweep package.");
        const auto v = root["settings"]; LayoutSweepSettings settings;
        settings.sampleRate = number (v, "sampleRate"); settings.durationSeconds = number (v, "durationSeconds");
        settings.startHz = number (v, "startHz"); settings.endHz = number (v, "endHz");
        settings.lfeStartHz = number (v, "lfeStartHz"); settings.lfeEndHz = number (v, "lfeEndHz");
        settings.levelDb = number (v, "levelDb"); settings.initialSilenceSeconds = number (v, "initialSilenceSeconds");
        settings.tailSeconds = number (v, "tailSeconds"); settings.responseSamples = integer (v, "responseSamples");
        settings.responsePreSamples = integer (v, "responsePreSamples"); settings.referenceChannelId = v["referenceChannelId"].toString().toStdString();
        spatial::SpatialLayout layout; layout.id = root["layoutId"].toString().toStdString(); layout.label = root["layoutLabel"].toString().toStdString();
        const auto* directions = root["directions"].getArray();
        need (directions != nullptr && ! directions->isEmpty() && directions->size() <= 32, "Invalid package directions.");
        std::vector<LayoutSweepMapping> mapping;
        for (const auto& direction : *directions)
        {
            spatial::SpeakerDirection d; d.id = direction["channelId"].toString().toStdString(); d.label = direction["label"].toString().toStdString();
            need(!direction.hasProperty("sourceRoleId")||direction["sourceRoleId"].toString()==juce::String(d.id),"Physical speaker position must retain the original source/AVR role.");
            d.azimuthDegrees = number (direction, "azimuthDegrees"); d.elevationDegrees = number (direction, "elevationDegrees");
            d.distanceMetres = number (direction, "distanceMetres"); need (direction["isLfe"].isBool(), "Invalid LFE role."); d.isLfe = (bool) direction["isLfe"];
            mapping.push_back ({ d.id, integer (direction, "outputChannel"), direction.hasProperty("measurementTrimDb") ? number(direction,"measurementTrimDb") : 0.0 }); layout.channels.push_back (std::move (d));
        }
        result = prepareLayoutSweepSequence (layout, mapping, settings); need ((bool) result, result.error);
        const auto expected = manifestFor (result);
        need (integer (root, "totalSamples") == result.totalSamples
              && juce::JSON::toString (root["events"], true) == juce::JSON::toString (expected["events"], true), "Manifest event timeline disagrees with its sweep definition.");
        const auto* assets = root["assets"].getArray();
        need (assets != nullptr && assets->size() == 3 + (int) mapping.size(), "Missing package assets.");
        std::set<juce::String> seen;
        for (const auto& asset : *assets)
        {
            cancellation (cancel);
            const auto name = asset["file"].toString();
            bool known = false; for (const auto* reference : referenceNames) known |= name == reference;
            for (const auto& m : mapping) known |= name == juce::String (m.channelId) + "-stem.wav";
            need (known && seen.insert (name).second, "Unknown or duplicate package asset.");
            const auto assetFile = directory.getChildFile (name);
            need (assetFile.existsAsFile() && assetFile.getSize() == number (asset, "bytes")
                  && juce::SHA256 (assetFile).toHexString() == asset["sha256"].toString(), "Package asset hash/length mismatch: " + name);
        }
        std::array<std::vector<float>, 3> references;
        for (int i = 0; i < 3; ++i)
        {
            auto samples = readWav (directory.getChildFile (referenceNames[i]), rate * 10, cancel);
            need (samples.size() == 1, "Expected a mono sweep reference.");
            references[(size_t) i] = std::move (samples.front());
        }
        const auto matches = [&references] (const LayoutSweepSequence& candidate)
        {
            for (size_t i = 0; i < references.size(); ++i)
                if (references[i] != candidate.references[i].playbackSignal) return false;
            return true;
        };
        // Older manifests rounded the slider's binary 0.1 s increments. Only accept
        // a reconstructed duration if every stored reference still matches exactly.
        if (! matches (result))
        {
            const auto sliderDuration = std::round (settings.durationSeconds * 10.0) * 0.1;
            need (std::abs (sliderDuration - settings.durationSeconds) < 1.e-12,
                  "Exact reference WAV differs from the declared generated excitation.");
            settings.durationSeconds = sliderDuration;
            auto candidate = prepareLayoutSweepSequence (layout, mapping, settings);
            need (candidate && candidate.totalSamples == result.totalSamples && matches (candidate),
                  "Exact reference WAV differs from the declared generated excitation.");
            result = std::move (candidate);
        }
        error.clear();
    }
    catch (const std::exception& exception) { error = exception.what(); result.error = error; result.events.clear(); }
    return result;
}

bool layoutSweepChannelHasSignal (const std::vector<float>& response) noexcept
{
    BrirMeasurementProcessor::StageDiagnostics level;
    for (const auto sample : response)
    {
        if (! std::isfinite (sample)) return false;
        level.peakAbs = std::max (level.peakAbs, std::abs (sample));
    }
    return ! level.isNearZero();
}

LayoutSweepRecovery recoverLayoutSweepRecording (const LayoutSweepSequence& sequence,
    const std::vector<std::vector<float>>& recording, const LayoutSweepRecoveryOptions& options, const LayoutSweepCancel& cancel)
{
    LayoutSweepRecovery result;
    try
    {
        cancellation (cancel); validateSequence (sequence);
        need (recording.size() >= 1 && recording.size() <= 2 && ! recording[0].empty() && recording[0].size() <= maxSamples,
              "Recording must have one/two channels and be no longer than ten minutes.");
        size_t clipped = 0;
        for (const auto& channel : recording)
        {
            need (channel.size() == recording[0].size() && finite (channel), "Recording channels are incomplete or non-finite.");
            clipped += (size_t) std::count_if (channel.begin(), channel.end(), [] (float value) { return std::abs (value) >= 1.0f; });
        }
        need (std::isfinite (options.maxStartOffsetSeconds) && options.maxStartOffsetSeconds >= 0 && options.maxStartOffsetSeconds <= 30
              && std::isfinite (options.maxDriftPpm) && options.maxDriftPpm > 0 && options.maxDriftPpm <= 1000,
              "Invalid common-clock search bounds.");
        result.usedKnownClock = options.knownClock.has_value();
        if (options.knownClock) result.clock = *options.knownClock;
        else result.clock = detectCommonClock (sequence, recording[0], options, cancel);
        need (std::isfinite (result.clock.offsetSamples) && std::isfinite (result.clock.rateRatio)
              && result.clock.rateRatio > 0 && std::abs (result.clock.rateRatio - 1.0) * 1.0e6 <= options.maxDriftPpm,
              "Common recording clock is invalid or drift exceeds the configured bound.");
        result.referenceOriginSample = sequence.settings.responsePreSamples;
        const bool exactClock = result.clock.rateRatio == 1.0
            && result.clock.offsetSamples == std::floor (result.clock.offsetSamples);
        const CommonClockSampler sampler (result.clock.rateRatio);
        for (const auto& event : sequence.events)
        {
            if (event.kind != LayoutSweepEventKind::target) continue;
            cancellation (cancel);
            const auto& reference = layoutSweepEventSignal (sequence, event);
            const int count = (int) reference.size() + sequence.settings.responseSamples - 1;
            const double start = event.startSample - result.referenceOriginSample;
            const double first = result.clock.offsetSamples + start * result.clock.rateRatio;
            const double last = result.clock.offsetSamples + (start + count - 1) * result.clock.rateRatio;
            need (first >= (exactClock ? 0 : 31)
                  && last <= (double) recording[0].size() - (exactClock ? 1 : 33),
                  "Recording is truncated; full common-origin response and interpolation support is required.");
            LayoutSweepResponse response; const auto& m = sequence.mapping[(size_t) event.targetIndex];
            response.channelId = m.channelId; response.outputChannel = m.outputChannel; response.isLfe = event.referenceIndex == 1;
            for (const auto& channel : recording)
            {
                std::vector<float> capture ((size_t) count);
                for (int i = 0; i < count; ++i)
                {
                    const double position = first + i * result.clock.rateRatio;
                    capture[(size_t) i] = exactClock ? channel[(size_t) position] : sampler.sample (channel, position);
                }
                const auto ear = response.ears.size();
                const auto crossfeed = options.headphoneDiagonalOnly && recording.size() == 2
                    && ((response.channelId == "FL" && ear == 1) || (response.channelId == "FR" && ear == 0));
                response.ears.push_back (inverse (capture, reference, sequence.settings.responseSamples, cancel));
                if (! crossfeed && ! layoutSweepChannelHasSignal (response.ears.back()))
                    throw std::runtime_error ("Silent sweep response: " + response.channelId
                                              + ", input " + std::to_string (ear + 1) + ".");
            }
            result.responses.push_back (std::move (response));
        }
        need (result.responses.size() == sequence.mapping.size(), "Incomplete response set.");
        result.report = "Common clock offset " + juce::String (result.clock.offsetSamples, 4) + " samples; drift "
            + juce::String ((result.clock.rateRatio - 1.0) * 1.0e6, 3) + " ppm. Shared reference origin "
            + juce::String (result.referenceOriginSample) + " samples. Raw relative gain/timing retained; no per-path alignment, normalization or FDW. "
            "Response is calibrated only within each emitted sweep band. External Atmos encoding/decoder routing is not verified by deconvolution.";
        result.report += " Common clock conversion: " + juce::String (exactClock ? "exact integer samples." : "64-tap Blackman-windowed sinc, 1024 fractional phases; 20 kHz passband tested at +/-200 ppm.");
        result.report += " Samples at/above full scale: " + juce::String ((juce::int64) clipped) + ".";
        if (clipped > 0) result.report += " WARNING: recording may be clipped; recovered gain/phase cannot establish an undistorted acoustic response.";
    }
    catch (const std::exception& exception) { result.error = exception.what(); result.responses.clear(); }
    return result;
}

bool readLayoutSweepRecording (const juce::File& file, std::vector<std::vector<float>>& data,
                               juce::String& error, const LayoutSweepCancel& cancel)
{
    try { data = readWav (file, maxSamples, cancel); error.clear(); return true; }
    catch (const std::exception& exception) { data.clear(); error = exception.what(); return false; }
}
}
