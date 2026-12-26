#include "SpatialBrir.h"
#include "FftPlanCache.h"
#include "SourceOmniCorrection.h"
#include "Measurements/SourceCorrectionDesigner.h"
#include <juce_cryptography/juce_cryptography.h>
#include <cstdlib>
#include "Capture/BrirMeasurementProcessor.h"
#include "Brir/BrirConditioning.h"
#include "Dsp/FractionalDelay.h"
#include <algorithm>
#include <cmath>
#include <complex>
#include <set>

namespace xtc::spatial
{
namespace
{
constexpr size_t maximumInputSamples = 262144, maximumPreparedSamples = 1048576;
constexpr size_t maximumDirections = 32;
constexpr double sampleRate = 48000.0;
bool cancelled (const std::function<bool()>& callback) { return callback && callback(); }
bool finiteSignal (const std::vector<float>& x)
{
    return ! x.empty() && x.size() <= maximumPreparedSamples
        && std::all_of (x.begin(), x.end(), [] (float v) { return std::isfinite (v); });
}

juce::String validate (const StereoBrir& x, bool import)
{
    const auto& d = x.direction;
    if (d.id.trim().isEmpty() || ! std::isfinite (d.azimuthDegrees) || std::abs (d.azimuthDegrees) > 180.0
        || ! std::isfinite (d.elevationDegrees) || std::abs (d.elevationDegrees) > 90.0
        || ! std::isfinite (d.distanceMetres) || d.distanceMetres <= 0.0 || d.distanceMetres > 100.0)
        return "BRIR direction requires an ID, azimuth -180..180, elevation -90..90 and distance 0..100 m.";
    if (! std::isfinite (x.sampleRate) || std::abs (x.sampleRate-sampleRate) > 1.0e-6)
        return "Spatial BRIR inputs must be 48 kHz; sample-rate conversion is not implicit.";
    if (! finiteSignal (x.ears[0]) || ! finiteSignal (x.ears[1]) || x.ears[0].size() != x.ears[1].size()
        || x.ears[0].size() < 64 || (import && x.ears[0].size() > maximumInputSamples))
        return "BRIR ears require equal, finite support of 64..262144 samples on import.";
    if (! x.omnidirectionalImpulse.empty() && ! finiteSignal (x.omnidirectionalImpulse))
        return "Omnidirectional response contains invalid samples.";
    return {};
}

bool readChannels (const juce::File& file, juce::AudioFormatManager& manager,
                   const std::vector<int>& channels, std::vector<std::vector<float>>& result,
                   double& rate, juce::String& error, int prefixSamples = 0,
                   juce::int64* sourceSamples = nullptr, const std::function<bool()>& shouldCancel = {},
                   const juce::String& expectedSha256 = {})
{
    if(prefixSamples!=0&&(prefixSamples<64||prefixSamples>(int)maximumInputSamples))
    {error="Invalid BRIR prefix length.";return false;}
    juce::MemoryBlock verifiedBytes;
    std::unique_ptr<juce::AudioFormatReader> reader;
    if(expectedSha256.isNotEmpty())
    {
        if(cancelled(shouldCancel)){error="BRIR import cancelled.";return false;}
        // A single hashed measurement can contain 64 float32 paths as well
        // as RIFF metadata. Read a bounded snapshot from one open handle.
        juce::FileInputStream stream(file);
        const auto bytes=stream.getTotalLength();
        if(!stream.openedOk() || bytes<=0 || bytes>65ll*1024*1024
            || stream.readIntoMemoryBlock(verifiedBytes,(int)bytes)!=(size_t)bytes || !stream.isExhausted()
            || juce::SHA256(verifiedBytes).toHexString()!=expectedSha256)
        {error="Renderer response hash mismatch: "+file.getFullPathName();return false;}
        reader.reset(manager.createReaderFor(std::make_unique<juce::MemoryInputStream>(verifiedBytes,false)));
    }
    else reader.reset(manager.createReaderFor(file));
    if (! reader) { error = "Unable to read impulse file: " + file.getFullPathName(); return false; }
    if (std::abs (reader->sampleRate-sampleRate) > 1.0e-6 || reader->lengthInSamples < 64
        || (prefixSamples==0&&reader->lengthInSamples > (juce::int64) maximumInputSamples) || reader->numChannels > 64)
    { error = "Impulse file must be 48 kHz, 64..262144 samples and at most 64 channels."; return false; }
    for (const auto c : channels)
        if (c < 0 || (unsigned int) c >= reader->numChannels)
        { error = "Requested impulse channel does not exist."; return false; }
    if(sourceSamples!=nullptr)*sourceSamples=reader->lengthInSamples;
    const int samples=(int)std::min(reader->lengthInSamples,(juce::int64)(prefixSamples>0?prefixSamples:maximumInputSamples));
    juce::AudioBuffer<float> audio ((int) reader->numChannels, std::min(4096,samples));
    result.assign(channels.size(),std::vector<float>((size_t)samples));
    for(int offset=0;offset<samples;offset+=audio.getNumSamples())
    {
        if(cancelled(shouldCancel)){error="BRIR import superseded.";return false;}
        const int count=std::min(audio.getNumSamples(),samples-offset);
        if (! reader->read (audio.getArrayOfWritePointers(), audio.getNumChannels(), offset, count))
        { error = "Impulse file read failed."; return false; }
        for(size_t c=0;c<channels.size();++c)
            std::copy_n(audio.getReadPointer(channels[c]),count,result[c].begin()+offset);
    }
    for(const auto& channel:result)
        if(!finiteSignal(channel)){error="Impulse file contains non-finite samples.";return false;}
    rate = reader->sampleRate;
    error.clear();
    return true;
}

BrirMeasurementProcessor::SweepArrivalDetection peak (const std::vector<float>& x, double minimumSnr)
{
    BrirMeasurementProcessor::SweepArrivalSearchSettings settings;
    // Keep the complete peak search but derive noise from pre-arrival support
    // when available, rather than labelling the sample-zero epsilon as noise.
    const auto expected = std::max (0, findPeakIndex (x)-480);
    settings.minimumRouteDelaySamples = -expected;
    settings.maximumRouteDelaySamples = (int) x.size()-1-expected;
    settings.minimumSnrDb = minimumSnr;
    settings.requireCompetingPeakSeparation = false; // Same strongest-target policy as room measurements.
    settings.adaptCompetingPeakExclusionToResponse = true;
    settings.requireResponseClusterSnr = true;
    return BrirMeasurementProcessor::analyseDeconvolvedSweepArrival (x, sampleRate, expected, settings);
}

// Shortest ray to a rigid sphere surface: direct ray on visible hemisphere,
// tangent ray plus great-circle arc on shadow side. This estimates arrival,
// not the full frequency-dependent diffraction transfer function.
double spherePath (double distance, double radius, double cosine)
{
    if (cosine >= radius/distance)
        return std::sqrt (distance*distance+radius*radius-2.0*distance*radius*cosine);
    return std::sqrt (distance*distance-radius*radius)
         + radius*(std::acos (std::clamp (cosine, -1.0, 1.0))-std::acos (radius/distance));
}

std::vector<float> shifted (const std::vector<float>& x, double delay, size_t length)
{
    if (x.empty() || x.size() > length || length > maximumPreparedSamples
        || ! std::isfinite (delay) || delay < 0.0 || delay > (double) length) return {};
    std::vector<float> padded (length, 0.0f);
    std::copy (x.begin(), x.end(), padded.begin());
    const auto rounded = std::round (delay);
    if (std::abs (delay-rounded) < 1.0e-8)
    {
        std::fill (padded.begin(), padded.end(), 0.0f);
        const auto n = (size_t) rounded;
        if (n+x.size() > length) return {};
        std::copy (x.begin(), x.end(), padded.begin()+(std::ptrdiff_t) n);
        return padded;
    }
    return dsp::applyFractionalDelaySamples (padded, delay);
}

std::vector<float> convolve (const std::vector<float>& a, const std::vector<float>& b)
{
    if (a.empty() || b.empty() || a.size()+b.size()-1 > maximumPreparedSamples) return {};
    const auto length = a.size()+b.size()-1;
    int fftSize = 1, order = 0;
    while ((size_t) fftSize < length) { fftSize *= 2; ++order; }
    const FftPlanCache::Lease fftPlan(order);const auto& fft=fftPlan.fft();
    std::vector<std::complex<float>> time ((size_t) fftSize), left ((size_t) fftSize), right ((size_t) fftSize);
    for (size_t i = 0; i < a.size(); ++i) time[i] = a[i];
    fft.perform (time.data(), left.data(), false);
    std::fill (time.begin(), time.end(), std::complex<float> {});
    for (size_t i = 0; i < b.size(); ++i) time[i] = b[i];
    fft.perform (time.data(), right.data(), false);
    for (int i = 0; i < fftSize; ++i) left[(size_t) i] *= right[(size_t) i];
    fft.perform (left.data(), time.data(), true);
    std::vector<float> result (length);
    for (size_t i = 0; i < length; ++i) result[i] = time[i].real();
    return finiteSignal (result) ? result : std::vector<float> {};
}
double medianLevel (std::vector<double> values)
{
    std::sort (values.begin(), values.end());
    return 0.5*(values[(values.size()-1)/2]+values[values.size()/2]);
}

std::optional<double> estimateBassLevel (const PreparedSpatialBrir& source, double cutoffHz,
                                         const std::function<bool()>& shouldCancel, juce::String& error, bool timedOnly = true)
{
    std::vector<double> earLevels;
    const auto lowHz = std::max (20.0, cutoffHz/std::sqrt (2.0));
    const auto highHz = cutoffHz*std::sqrt (2.0);
    // Fixed physical-Hz resolution prevents a short impulse's coarse FFT grid
    // from turning a broad crossover estimate into a single-bin measurement.
    for (size_t direction = 0; direction < source.responses.size(); ++direction)
    {
        const auto& entry = source.responses[direction];
        if (entry.direction.lowFrequencyEffects || (timedOnly && ! source.timing[direction].valid)) continue;
        for (const auto& ear : entry.ears)
        {
            if (cancelled (shouldCancel)) { error = "Bass level estimation cancelled."; return {}; }
            int fftSize = 65536, order = 16;
            while ((size_t) fftSize < ear.size()) { fftSize *= 2; ++order; }
            const FftPlanCache::Lease fftPlan(order);const auto& fft=fftPlan.fft();
            std::vector<std::complex<float>> time ((size_t) fftSize), spectrum ((size_t) fftSize);
            for (size_t n = 0; n < ear.size(); ++n) time[n] = ear[n];
            fft.perform (time.data(), spectrum.data(), false);
            const auto binHz = sampleRate/fftSize;
            std::vector<double> localLevels;
            for (int anchor = 0; anchor < 17; ++anchor)
            {
                const auto frequency = lowHz*std::pow (highHz/lowHz, anchor/16.0);
                const auto bandLow = frequency*std::pow (2.0, -1.0/12.0);
                const auto bandHigh = frequency*std::pow (2.0, 1.0/12.0);
                const auto first = std::max (1, (int) std::floor (bandLow/binHz-0.5));
                const auto last = std::min (fftSize/2-1, (int) std::ceil (bandHigh/binHz+0.5));
                double power = 0.0, width = 0.0;
                for (int bin = first; bin <= last; ++bin)
                {
                    const auto overlap = std::max (0.0, std::min (bandHigh, (bin+0.5)*binHz)
                                                      -std::max (bandLow, (bin-0.5)*binHz));
                    // Compute in double: tiny/large but finite BRIR scale must
                    // not underflow/overflow a float power accumulation.
                    const std::complex<double> value = spectrum[(size_t) bin];
                    power += overlap*std::norm (value); width += overlap;
                }
                if (! std::isfinite (power) || width <= 0.0)
                { error = "Cannot estimate a finite bass level near the crossover."; return {}; }
                if (power > 0.0) localLevels.push_back (10.0*std::log10 (power/width));
            }
            if (localLevels.size() < 9)
            { error = entry.direction.id + ": insufficient non-silent crossover response for bass matching."; return {}; }
            earLevels.push_back (medianLevel (std::move (localLevels)));
        }
    }
    if (earLevels.empty()) { error = "Bass matching needs a usable non-LFE direction."; return {}; }
    const auto level = medianLevel (std::move (earLevels));
    if (! std::isfinite (level) || level < -120.0 || level > 24.0)
    { error = "Estimated bass level is outside the supported -120..24 dB range; check measurement scale."; return {}; }
    return level;
}
} // namespace

BrirDirectArrival detectBrirDirectArrival (const std::vector<float>& source, double minimumSnrDb,
                                           const std::function<bool()>& shouldCancel)
{
    BrirDirectArrival result;
    const auto fail = [&](const juce::String& why) { result.error = why; return result; };
    if (source.size() < 64 || !finiteSignal(source) || !std::isfinite(minimumSnrDb)
        || minimumSnrDb < 0.0 || minimumSnrDb > 80.0)
        return fail("Invalid direct-onset response or SNR setting.");
    if (cancelled(shouldCancel)) return fail("Direct-onset detection cancelled.");
    result.globalPeakSample = findPeakIndex(source);
    const double maximum = std::abs((double)source[(size_t)result.globalPeakSample]);
    if (!(maximum > 0.0)) return fail("No non-silent direct-sound response.");
    std::vector<float> normalised(source.size());
    for (size_t i=0;i<source.size();++i)
    {
        if ((i & 4095u)==0 && cancelled(shouldCancel)) return fail("Direct-onset detection cancelled.");
        normalised[i]=(float)(source[i]/maximum);
    }
    constexpr int envelopeSamples=12, prefixSamples=32, peakWindowSamples=240;
    std::vector<double> energy(source.size()-envelopeSamples+1);
    double rolling=0.0, maximumEnergy=0.0, prefixEnergy=0.0;
    for (int i=0;i<prefixSamples;++i) prefixEnergy+=(double)normalised[(size_t)i]*normalised[(size_t)i];
    for (int i=0;i<envelopeSamples;++i) rolling+=(double)normalised[(size_t)i]*normalised[(size_t)i];
    for (size_t start=0;start<energy.size();++start)
    {
        if ((start & 4095u)==0 && cancelled(shouldCancel)) return fail("Direct-onset detection cancelled.");
        if (start>0)
        {
            const double old=normalised[start-1], next=normalised[start+envelopeSamples-1];
            rolling+=next*next-old*old;
        }
        energy[start]=std::max(0.0,rolling/envelopeSamples);
        maximumEnergy=std::max(maximumEnergy,energy[start]);
    }
    // -30 dB relative envelope gate plus the requested noise margin. A quiet
    // prefix is required; a clipped onset must not be replaced by a later peak.
    const double threshold=std::max(maximumEnergy*0.001,
        prefixEnergy/prefixSamples*std::pow(10.0,minimumSnrDb/10.0));
    if (!(threshold>0.0)) return fail("No credible direct-sound energy rise.");
    const double amplitudeGate=std::sqrt(threshold);
    for (size_t start=0;start<energy.size();++start)
    {
        if (energy[start]<threshold) continue;
        for (int i=0;i<envelopeSamples;++i)
            if (std::abs(normalised[start+(size_t)i])>=amplitudeGate)
            { result.onsetSample=(int)start+i; break; }
        if (result.onsetSample>=0) break;
    }
    if (result.onsetSample<prefixSamples)
        return fail("No reliable onset after a quiet prefix; retain at least 32 pre-arrival samples.");
    const int last=std::min((int)source.size()-1,result.onsetSample+peakWindowSamples);
    BrirMeasurementProcessor::SweepArrivalSearchSettings settings;
    settings.maximumRouteDelaySamples=last-result.onsetSample;
    settings.minimumSnrDb=minimumSnrDb;
    settings.requireCompetingPeakSeparation=false;
    settings.adaptCompetingPeakExclusionToResponse=true;
    settings.requireResponseClusterSnr=true;
    const auto selected=BrirMeasurementProcessor::analyseDeconvolvedSweepArrival(
        normalised,sampleRate,result.onsetSample,settings);
    if (!selected.valid) return fail("Direct onset + 5 ms peak: "+selected.rejectionReason);
    result.peakSample=(int)std::llround(selected.detectedSample);
    const int noiseEnd=result.onsetSample-envelopeSamples;
    const int noiseStart=std::max(0,noiseEnd-2400);
    double noisePower=0.0;
    for(int i=noiseStart;i<noiseEnd;++i)noisePower+=(double)normalised[(size_t)i]*normalised[(size_t)i];
    const double noiseRms=std::sqrt(noisePower/std::max(1,noiseEnd-noiseStart));
    const double localSnr=20.0*std::log10(std::max(1.e-30,std::abs((double)normalised[(size_t)result.peakSample]))/std::max(1.e-30,noiseRms));
    result.snrDb=std::min(selected.snrDb,localSnr);
    if(result.snrDb<minimumSnrDb)return fail("Direct-onset peak is below the local pre-arrival SNR threshold.");
    result.confidence=std::min(selected.confidence,std::clamp(localSnr/24.0,0.0,1.0));
    if(cancelled(shouldCancel))return fail("Direct-onset detection cancelled.");
    return result;
}

std::optional<double> estimateSpatialBassReferenceLevel (const PreparedSpatialBrir& source, double centreHz,
    juce::String& error, const std::function<bool()>& shouldCancel)
{
    error.clear();
    if (! source || source.responses.size() > maximumDirections || ! std::isfinite (centreHz) || centreHz < 20.0 || centreHz > 300.0)
    { error = "Invalid spatial bass reference input."; return {}; }
    for (const auto& response : source.responses)
        if (const auto issue = validate (response, false); issue.isNotEmpty()) { error = issue; return {}; }
    return estimateBassLevel (source, centreHz, shouldCancel, error, false);
}

StereoBrirLoadResult loadStereoBrir (const SpatialDirection& direction, const juce::File& file,
                                    juce::AudioFormatManager& manager, int left, int right,
                                    int prefixSamples, const std::function<bool()>& shouldCancel,
                                    const juce::String& expectedSha256)
{
    StereoBrirLoadResult result;
    result.response.direction = direction;
    if (left == right) { result.error = "Left and right ear must use distinct file channels."; return result; }
    std::vector<std::vector<float>> channels;
    if (! readChannels (file, manager, { left, right }, channels, result.response.sampleRate, result.error,
                        prefixSamples, &result.sourceSamples, shouldCancel, expectedSha256)) return result;
    result.response.ears = { std::move (channels[0]), std::move (channels[1]) };
    result.error = validate (result.response, true);
    return result;
}

bool loadOmnidirectionalImpulse (StereoBrir& destination, const juce::File& file,
                                juce::AudioFormatManager& manager, juce::String& error, int channel)
{
    std::vector<std::vector<float>> channels;
    double rate = 0.0;
    if (! readChannels (file, manager, { channel }, channels, rate, error)) return false;
    if (std::abs (destination.sampleRate-rate) > 1.0e-6)
    { error = "Omnidirectional and binaural sample rates differ."; return false; }
    destination.omnidirectionalImpulse = std::move (channels[0]);
    return true;
}

static PreparedSpatialBrir alignBrirHeadCentresImpl (const std::vector<StereoBrir>& source,
                                         const HeadCentreSettings& settings,
                                         const std::function<bool()>& shouldCancel, bool importing,
                                         const acoustic::EtcSettings& etc = {})
{
    PreparedSpatialBrir result;
    if (source.empty() || source.size() > maximumDirections)
    { result.error = "Head-centre alignment requires 1..32 measured directions."; return result; }
    if (! std::isfinite (settings.earSpacingCm) || settings.earSpacingCm < 8.0 || settings.earSpacingCm > 30.0
        || ! std::isfinite (settings.speedOfSoundMetresPerSecond) || settings.speedOfSoundMetresPerSecond < 300.0
        || settings.speedOfSoundMetresPerSecond > 380.0 || ! std::isfinite (settings.minimumSnrDb)
        || settings.minimumSnrDb < 0.0 || settings.minimumSnrDb > 80.0
        || !validHeadphoneItdPolicy(settings.itdPolicy)
        || settings.guardSamples < 32 || settings.guardSamples > 4096)
    { result.error = "Invalid head geometry, arrival threshold or alignment guard."; return result; }
    std::set<juce::String> ids;
    double latestCentre = 0.0;
    size_t commonLength = 0;
    for (const auto& response : source)
    {
        if (cancelled (shouldCancel)) { result.error = "BRIR preparation cancelled."; return result; }
        if (const auto error = validate (response, importing); error.isNotEmpty()) { result.error = error; return result; }
        if (! ids.insert (response.direction.id).second)
        { result.error = "Duplicate BRIR direction ID: " + response.direction.id; return result; }
        BrirTimingReport report;
        report.directionId = response.direction.id;
        if (response.direction.lowFrequencyEffects)
        {
            report.warning = "LFE retained without direct-sound alignment; not usable as a directional inverse control path.";
            result.timing.push_back (report);
            continue;
        }
        const auto radius = settings.earSpacingCm * 0.005;
        const auto& direction = response.direction;
        if (direction.distanceMetres <= radius)
        { result.error = direction.id + ": source must lie outside the head sphere."; return result; }
        const auto sourceLeft = std::sin (juce::degreesToRadians (direction.azimuthDegrees))
                              * std::cos (juce::degreesToRadians (direction.elevationDegrees));
        for (size_t ear = 0; ear < 2; ++ear)
        {
            auto detected = BrirMeasurementProcessor::SweepArrivalDetection {};
            if (settings.directSoundWindow)
            {
                const auto arrival=detectBrirDirectArrival(response.ears[ear],settings.minimumSnrDb,shouldCancel);
                if(!arrival){result.error=direction.id+" "+(ear==0?"left":"right")+": "+arrival.error;return result;}
                detected.valid=true;detected.detectedSample=arrival.peakSample;
                detected.confidence=arrival.confidence;
                report.directSoundWindow=true;report.directOnsetSamples[ear]=arrival.onsetSample;
                report.globalPeakSamples[ear]=arrival.globalPeakSample;
                if(arrival.globalPeakSample!=arrival.peakSample)
                    report.warning="A larger later peak was excluded by the direct-onset + 5 ms timing window; the complete response is retained.";
            }
            else detected=peak(response.ears[ear], settings.minimumSnrDb);
            if (! detected.valid || detected.detectedSample < 1.0
                || detected.detectedSample > (double) response.ears[ear].size()-2.0)
            { result.error = direction.id + ": unusable ear arrival: " + detected.rejectionReason; return result; }
            report.directPeakSamples[ear] = detected.detectedSample;
            report.confidence[ear] = detected.confidence;
            report.modelEarOffsetSamples[ear] = (spherePath (direction.distanceMetres, radius,
                                                        ear == 0 ? sourceLeft : -sourceLeft)-direction.distanceMetres)
                                              * sampleRate/settings.speedOfSoundMetresPerSecond;
            report.estimatedHeadCentreSample += 0.5*(report.directPeakSamples[ear]-report.modelEarOffsetSamples[ear]);
            if (detected.ambiguousPeak) report.warning = "Strongest measured peak selected; competing reflections may bias head-centre timing.";
        }
        report.measuredItdSamples = report.directPeakSamples[1]-report.directPeakSamples[0];
        if (std::abs (report.measuredItdSamples) > sampleRate*0.002)
        { result.error = direction.id + ": ear arrival difference exceeds 2 ms; check channel mapping and peaks."; return result; }
        report.targetItdSamples = report.measuredItdSamples;
        report.timingSource = "Measured ITD retained";
        report.valid = true;
        latestCentre = std::max (latestCentre, report.estimatedHeadCentreSample);
        result.timing.push_back (report);
    }
    result.effectiveEarSpacingCm = settings.earSpacingCm;
    result.itdSymmetrised = settings.symmetriseItd;
    if (settings.symmetriseItd)
    {
        const auto lateral = [] (const SpatialDirection& d)
        { return std::sin (juce::degreesToRadians (d.azimuthDegrees))*std::cos (juce::degreesToRadians (d.elevationDegrees)); };
        const auto appendWarning = [] (BrirTimingReport& r, const juce::String& text)
        { if (r.warning.isNotEmpty()) r.warning += " "; r.warning += text; };
        std::vector<int> mirror (source.size(), -1);
        std::vector<double> distances (source.size()), measuredMagnitudes (source.size());
        for (size_t i = 0; i < source.size(); ++i)
        {
            distances[i] = source[i].direction.distanceMetres;
            measuredMagnitudes[i] = std::abs (result.timing[i].measuredItdSamples);
            if (! result.timing[i].valid || std::abs (lateral (source[i].direction)) < 1.0e-6) continue;
            for (size_t j = 0; j < source.size(); ++j)
                if (i != j && result.timing[j].valid
                    && std::abs (source[i].direction.azimuthDegrees+source[j].direction.azimuthDegrees) < 0.01
                    && std::abs (source[i].direction.elevationDegrees-source[j].direction.elevationDegrees) < 0.01)
                {
                    if (mirror[i] >= 0)
                    { result.error = source[i].direction.id + ": more than one mirrored direction; use unique layout directions."; return result; }
                    mirror[i] = (int) j;
                }
            if (mirror[i] >= 0)
            {
                const auto j = (size_t) mirror[i];
                measuredMagnitudes[i] = 0.5*(measuredMagnitudes[i]+std::abs (result.timing[j].measuredItdSamples));
                distances[i] = 0.5*(distances[i]+source[j].direction.distanceMetres);
            }
            if (result.timing[i].measuredItdSamples*lateral (source[i].direction) < -1.0)
                appendWarning (result.timing[i], "Measured ITD sign opposes the layout; check ear mapping/peaks. Target uses the layout sign.");
        }
        // Invert the finite-distance ray model for each informative direction,
        // then use the median diameter. A mirror pair contributes once, without
        // inventing a second observation. Impossible sizes are not clamped fits.
        std::vector<double> radii;
        std::vector<std::pair<size_t,double>> pairedRadiusObservations;
        for (size_t i = 0; i < source.size(); ++i)
        {
            if (cancelled (shouldCancel)) { result.error = "Head model fitting cancelled."; return result; }
            const auto side = std::abs (lateral (source[i].direction));
            if (! result.timing[i].valid || side < 0.1 || (mirror[i] >= 0 && (size_t) mirror[i] < i)) continue;
            const auto itdAt = [&] (double r)
            { return (spherePath (distances[i], r, -side)-spherePath (distances[i], r, side))*sampleRate/settings.speedOfSoundMetresPerSecond; };
            double low = 0.04, high = std::min (0.15, distances[i]*0.99);
            const auto observed = measuredMagnitudes[i];
            if (high <= low || observed < itdAt (low) || observed > itdAt (high))
            {
                appendWarning (result.timing[i], "ITD is outside the 8..30 cm equivalent-head fit; excluded from head-size estimation.");
                continue;
            }
            for (int iteration = 0; iteration < 48; ++iteration)
            {
                const auto middle = 0.5*(low+high);
                if (itdAt (middle) < observed) low = middle; else high = middle;
            }
            radii.push_back (0.5*(low+high));
            if(mirror[i]>=0)
            {
                const auto j=(size_t)mirror[i];
                const bool reliable=std::min({result.timing[i].confidence[0],result.timing[i].confidence[1],
                    result.timing[j].confidence[0],result.timing[j].confidence[1]})>=.5;
                if(reliable && result.timing[i].measuredItdSamples*lateral(source[i].direction)>=0
                    && result.timing[j].measuredItdSamples*lateral(source[j].direction)>=0)
                    pairedRadiusObservations.emplace_back(i,0.5*(low+high));
            }
        }
        if (! radii.empty())
        {
            result.effectiveEarSpacingCm = 200.0*medianLevel (std::move (radii));
            result.headModelFitted = true;
        }
        const auto radius = result.effectiveEarSpacingCm*0.005;
        latestCentre = 0.0;
        for (size_t i = 0; i < source.size(); ++i)
        {
            auto& report = result.timing[i];
            if (! report.valid) continue;
            if (distances[i] <= radius)
            { result.error = report.directionId + ": source must lie outside the fitted head sphere."; return result; }
            const auto side = lateral (source[i].direction);
            const auto left = (spherePath (distances[i], radius, side)-distances[i])*sampleRate/settings.speedOfSoundMetresPerSecond;
            const auto right = (spherePath (distances[i], radius, -side)-distances[i])*sampleRate/settings.speedOfSoundMetresPerSecond;
            const auto centreOffset = 0.5*(left+right);
            if (std::abs (side) < 1.0e-6)
            { report.targetItdSamples = 0.0; report.timingSource = "Median-plane symmetry"; }
            else if (mirror[i] >= 0)
            {
                report.targetItdSamples = std::copysign (measuredMagnitudes[i], side);
                report.timingSource = "Measured ITD mean with " + source[(size_t) mirror[i]].direction.id;
                report.pairedMeanItdSamples=report.targetItdSamples;
                if(settings.itdPolicy==HeadphoneItdPolicy::modelAssistedMean)
                {
                    // Hold out BOTH members of this pair. A bad pair cannot
                    // train the very model used to justify its own correction.
                    const auto j=(size_t)mirror[i];
                    std::vector<double> others;
                    for(const auto& observation:pairedRadiusObservations)
                        if(observation.first!=i && observation.first!=j)others.push_back(observation.second);
                    report.modelSupportPairs=(int)others.size();
                    juce::String reason="fewer than 3 independent reliable pairs";
                    if(others.size()>=3)
                    {
                        const auto fittedRadius=medianLevel(others);
                        std::vector<double> deviations;for(auto value:others)deviations.push_back(std::abs(value-fittedRadius));
                        const auto relativeSpread=1.4826*medianLevel(deviations)/fittedRadius;
                        const auto predicted=distances[i]<=fittedRadius?0.0:(spherePath(distances[i],fittedRadius,-std::abs(side))
                            -spherePath(distances[i],fittedRadius,std::abs(side)))*sampleRate/settings.speedOfSoundMetresPerSecond;
                        report.modelPredictedItdSamples=std::copysign(predicted,side);
                        reason="model fit is inconsistent across directions";
                        if(relativeSpread<.5 && distances[i]>fittedRadius)
                        {
                            // Model scatter is uncertainty, not evidence of a bad
                            // measurement. It raises the correction threshold and
                            // continuously lowers trust instead of a binary switch.
                            const auto tolerance=std::max({2.0,.1*predicted,relativeSpread*predicted});
                            const auto disagreement=std::abs(std::abs(report.measuredItdSamples)-std::abs(result.timing[j].measuredItdSamples));
                            const auto residual=std::abs(measuredMagnitudes[i]-predicted);
                            const auto need=std::clamp((std::max(disagreement,residual)-tolerance)/(2*tolerance),0.0,1.0);
                            report.modelWeight=.5*need/(1+std::pow(relativeSpread/.15,2));
                            const auto magnitude=(1-report.modelWeight)*measuredMagnitudes[i]+report.modelWeight*predicted;
                            report.targetItdSamples=std::copysign(magnitude,side);
                            reason=report.modelWeight>0?"independent head model supplements measured mean":"measured mean agrees within tolerance";
                        }
                    }
                    report.timingSource="Model-assisted mean: "+reason;
                }
            }
            else
            {
                report.targetItdSamples = right-left;
                report.timingSource = result.headModelFitted ? "Fitted equivalent head (unpaired direction)"
                                                            : "User head spacing (no usable ITD fit)";
            }
            report.modelEarOffsetSamples = { centreOffset-0.5*report.targetItdSamples,
                                              centreOffset+0.5*report.targetItdSamples };
            report.estimatedHeadCentreSample = 0.0;
            for (size_t ear = 0; ear < 2; ++ear)
            {
                const auto centre = report.directPeakSamples[ear]-report.modelEarOffsetSamples[ear];
                report.estimatedHeadCentreSample += 0.5*centre;
                latestCentre = std::max (latestCentre, centre);
            }
        }
    }
    result.analysis.resize(settings.retainAnalysis ? source.size() : 0);
    std::vector<size_t> crops(source.size(), 0);
    if (settings.removePreOnset)
    {
        if (!settings.directSoundWindow) { result.error="Prefix removal requires validated direct onsets."; return result; }
        latestCentre=0;
        for(size_t i=0;i<source.size();++i)
        {
            const auto& t=result.timing[i];
            if(!t.valid)continue;
            crops[i]=(size_t)std::max(0,std::min(t.directOnsetSamples[0],t.directOnsetSamples[1])-256);
            if(settings.symmetriseItd)
                for(size_t e=0;e<2;++e)latestCentre=std::max(latestCentre,t.directPeakSamples[e]-(double)crops[i]-t.modelEarOffsetSamples[e]);
            else latestCentre=std::max(latestCentre,t.estimatedHeadCentreSample-(double)crops[i]);
        }
    }
    result.commonHeadCentreSample = std::ceil (latestCentre)+(double) settings.guardSamples;
    for (size_t i = 0; i < source.size(); ++i)
    {
        auto& report = result.timing[i];
        // Net shift is relative to the original recording, including removed prefix.
        report.appliedShiftSamples = report.valid ? result.commonHeadCentreSample-report.estimatedHeadCentreSample
                                                 : (double) settings.guardSamples;
        for (size_t ear = 0; ear < 2; ++ear)
        {
            report.appliedEarShiftSamples[ear] = settings.symmetriseItd && report.valid
                ? result.commonHeadCentreSample+report.modelEarOffsetSamples[ear]-report.directPeakSamples[ear]
                : report.appliedShiftSamples;
            const double renderDelay=report.appliedEarShiftSamples[ear]+(double)crops[i];
            if(renderDelay<0 || !std::isfinite(renderDelay)){result.error="Invalid cropped head-centre delay.";return result;}
            commonLength = std::max (commonLength, source[i].ears[ear].size()-crops[i]
                          +(size_t) std::ceil (renderDelay)+(size_t) settings.guardSamples);
        }
        if(settings.retainAnalysis)
        {
            auto& qa=result.analysis[i];qa.before=source[i].ears;qa.removedPrefixSamples=(int)crops[i];
            double total=0,removed=0;
            for(const auto& ear:source[i].ears)for(size_t n=0;n<ear.size();++n){const double e=(double)ear[n]*ear[n];total+=e;if(n<crops[i])removed+=e;}
            qa.removedPrefixEnergyDb=10*std::log10(std::max(1.e-30,removed/std::max(1.e-30,total)));
        }
    }
    if (commonLength > maximumPreparedSamples)
    { result.error = "Aligned BRIR support exceeds the preparation capacity."; return result; }
    result.responses = source;
    if(settings.attenuateNoiseTail)
    {
        result.etcReport+="Linked-ear late-noise attenuation: first 100 ms after the later direct peak unchanged. Tail estimate may contain true room decay; optional attenuation, never a noise identification guarantee.\n";
        for(size_t i=0;i<source.size();++i)
        {
            if(!result.timing[i].valid)continue;
            auto& ears=result.responses[i].ears;
            const size_t n=std::min(ears[0].size(),ears[1].size());
            const size_t start=std::min(n,(size_t)std::ceil(std::max(result.timing[i].directPeakSamples[0],result.timing[i].directPeakSamples[1]))+4800);
            if(n<1024||start==n)continue;
            const size_t tail=std::max(start,n-std::min(n/10,(size_t)4800));
            std::vector<double> blocks;
            for(size_t k=tail;k+96<=n;k+=96){double e=0;for(size_t j=k;j<k+96;++j)for(const auto& ear:ears)e+=(double)ear[j]*ear[j];blocks.push_back(e/192);}
            if(blocks.empty())continue;
            const double floor=medianLevel(blocks);if(floor<=0)continue;
            double before=0,after=0,gain=1;
            for(const auto& ear:ears)for(float x:ear)before+=(double)x*x;
            for(size_t k=start;k<n;k+=240)
            {
                if(cancelled(shouldCancel)){result.error="Noise-tail processing cancelled.";result.responses.clear();return result;}
                const size_t last=std::min(n,k+240);double p=0;
                for(size_t j=k;j<last;++j)for(const auto& ear:ears)p+=(double)ear[j]*ear[j];p/=2*(last-k);
                const double wanted=std::clamp(std::sqrt(std::max(0.,1.-floor/std::max(floor,p))),.05,1.);
                for(size_t j=k;j<last;++j){gain+=.002*(wanted-gain);for(auto& ear:ears)ear[j]*=(float)gain;}
            }
            for(const auto& ear:ears)for(float x:ear)after+=(double)x*x;
            const double change=10*std::log10(std::max(1.e-30,after/std::max(1.e-30,before)));
            if(settings.retainAnalysis)result.analysis[i].noiseEnergyChangeDb=change;
            result.etcReport+=source[i].direction.id+" | noise-tail total energy change "+juce::String(change,3)+" dB\n";
        }
    }
    if (etc.enabled)
    {
        result.etcReport+="Frequency-dependent anechoic ETC match: linked ears, attenuation only, before head-centre alignment. Original peak/ITD decisions retained.\n";
        for(size_t i=0;i<source.size();++i)
        {
            if(!result.timing[i].valid)continue;
            const int latest=(int)std::ceil(std::max(result.timing[i].directPeakSamples[0],result.timing[i].directPeakSamples[1]));
            auto matched=acoustic::matchEtcEnvelope({result.responses[i].ears[0],result.responses[i].ears[1]},source[i].sampleRate,latest,etc,shouldCancel);
            if(!matched){result.responses.clear();result.error=source[i].direction.id+": ETC "+juce::String(matched.cancelled?"cancelled":matched.error);return result;}
            result.responses[i].ears[0]=std::move(matched.channels[0]);result.responses[i].ears[1]=std::move(matched.channels[1]);
            result.etcReport+=source[i].direction.id+" | total energy "+juce::String(matched.energyChangeDb,2)
                +" dB | late energy "+juce::String(matched.lateEnergyChangeDb,2)+" dB | largest mask cut "
                +juce::String(matched.maximumAppliedCutDb,2)+" dB | protected prefix "+juce::String(matched.protectedSamples)+" samples\n";
            result.etcReport+="  "+juce::String(matched.report)+"\n";
            if(settings.retainAnalysis)result.analysis[i].etc=matched.traces;
            for(const auto& trace:matched.traces)
            {
                result.etcReport+="  "+juce::String(trace.frequencyHz,0)+" Hz ETC [ms: before / after / target dB]";
                const size_t n=std::min({trace.timeMs.size(),trace.beforeDb.size(),trace.afterDb.size(),trace.targetDb.size()});
                if(n>0)for(size_t p=0;p<6;++p){const auto k=p*(n-1)/5;result.etcReport+=" | "+juce::String(trace.timeMs[k],1)+": "
                    +juce::String(trace.beforeDb[k],1)+" / "+juce::String(trace.afterDb[k],1)+" / "+juce::String(trace.targetDb[k],1);}
                result.etcReport+="\n";
            }
        }
    }
    for (size_t i = 0; i < source.size(); ++i)
        for (size_t ear = 0; ear < 2; ++ear)
        {
            if (cancelled (shouldCancel)) { result.error = "BRIR preparation cancelled."; result.responses.clear(); return result; }
            auto& input=result.responses[i].ears[ear];
            if(crops[i]>0)input.erase(input.begin(),input.begin()+(std::ptrdiff_t)crops[i]);
            auto rendered = shifted (input, result.timing[i].appliedEarShiftSamples[ear]+(double)crops[i], commonLength);
            if (! finiteSignal (rendered)) { result.error = "Head-centre shift produced invalid samples."; result.responses.clear(); return result; }
            result.responses[i].ears[ear] = std::move (rendered);
        }
    return result;
}

PreparedSpatialBrir alignBrirHeadCentres (const std::vector<StereoBrir>& source,
                                         const HeadCentreSettings& settings,
                                         const std::function<bool()>& shouldCancel)
{
    return alignBrirHeadCentresImpl (source, settings, shouldCancel, true);
}

bool loadHeadphoneEtcTarget(const juce::File& file,acoustic::EtcSettings& settings,juce::String& error,
                            const std::function<bool()>& shouldCancel)
{
    if(!file.existsAsFile()||file.getSize()>1024*1024){error="ETC target CSV missing or exceeds 1 MB.";return false;}
    const auto lines=juce::StringArray::fromLines(file.loadFileAsString());std::vector<acoustic::EtcKnot> target;
    for(int line=0;line<lines.size();++line)
    {
        if(cancelled(shouldCancel)){error="ETC target loading cancelled.";return false;}
        const auto text=lines[line].trim();if(text.isEmpty()||text.startsWithChar('#'))continue;
        auto fields=juce::StringArray::fromTokens(text,",;\t", "");fields.trim();
        if(fields.size()==3&&fields[0].equalsIgnoreCase("frequencyHz")&&fields[1].equalsIgnoreCase("timeMs")&&fields[2].equalsIgnoreCase("levelDb"))continue;
        double values[3]{};bool valid=fields.size()==3;
        for(int j=0;j<3&&valid;++j){const auto token=fields[j].toStdString();char* end=nullptr;values[j]=std::strtod(token.c_str(),&end);
            valid=end!=token.c_str()&&*end=='\0'&&std::isfinite(values[j]);}
        if(!valid||values[0]<20||values[0]>24000||values[1]<0||values[1]>10000||values[2]<-180||values[2]>0||target.size()>=4096)
        {error="Invalid ETC CSV row "+juce::String(line+1)+". Expected frequencyHz 20..24000, timeMs 0..10000, levelDb -180..0.";return false;}
        target.push_back({values[0],values[1],values[2]});
    }
    if(target.empty()){error="ETC target CSV has no data.";return false;}
    std::sort(target.begin(),target.end(),[](const auto& a,const auto& b){return a.frequencyHz==b.frequencyHz?a.timeMs<b.timeMs:a.frequencyHz<b.frequencyHz;});
    for(size_t i=0;i<target.size();)
    {
        size_t j=i+1;while(j<target.size()&&target[j].frequencyHz==target[i].frequencyHz){if(target[j].timeMs==target[j-1].timeMs){error="Duplicate ETC frequency/time knot.";return false;}++j;}
        if(j-i<2||target[i].timeMs!=0){error="Each ETC target frequency needs at least two time points starting at 0 ms.";return false;}i=j;
    }
    settings.target=std::move(target);error.clear();return true;
}

PreparedSpatialBrir prepareHeadphoneBrirs (const std::vector<StereoBrir>& source,
                                           const HeadCentreSettings& settings,
                                           const SpatialOmniCorrectionSettings& correction,
                                           const std::function<bool()>& shouldCancel,
                                           const acoustic::EtcSettings& etc)
{
    PreparedSpatialBrir raw;
    if (source.empty() || source.size() > maximumDirections)
    { raw.error = "Headphone preparation requires 1..32 measured directions."; return raw; }
    for (const auto& response : source)
    {
        if (cancelled (shouldCancel)) { raw.error = "Headphone preparation cancelled."; return raw; }
        if (const auto error = validate (response, true); error.isNotEmpty()) { raw.error = error; return raw; }
    }
    auto symmetric = settings;
    symmetric.symmetriseItd = true;
    symmetric.directSoundWindow = true;
    symmetric.retainAnalysis = true;
    if (! correction.enabled) return alignBrirHeadCentresImpl (source, symmetric, shouldCancel, true, etc);
    raw.responses = source;
    raw.timing.resize (source.size());
    auto corrected = applyOmniCorrection (raw, correction, shouldCancel);
    if (! corrected) { raw.responses.clear(); raw.error = corrected.error; return raw; }
    // The convolved system is the effective original; peak detection must run
    // AFTER this convolution. Correction tails may exceed the import-only cap.
    return alignBrirHeadCentresImpl (corrected.prepared.responses, symmetric, shouldCancel, false, etc);
}

SpatialOmniCorrectionSettings::SpatialOmniCorrectionSettings()
{
    design.conditioningMode = measurements::CorrectionConditioningMode::stable;
    design.correctionHighHz = 200.0;
    design.maximumBoostDb = 3.0;
    design.maximumCutDb = 18.0;
    design.smoothingMode = FractionalOctaveSmoothingMode::octave6;
}

static SpatialOmniCorrectionResult applyOmniCorrectionImpl (const PreparedSpatialBrir& source,
                                                const SpatialOmniCorrectionSettings& settings,
                                                const std::function<bool()>& shouldCancel,bool includeDisplayCurve)
{
    SpatialOmniCorrectionResult result;
    if (! source || source.timing.size() != source.responses.size())
    { result.error = "Correction requires a prepared BRIR set."; return result; }
    result.prepared = source;
    if (! settings.enabled) return result;
    if (settings.design.conditioningMode != measurements::CorrectionConditioningMode::stable
        || settings.design.crossoverType != measurements::CrossoverType::off)
    { result.error = "Spatial omni correction requires Stable direct-sound FDW without a crossover."; return result; }
    std::vector<double> levels;
    std::vector<std::vector<float>> designResponses;designResponses.reserve(source.responses.size());
    std::vector<int> directReferences;directReferences.reserve(source.responses.size());
    for (const auto& response : source.responses)
    {
        if (cancelled (shouldCancel)) { result.error = "Omni correction cancelled."; return result; }
        if (const auto error = validate (response, false); error.isNotEmpty()) { result.error = error; return result; }
        designResponses.push_back(response.omnidirectionalImpulse);
        directReferences.push_back(-1);
        if (response.direction.lowFrequencyEffects) continue;
        if (! finiteSignal (response.omnidirectionalImpulse))
        { result.error = response.direction.id + ": attach the matching omnidirectional system measurement first."; return result; }
        if(settings.directDecay.enabled)
        {
            const auto direct=detectBrirDirectArrival(response.omnidirectionalImpulse,12.0,shouldCancel);
            if(!direct){result.error=response.direction.id+": ORIR direct arrival: "+direct.error;return result;}
            directReferences.back()=direct.peakSample;
            auto extracted=acoustic::matchEtcEnvelope({response.omnidirectionalImpulse},response.sampleRate,
                direct.peakSample,settings.directDecay,shouldCancel);
            if(!extracted){result.error=response.direction.id+": ORIR direct decay: "+juce::String(extracted.cancelled?"cancelled.":extracted.error);return result;}
            designResponses.back()=std::move(extracted.channels[0]);
            result.report+=response.direction.id+": ORIR frequency-dependent direct extraction; late energy "
                +juce::String(extracted.lateEnergyChangeDb,3)+" dB. "+juce::String(extracted.report)+"\n";
            result.report+=response.direction.id+": ORIR FDW reference retains trusted direct sample "
                +juce::String(direct.peakSample)+" (original global peak "+juce::String(direct.globalPeakSample)+").\n";
        }
        const auto level = measurements::estimateDefaultCorrectionTargetLevel (designResponses.back(),
            response.sampleRate, settings.design.correctionLowHz, settings.design.correctionHighHz);
        if (! level || ! std::isfinite (*level)) { result.error = "Cannot estimate a common omni target level."; return result; }
        levels.push_back (*level);
    }
    if (levels.empty()) { result.error = "Correction needs at least one non-LFE system response."; return result; }
    std::sort (levels.begin(), levels.end());
    result.commonTargetLevelDb = settings.commonTargetLevelDb.value_or (
        0.5*(levels[(levels.size()-1)/2]+levels[levels.size()/2]));
    if (! std::isfinite (result.commonTargetLevelDb) || std::abs (result.commonTargetLevelDb) > 180.0)
    { result.error = "Invalid shared correction target level."; return result; }
    auto target = measurements::TargetCurveModel::makeFlat();
    target.targetLevelDb = result.commonTargetLevelDb;
    result.designs.resize (source.responses.size());
    for (size_t i = 0; i < source.responses.size(); ++i)
    {
        const auto& response = source.responses[i];
        if (response.direction.lowFrequencyEffects) continue;
        int referenceSample=directReferences[i];
        if(referenceSample<0)
        {
            // Preserve historical no-extraction behavior. After direct extraction,
            // re-detecting the original maximum can instead select a reflection.
            const auto arrival = peak (response.omnidirectionalImpulse, 12.0);
            if (! arrival.valid) { result.error = response.direction.id + ": omni direct peak is unusable."; return result; }
            referenceSample=(int)std::round(arrival.detectedSample);
        }
        auto& design = result.designs[i];
        design = includeDisplayCurve
            ? measurements::designMinimumPhaseCorrectionCancellable (designResponses[i],
                response.sampleRate, settings.design, target, referenceSample,0.0,nullptr,shouldCancel)
            : measurements::designSourceCorrectionCancellable (designResponses[i],
                response.sampleRate, settings.design, target, referenceSample,shouldCancel);
        if (! design.valid) { result.error = response.direction.id + ": " + design.error; return result; }
        for (size_t ear = 0; ear < 2; ++ear)
        {
            if (cancelled (shouldCancel)) { result.error = "Omni correction cancelled."; return result; }
            auto corrected = convolve (response.ears[ear], design.impulseResponse);
            if (corrected.empty()) { result.error = "Corrected BRIR exceeds capacity or contains invalid coefficients."; return result; }
            result.prepared.responses[i].ears[ear] = std::move (corrected);
        }
    }
    return result;
}

SpatialOmniCorrectionResult applyOmniCorrection(const PreparedSpatialBrir& source,
    const SpatialOmniCorrectionSettings& settings,const std::function<bool()>& cancel)
{return applyOmniCorrectionImpl(source,settings,cancel,true);}

SpatialOmniCorrectionResult applySourceOmniCorrection(const PreparedSpatialBrir& source,
    const SpatialOmniCorrectionSettings& settings,const std::function<bool()>& cancel)
{return applyOmniCorrectionImpl(source,settings,cancel,false);}

PreparedSpatialBrir replaceSpatialBass (const PreparedSpatialBrir& source, const BassReplacementSettings& settings,
                                        const std::function<bool()>& shouldCancel)
{
    if (settings.timing == BassReplacementTiming::disabled) return source;
    PreparedSpatialBrir result;
    if (! source || source.timing.size() != source.responses.size()
        || (settings.timing != BassReplacementTiming::preserveMeasuredItd && settings.timing != BassReplacementTiming::commonHeadCentre)
        || ! std::isfinite (settings.cutoffHz) || settings.cutoffHz < 20.0 || settings.cutoffHz > 300.0
        || (settings.commonLevelDb && (! std::isfinite (*settings.commonLevelDb)
                                      || *settings.commonLevelDb < -120.0 || *settings.commonLevelDb > 24.0))
        || settings.lowPassTaps < 1025 || settings.lowPassTaps > 16385 || settings.lowPassTaps%2 == 0)
    { result.error = "Invalid bass replacement set, explicit timing policy, frequency, gain or FIR length."; return result; }
    for (const auto& entry : source.responses)
        if (const auto error = validate (entry, false); error.isNotEmpty()) { result.error = error; return result; }
    const auto level = settings.commonLevelDb ? settings.commonLevelDb
                     : estimateBassLevel (source, settings.cutoffHz, shouldCancel, result.error);
    if (! level) return result;
    const auto half = (settings.lowPassTaps-1)/2;
    const auto cutoff = settings.cutoffHz/sampleRate;
    std::vector<float> lowPass ((size_t) settings.lowPassTaps);
    double dc = 0.0;
    for (int n = 0; n < settings.lowPassTaps; ++n)
    {
        const auto t = (double) (n-half);
        const auto sinc = n == half ? 2.0*cutoff : std::sin (juce::MathConstants<double>::twoPi*cutoff*t)/(juce::MathConstants<double>::pi*t);
        const auto phase = juce::MathConstants<double>::twoPi*n/(settings.lowPassTaps-1);
        const auto window = 0.42-0.5*std::cos (phase)+0.08*std::cos (2.0*phase);
        lowPass[(size_t) n] = (float) (sinc*window);
        dc += lowPass[(size_t) n];
    }
    for (auto& v : lowPass) v = (float) (v/dc);
    const auto gain = std::pow (10.0, *level/20.0);
    result = source;
    result.bassReplacementLevelDb = *level;
    result.bassReplacementLevelEstimated = ! settings.commonLevelDb.has_value();
    result.commonHeadCentreSample += half;
    for (size_t i = 0; i < source.responses.size(); ++i)
    {
        const auto& report = source.timing[i];
        if (const auto error = validate (source.responses[i], false); error.isNotEmpty())
        { result.error = error; return result; }
        // Do not manufacture a direction/time for an untimed LFE measurement.
        if (! report.valid)
        {
            for (size_t ear = 0; ear < 2; ++ear)
            {
                result.responses[i].ears[ear] = shifted (source.responses[i].ears[ear], (double) half,
                                                        source.responses[i].ears[ear].size()+(size_t) half);
                if (result.responses[i].ears[ear].empty()) { result.error = "LFE bass-delay support exceeds capacity."; return result; }
            }
            result.timing[i].appliedShiftSamples += half;
            for (auto& shift : result.timing[i].appliedEarShiftSamples) shift += half;
            continue;
        }
        for (size_t ear = 0; ear < 2; ++ear)
        {
            if (cancelled (shouldCancel)) { result.error = "Bass replacement cancelled."; result.responses.clear(); return result; }
            const auto& original = source.responses[i].ears[ear];
            auto low = convolve (original, lowPass);
            if (low.empty()) { result.error = "Bass replacement exceeds supported FIR length."; return result; }
            auto rendered = shifted (original, (double) half, low.size());
            const auto arrival = settings.timing == BassReplacementTiming::commonHeadCentre
                ? source.commonHeadCentreSample : report.directPeakSamples[ear]+(source.itdSymmetrised ? report.appliedEarShiftSamples[ear] : report.appliedShiftSamples);
            auto replacement = shifted (lowPass, arrival, low.size());
            if (replacement.empty() || rendered.empty()) { result.error = "Bass replacement arrival lies outside FIR support."; return result; }
            for (size_t n = 0; n < low.size(); ++n) rendered[n] = (float) (rendered[n]-low[n]+gain*replacement[n]);
            if (! finiteSignal (rendered)) { result.error = "Bass replacement produced invalid coefficients."; return result; }
            result.responses[i].ears[ear] = std::move (rendered);
        }
        result.timing[i].appliedShiftSamples += half;
        for (auto& shift : result.timing[i].appliedEarShiftSamples) shift += half;
    }
    return result;
}
} // namespace xtc::spatial
