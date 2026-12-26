#include "SpatialSweepImport.h"
#include "FftPlanCache.h"
#include "DiracMeasurementSequence.h"
#include "SpatialBrir.h"
#include "Measurements/ImpulseTailConditioning.h"

#include <algorithm>
#include <cmath>
#include <complex>
#include <fstream>
#include <limits>
#include <iterator>
#include <cstdint>
#include <set>

namespace xtc::spatial
{
namespace
{
constexpr int maximumRecordingChannels = 64;
constexpr juce::int64 maximumRecordingSamples = 57600000; // 20 min at 48 kHz
constexpr double pi = 3.14159265358979323846;

bool cancelled (const std::function<bool()>& callback)
{
    return callback && callback();
}

bool finite (const std::vector<float>& values)
{
    return ! values.empty() && std::all_of (values.begin(), values.end(),
                                             [] (float v) { return std::isfinite (v); });
}

int fftOrderFor (size_t length)
{
    int order = 0;
    size_t size = 1;
    while (size < length && order < 25) { size <<= 1; ++order; }
    return size >= length ? order : -1;
}

std::vector<float> idealSweep (const SweepImportOptions& options)
{
    if(!std::isfinite(options.sweepDurationSeconds)||options.sweepDurationSeconds<.1||options.sweepDurationSeconds>10||!std::isfinite(options.startHz)||!std::isfinite(options.endHz))return {};
    const auto samples = (int) std::llround (options.sweepDurationSeconds * options.sampleRate);
    if (samples < 4800 || samples > 524288 || options.startHz < 1.0
        || options.endHz <= options.startHz || options.endHz > options.sampleRate * .5)
        return {};

    std::vector<float> result ((size_t) samples);
    const auto ratio = std::log (options.endHz / options.startHz);
    const auto scale = 2.0 * pi * options.startHz * options.sweepDurationSeconds / ratio;
    for (int sample = 0; sample < samples; ++sample)
    {
        const auto t = (double) sample / options.sampleRate;
        result[(size_t) sample] = (float) std::sin (scale * (std::exp (ratio * t / options.sweepDurationSeconds) - 1.0));
    }
    return result;
}

bool openRecording (const juce::File& file, juce::AudioFormatManager& formats,
                    std::unique_ptr<juce::AudioFormatReader>& reader, juce::String& error)
{
    if (! file.existsAsFile()) { error = "Missing recording: " + file.getFullPathName(); return false; }
    reader.reset (formats.createReaderFor (file));
    if (! reader) { error = "Could not open recording: " + file.getFullPathName(); return false; }
    if (std::abs (reader->sampleRate - 48000.0) > 1.0e-6 || reader->numChannels < 1
        || reader->numChannels > maximumRecordingChannels || reader->lengthInSamples < 4800
        || reader->lengthInSamples > maximumRecordingSamples)
    {
        error = "Recordings must be 48 kHz, 1.." + juce::String (maximumRecordingChannels)
              + " channels, and no longer than 20 minutes.";
        return false;
    }
    return true;
}

bool readRange (juce::AudioFormatReader& reader, int channel, juce::int64 start,
                int count, std::vector<float>& output)
{
    if (channel < 0 || (unsigned int) channel >= reader.numChannels || start < 0
        || count <= 0 || start + count > reader.lengthInSamples)
        return false;

    // AudioFormatReader's pointer overload maps its first pointer to source
    // channel zero. Read one bounded all-channel block, then select explicitly.
    juce::AudioBuffer<float> block ((int) reader.numChannels, count);
    if (! reader.read (&block, 0, count, start, true, true))
        return false;
    output.assign (block.getReadPointer (channel), block.getReadPointer (channel) + count);
    return finite (output);
}

// Follow the time/frequency ridge rather than loudness: room and head response
// can suppress entire portions of a sweep. Low-band-only SUBs are intentionally
// not inferred as broadband directional measurements.
std::vector<int> detectSweepStarts(juce::AudioFormatReader& reader,int channel,const SweepImportOptions& options,
                                  const std::function<bool()>& shouldCancel)
{
    constexpr int nfft=4096,hop=960;const auto& fft=FftPlanCache::get(12);
    std::vector<std::complex<float>> time(nfft),spectrum(nfft);std::vector<float> block;
    struct Point{double start,frequency;};std::vector<Point> points;
    const double fs=48000,logRange=std::log(options.endHz/options.startHz);
    const double low=std::max(300.0,options.startHz*2),high=std::min(16000.0,options.endHz*.8);
    if(high<low*2)return {};
    const int lo=(int)(low*nfft/fs),hi=(int)(high*nfft/fs);
    for(juce::int64 offset=0;offset+nfft<=reader.lengthInSamples;offset+=hop)
    {
        if(cancelled(shouldCancel))return {-2};
        if(!readRange(reader,channel,offset,nfft,block))return {};
        for(int n=0;n<nfft;++n)time[(size_t)n]=block[(size_t)n]*(float)(.5-.5*std::cos(2*pi*n/(nfft-1)));
        fft.perform(time.data(),spectrum.data(),false);int best=lo;double total=0;
        for(int k=0;k<=nfft/2;++k)total+=std::norm(spectrum[(size_t)k]);
        for(int k=lo+1;k<=hi;++k)if(std::norm(spectrum[(size_t)k])>std::norm(spectrum[(size_t)best]))best=k;
        const double power=std::norm(spectrum[(size_t)best]);
        if(total<1e-12||power/total<.1225)continue;
        const double frequency=best*fs/nfft;
        const double start=(offset+nfft*.5)/fs-options.sweepDurationSeconds*std::log(frequency/options.startHz)/logRange;
        if(start>=0)points.push_back({start,frequency});
    }
    const double seconds=reader.lengthInSamples/fs;std::vector<int> histogram((size_t)(seconds*10+2));
    for(const auto& p:points)if((size_t)(p.start*10)<histogram.size())++histogram[(size_t)(p.start*10)];
    std::vector<double> centres;
    for(;;){auto best=std::max_element(histogram.begin(),histogram.end());if(best==histogram.end()||*best<8)break;
        const int bin=(int)(best-histogram.begin());const double centre=(bin+.5)*.1;
        std::vector<double> cluster;double lowF=1e9,highF=0;
        for(const auto& p:points)if(std::abs(p.start-centre)<.2){cluster.push_back(p.start);lowF=std::min(lowF,p.frequency);highF=std::max(highF,p.frequency);}
        if(cluster.size()>=20&&highF>lowF*3){
            double sx=0,sy=0,sxx=0,sxy=0,count=0;
            for(const auto& p:points)if(std::abs(p.start-centre)<.2){const double y=std::log(p.frequency/options.startHz);const double x=p.start+options.sweepDurationSeconds*y/logRange-centre;
                sx+=x;sy+=y;sxx+=x*x;sxy+=x*y;++count;}
            const double denominator=count*sxx-sx*sx;const double slope=denominator>1e-12?(count*sxy-sx*sy)/denominator:0;
            const double fittedDuration=slope>0?logRange/slope:0;
            if(std::abs(fittedDuration-options.sweepDurationSeconds)<options.sweepDurationSeconds*.08){std::sort(cluster.begin(),cluster.end());centres.push_back(cluster[cluster.size()/2]);}
        }
        const int radius=std::max(3,(int)(options.sweepDurationSeconds*6));
        for(int k=std::max(0,bin-radius);k<=std::min((int)histogram.size()-1,bin+radius);++k)histogram[(size_t)k]=0;
    }
    std::sort(centres.begin(),centres.end());std::vector<int> result;
    for(auto t:centres)result.push_back((int)std::llround(t*fs));return result;
}

std::vector<float> deconvolve (const std::vector<float>& recorded,
                               const std::vector<float>& reference,
                               int support)
{
    if (recorded.empty() || reference.empty() || support < 64) return {};
    const auto order = fftOrderFor (recorded.size() + reference.size() - 1);
    if (order < 0) return {};
    const auto n = (size_t) 1 << order;
    const FftPlanCache::Lease fftPlan(order);const auto& fft=fftPlan.fft();
    std::vector<std::complex<float>> time (n), capture (n), sweep (n);
    for (size_t i = 0; i < recorded.size(); ++i) time[i] = recorded[i];
    fft.perform (time.data(), capture.data(), false);
    std::fill (time.begin(), time.end(), std::complex<float> {});
    for (size_t i = 0; i < reference.size(); ++i) time[i] = reference[i];
    fft.perform (time.data(), sweep.data(), false);

    float maximum = 0.0f;
    for (const auto value : sweep) maximum = std::max (maximum, std::norm (value));
    const auto numericalFloor = std::max (1.0e-20f, maximum * 1.0e-10f);
    for (size_t i = 0; i < n; ++i)
        capture[i] *= std::conj (sweep[i]) / (std::norm (sweep[i]) + numericalFloor);
    fft.perform (capture.data(), time.data(), true);

    const auto count = std::min ((size_t) support, n);
    std::vector<float> result (count);
    for (size_t i = 0; i < count; ++i) result[i] = time[i].real();
    return finite (result) ? result : std::vector<float> {};
}

bool writeFloatWav (const juce::File& file, const std::vector<std::vector<float>>& channels,
                    juce::String& error)
{
    if (channels.empty() || channels.size() > 2 || ! finite (channels.front())) return false;
    const auto samples = channels.front().size();
    for (const auto& channel : channels) if (channel.size() != samples || ! finite (channel)) return false;
    auto output = file.createOutputStream();
    if (! output) { error = "Could not write derived WAV: " + file.getFullPathName(); return false; }
    const auto dataBytes = (std::uint64_t) samples * channels.size() * sizeof (float);
    if (dataBytes > std::numeric_limits<std::uint32_t>::max() - 36u) return false;
    output->write ("RIFF", 4); output->writeInt ((int) (36 + dataBytes)); output->write ("WAVEfmt ", 8);
    output->writeInt (16); output->writeShort (3); output->writeShort ((short) channels.size());
    output->writeInt (48000); output->writeInt ((int) (48000 * channels.size() * sizeof (float)));
    output->writeShort ((short) (channels.size() * sizeof (float))); output->writeShort (32);
    output->write ("data", 4); output->writeInt ((int) dataBytes);
    for (size_t sample = 0; sample < samples; ++sample)
        for (const auto& channel : channels) output->writeFloat (channel[sample]);
    output->flush();
    if (! output->getStatus().wasOk()) { error = "Could not finalize derived WAV."; return false; }
    return true;
}

juce::String canonicalId (const juce::String& source)
{
    if (source == "HBL") return "HSL";
    if (source == "HBR") return "HSR";
    if (source == "TOP") return "TC";
    if (source == "C") return "FC";
    return source;
}

juce::String recordingName (SweepRecordingKind kind)
{
    switch (kind)
    {
        case SweepRecordingKind::mainBinaural: return "main binaural";
        case SweepRecordingKind::wideBinaural: return "wide binaural";
        case SweepRecordingKind::mainOmni: return "main omni";
        case SweepRecordingKind::wideOmni: return "wide omni";
    }
    return {};
}
}

std::vector<SweepChannelMapping> defaultSweepChannelOrder()
{
    auto layout=makeLayout(LayoutKind::combined);
    layout.channels.erase(std::remove_if(layout.channels.begin(),layout.channels.end(),
        [](const auto& c){return c.id=="FWL"||c.id=="FWR";}),layout.channels.end());
    const auto main=diracSweepPlan(layout,4);
    std::vector<SweepChannelMapping> result;
    for (int i = 0; i < (int)main.events.size(); ++i)
    {
        const auto& event=main.events[(size_t)i];SweepChannelMapping entry;
        entry.sourceName=event.id+(event.role==DiracSweepRole::firstSpeakerReference?"_repeat":"");entry.channelId=event.id.toStdString();
        entry.sweepOrdinal=i;entry.render=event.role==DiracSweepRole::response;entry.isRepeatDiagnostic=event.role==DiracSweepRole::firstSpeakerReference;
        result.push_back (std::move (entry));
    }
    // Head-turn L/C/R recording: centre is a consumed slot, not the right ear
    // direction. A separate first-speaker reference follows the three roles.
    for (int i = 0; i < 4; ++i)
    {
        SweepChannelMapping entry;entry.sourceName=i==0?"FWL":i==1?"SKIP":i==2?"FWR":"FWL_repeat";
        entry.render=i==0||i==2;entry.isRepeatDiagnostic=i==3;
        entry.channelId=i==3?"FWL":entry.sourceName.toStdString();entry.sweepOrdinal=i;
        entry.recording = SweepRecordingKind::wideBinaural; result.push_back (std::move (entry));
    }
    return result;
}

SweepImportResult importSpatialSweeps(const SweepImportOptions& options,const std::function<bool()>& shouldCancel)
{
    SweepImportResult result;
    const auto fail=[&](const juce::String& message){result.error=message;result.assignments.clear();return result;};
    if(!std::isfinite(options.sampleRate)||options.sampleRate!=48000||options.maximumImpulseSamples<256||options.maximumImpulseSamples>131072
        ||options.mapping.empty()||options.mapping.size()>64||options.outputDirectory==juce::File()||options.outputDirectory.exists())
        return fail("Require 48 kHz, 256..131072 IR samples, an explicit mapping and a new output folder.");
    auto reference=idealSweep(options);if(reference.empty())return fail("Invalid logarithmic reference range/duration.");
    juce::AudioFormatManager formats;formats.registerBasicFormats();
    if(options.suppliedReferenceFile!=juce::File()){
        std::unique_ptr<juce::AudioFormatReader> reader;
        if(!openRecording(options.suppliedReferenceFile,formats,reader,result.error))return result;
        if(options.referenceStartSample<0||options.referenceLengthSamples!=(int)reference.size()
            ||!readRange(*reader,0,options.referenceStartSample,options.referenceLengthSamples,reference))return fail("Supplied reference needs an explicit crop with the configured sweep duration.");
    }
    struct Recording{std::unique_ptr<juce::AudioFormatReader> reader;std::vector<int> events;std::vector<const SweepChannelMapping*> maps;};
    std::array<Recording,2> recordings,omnis;
    std::array<std::set<int>,2> ordinals;std::set<std::string> rendered;const auto layout=channelCatalogue();
    for(const auto& map:options.mapping){const int group=map.recording==SweepRecordingKind::mainBinaural?0:map.recording==SweepRecordingKind::wideBinaural?1:-1;
        if(group<0||map.sweepOrdinal<0||map.sweepOrdinal>63||!ordinals[(size_t)group].insert(map.sweepOrdinal).second)return fail("Invalid recording or sweep ordinal.");
        if(map.render&&(findChannel(layout,map.channelId)<0||!rendered.insert(map.channelId).second))return fail("Invalid/duplicate directional mapping.");
        if(map.render||map.isRepeatDiagnostic||map.channelId=="SKIP")recordings[(size_t)group].maps.push_back(&map);
    }
    if(rendered.empty())return fail("No directional measurements selected.");
    if (options.wideUsesFrontOmni)
    {
        if (options.mainOmniFile == juce::File() || options.wideOmniFile != juce::File())
            return fail("Head-turn wide reuse needs main omni and no separate wide omni recording.");
        bool hasWide = false;
        for (const auto* map : recordings[1].maps)
        {
            if (!map->render) continue;
            hasWide = true;
            const std::string sourceId = map->channelId == "FWL" ? "FL" : map->channelId == "FWR" ? "FR" : "";
            if (sourceId.empty()) return fail("Head-turn omni reuse supports FWL and FWR only.");
            const auto source = std::find_if(recordings[0].maps.begin(), recordings[0].maps.end(),
                [&](const auto* candidate) { return candidate->render && candidate->channelId == sourceId; });
            if (source == recordings[0].maps.end()) return fail("Head-turn wide reuse needs the matching main FL/FR channel.");
        }
        if (!hasWide) return fail("Head-turn wide reuse needs a separate wide binaural sequence.");
    }
    result.report="Reference: "+juce::String(options.suppliedReferenceFile==juce::File()?"inferred ideal logarithmic chirp":"explicit recorded reference crop; interface DSP unverified")+". No per-ear gain normalization.\n";
    for(int group=0;group<2;++group){auto& rec=recordings[(size_t)group];if(rec.maps.empty())continue;
        std::sort(rec.maps.begin(),rec.maps.end(),[](const auto* a,const auto* b){return a->sweepOrdinal<b->sweepOrdinal;});
        const auto file=group==0?options.mainBinauralFile:options.wideBinauralFile;
        if(!openRecording(file,formats,rec.reader,result.error))return result;
        if(rec.reader->numChannels!=2)return fail("Binaural recordings require two distinct ear channels.");
        rec.events=detectSweepStarts(*rec.reader,0,options,shouldCancel);
        if(cancelled(shouldCancel)){result.cancelled=true;return result;}
        if(rec.events.size()!=rec.maps.size())return fail("Broadband sweep count "+juce::String((int)rec.events.size())+" differs from mapped directions + repeats "+juce::String((int)rec.maps.size())+" in "+file.getFileName()+". Edit the sequence; SUB-only sweeps are not broadband directions.");
        const auto omniFile=group==0?options.mainOmniFile:options.wideOmniFile;
        auto& omni=omnis[(size_t)group];
        if(omniFile!=juce::File()){
            if(!openRecording(omniFile,formats,omni.reader,result.error))return result;
            const int channel=options.omniChannel<0&&omni.reader->numChannels==1?0:options.omniChannel;
            if(channel<0||(unsigned)channel>=omni.reader->numChannels)return fail("Choose the actual omni WAV channel explicitly.");
            omni.events=detectSweepStarts(*omni.reader,channel,options,shouldCancel);
            if(omni.events.size()!=rec.maps.size())return fail("Matching omni broadband event count does not match this recording's map.");
        }
        result.report+=file.getFileName()+": "+juce::String((int)rec.events.size())+" broadband sweeps; non-rendered low-band SUB slots excluded from detection.\n";
    }
    if(!options.outputDirectory.createDirectory())return fail("Could not create derived output folder.");
    result.report += options.attenuateIsolatedRinging
        ? "Isolated long ringing: ON (v1). True narrow resonances are eligible; shared ear masks, onset + 80 ms protected, no gain normalization. Raw deconvolution retained in raw/.\n"
        : "Isolated long ringing: OFF; original deconvolution unchanged.\n";
    juce::String manifest=result.report;
    const auto writeDerived = [&](const juce::File& file, const std::vector<std::vector<float>>& channels)
    {
        if (!options.attenuateIsolatedRinging) return writeFloatWav(file, channels, result.error);
        const auto rawDirectory=options.outputDirectory.getChildFile("raw");
        if(rawDirectory.createDirectory().failed()) {result.error="Could not create original IR directory.";return false;}
        if(!writeFloatWav(rawDirectory.getChildFile(file.getFileName()),channels,result.error))return false;
        if(channels.front().size()<512)
        {
            manifest+=file.getFileName()+" | ringing unchanged | insufficient observed tail (<512 samples)\n";
            return writeFloatWav(file,channels,result.error);
        }
        const auto conditioned=measurements::attenuateIsolatedRinging(channels,options.sampleRate,shouldCancel);
        if(conditioned.cancelled){result.cancelled=true;return false;}
        if(!conditioned){result.error=file.getFileName()+": "+conditioned.error;return false;}
        manifest+=file.getFileName()+" | ringing "+(conditioned.applied?juce::String("applied"):juce::String("unchanged"))
            +" | "+conditioned.reason+" | protected prefix "+juce::String(conditioned.protectedSamples)
            +" samples | total / late energy change "+juce::String(conditioned.totalEnergyChangeDb,3)
            +" / "+juce::String(conditioned.lateEnergyChangeDb,3)+" dB\n";
        for(const auto& band:conditioned.bands)
            manifest+="  "+juce::String(band.lowHz,1)+".."+juce::String(band.highHz,1)+" Hz; ridge "
                +juce::String(band.peakHz,1)+" Hz; maximum mask cut "+juce::String(band.maximumCutDb,2)
                +" dB; starts "+juce::String(band.startMs,1)+" ms after onset\n";
        return writeFloatWav(file,conditioned.channels,result.error);
    };
    for(int group=0;group<2;++group){auto& rec=recordings[(size_t)group];if(!rec.reader)continue;
        auto extract=[&](juce::AudioFormatReader& reader,const std::vector<int>& events,size_t index,int channel,std::vector<float>& ir,int& origin){
            constexpr int guard=4800;origin=std::max(0,events[index]-guard);
            int limit=index+1<events.size()?events[index+1]-960:(int)reader.lengthInSamples;
            if(index+1<events.size()&&rec.maps[index+1]->sweepOrdinal-rec.maps[index]->sweepOrdinal>1){
                const int slots=rec.maps[index+1]->sweepOrdinal-rec.maps[index]->sweepOrdinal;
                limit=events[index]+(events[index+1]-events[index])/slots-960;
            }
            const int wanted=(int)reference.size()+options.maximumImpulseSamples;
            const int count=std::min(wanted,limit-origin);
            if(count<(int)reference.size()+512)return false;
            std::vector<float> captured;if(!readRange(reader,channel,origin,count,captured))return false;
            ir=deconvolve(captured,reference,std::min(options.maximumImpulseSamples,count-(int)reference.size()+1));
            return !ir.empty();
        };
        for(size_t i=0;i<rec.maps.size();++i){if(cancelled(shouldCancel)){result.cancelled=true;result.assignments.clear();return result;}
            const auto& map=*rec.maps[i];std::vector<float> left,right;int origin=0,other=0;
            if(!extract(*rec.reader,rec.events,i,0,left,origin)||!extract(*rec.reader,rec.events,i,1,right,other))return fail("Incomplete sweep support: "+map.sourceName);
            const auto leftArrival=detectBrirDirectArrival(left,12.0,shouldCancel);
            const auto rightArrival=detectBrirDirectArrival(right,12.0,shouldCancel);
            if(cancelled(shouldCancel)){result.cancelled=true;result.assignments.clear();return result;}
            if(!leftArrival||!rightArrival)return fail(map.sourceName+": "+(!leftArrival?leftArrival.error:rightArrival.error));
            const int peak=leftArrival.peakSample,rightPeak=rightArrival.peakSample;
            if(peak>9600||rightPeak>9600)return fail("Reference mismatch or ambiguous deconvolution arrival: "+map.sourceName);
            SweepImportDiagnostic diag;diag.sourceName=map.sourceName;diag.canonicalId=map.channelId;diag.recording=recordingName(map.recording);
            diag.sweepOrdinal=map.sweepOrdinal;diag.detectedStartSample=origin;diag.peakSample=peak;diag.peakAbs=std::abs(left[(size_t)peak]);diag.rendered=map.render;diag.accepted=true;
            diag.note="L/R onset "+juce::String(leftArrival.onsetSample)+" / "+juce::String(rightArrival.onsetSample)
                +"; selected 5 ms peaks "+juce::String(peak)+" / "+juce::String(rightPeak)
                +"; global peaks "+juce::String(leftArrival.globalPeakSample)+" / "+juce::String(rightArrival.globalPeakSample)
                +" samples; selected ITD R-L "+juce::String((rightPeak-peak)/48.0,4)+" ms";
            if(diag.peakAbs<1e-9)return fail("Silent inverse result: "+map.sourceName);
            manifest+=map.sourceName+" | event "+juce::String(rec.events[i]/48000.0,6)+" s | "+diag.note+" | retained support "+juce::String((int)left.size())+" samples\n";
            if(std::abs(rightPeak-peak)>96){diag.note+=" | WARNING: >2 ms selected direct-window peak difference; full headphone alignment will reject this channel.";manifest+="WARNING "+map.sourceName+": selected direct-window ITD exceeds 2 ms; inspect direct sound before use.\n";}
            result.diagnostics.push_back(diag);
            if(!map.render)continue;
            const auto file=options.outputDirectory.getChildFile(juce::String(map.channelId)+".wav");
            if(!writeDerived(file,{left,right})){result.assignments.clear();return result;}
            BrirAssignment entry;entry.channelId=map.channelId;entry.stereoFile=file.getFullPathName();
            auto& omni=omnis[(size_t)group];
            if(omni.reader){std::vector<float> ir;const int channel=options.omniChannel<0?0:options.omniChannel;
                if(!extract(*omni.reader,omni.events,i,channel,ir,other))return fail("Incomplete omni support: "+map.sourceName);
                const auto path=options.outputDirectory.getChildFile(juce::String(map.channelId)+"_omni.wav");
                if(!writeDerived(path,{ir})){result.assignments.clear();return result;}entry.omniFile=path.getFullPathName();}
            result.assignments.push_back(std::move(entry));
        }
    }
    if (options.wideUsesFrontOmni)
    {
        for (auto& entry : result.assignments)
        {
            const auto wideMapping = std::find_if(recordings[1].maps.begin(), recordings[1].maps.end(),
                [&](const auto* map) { return map->render && map->channelId == entry.channelId; });
            if (wideMapping == recordings[1].maps.end()) continue;
            const std::string sourceId = entry.channelId == "FWL" ? "FL" : entry.channelId == "FWR" ? "FR" : "";
            if (sourceId.empty()) continue;
            const auto source = std::find_if(result.assignments.begin(), result.assignments.end(),
                [&](const auto& candidate) { return candidate.channelId == sourceId; });
            if (source == result.assignments.end() || source->omniFile.isEmpty())
                return fail("The requested main FL/FR omni response is unavailable for wide reuse.");
            entry.omniFile = source->omniFile;
            result.report += juce::String(entry.channelId) + " omni -> " + juce::String(sourceId)
                + " omni (explicit head-turn measurement; same physical speaker, unchanged samples/gain).\n";
        }
    }
    result.report+="Independent file origins are not physical timing references. Direct-onset + 5 ms peak alignment occurs after optional system correction, before headphone EQ.\n";
    result.report+="Only the uncontaminated interval before the next broadband sweep is retained; finite recording support limits late room tails. SUBs are not rendered. Repeat directions are QA only.\n";
    result.report+="HBL/HBR -> HSL/HSR and TOP -> TC use the current layout's assumed geometry. Wide omni is reused only with explicit head-turn mapping; otherwise missing responses remain unattached. System correction requires all selected directions.\n";
    manifest+="\n"+result.report;
    if(!options.outputDirectory.getChildFile("sweep_import_manifest.txt").replaceWithText(manifest))return fail("Could not write import manifest.");
    result.report=manifest;return result;
}
}
