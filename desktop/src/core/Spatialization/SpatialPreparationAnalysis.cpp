#include "SpatialPreparationAnalysis.h"
#include "FftPlanCache.h"
#include "FilterLatency.h"
#include "ResponseDefaults.h"
#include "SourceOrirMimoPolicy.h"

#include <algorithm>
#include <cmath>
#include <set>
#include <stdexcept>

namespace xtc::spatial
{
namespace
{
using Cancel = std::function<bool()>;
constexpr double sampleRate = 48000.0;
constexpr size_t maximumSamples = 262144;
constexpr size_t maximumSourceBytes = 64u * 1024u * 1024u;
constexpr int displayPoints = 512;
constexpr int fftOrder = 18;
constexpr size_t fftSize = size_t{1} << fftOrder;

void checkpoint(const Cancel& cancel)
{
    if (cancel && cancel()) throw std::runtime_error("Spatial preparation analysis superseded.");
}

void require(bool valid, const juce::String& message)
{
    if (!valid) throw std::runtime_error(message.toStdString());
}

std::vector<double> frequencyGrid()
{
    std::vector<double> result(displayPoints);
    for (int point = 0; point < displayPoints; ++point)
        result[(size_t)point] = 20.0 * std::pow(1200.0, (double)point / (displayPoints - 1));
    result.back() = sampleRate * .5;
    return result;
}

// Fixed transform size across every displayed stage and inverse. All support
// is retained and zero-padded; a unit impulse has 0 dB at every frequency.
// Interpolate magnitude, not complex bins: long recorded delays must not create
// cancellation between neighbouring bin phases in a magnitude-only display.
class MagnitudeDisplay
{
public:
    explicit MagnitudeDisplay(const Cancel& cancel)
        : cancelled(cancel), grid(frequencyGrid()), workspace(fftSize * 2, 0.0f) {}

    std::vector<float> curve(const std::vector<float>& samples)
    {
        checkpoint(cancelled);
        require(!samples.empty() && samples.size() <= maximumSamples,
                "Analysis response support must contain 1..262144 samples.");
        std::fill(workspace.begin(), workspace.end(), 0.0f);
        for (size_t index = 0; index < samples.size(); ++index)
        {
            if ((index & 8191u) == 0) checkpoint(cancelled);
            require(std::isfinite(samples[index]), "Analysis response contains nonfinite samples.");
            workspace[index] = samples[index];
        }
        transform.fft().performFrequencyOnlyForwardTransform(workspace.data(), true);
        checkpoint(cancelled);
        std::vector<float> result;
        result.reserve(grid.size());
        for (const auto frequency : grid)
        {
            const double bin = std::clamp(frequency * (double)fftSize / sampleRate,
                                          0.0, (double)fftSize * .5);
            const auto first = (size_t)std::floor(bin);
            const auto last = std::min(first + 1, fftSize / 2);
            const double fraction = bin - (double)first;
            const double amplitude = (1.0 - fraction) * workspace[first] + fraction * workspace[last];
            require(std::isfinite(amplitude) && amplitude >= 0.0,
                    "Analysis magnitude exceeded finite transform range.");
            result.push_back((float)(20.0 * std::log10(std::max(1.0e-9, amplitude))));
        }
        return result;
    }

    const std::vector<double>& frequencies() const noexcept { return grid; }

private:
    const Cancel& cancelled;
    std::vector<double> grid;
    FftPlanCache::Lease transform{fftOrder};
    std::vector<float> workspace;
};

const BrirAssignment* assignment(const SpatialConfiguration& configuration, const std::string& id)
{
    const auto found = std::find_if(configuration.virtualBrirs.begin(), configuration.virtualBrirs.end(),
        [&](const auto& entry) { return entry.channelId == id; });
    return found == configuration.virtualBrirs.end() ? nullptr : &*found;
}

std::vector<float> loadTarget(const BrirSourcePreparationSettings& settings,
    juce::AudioFormatManager& formats, const Cancel& cancel)
{
    if (!settings.bassEnabled) return {};
    juce::ignoreUnused(formats);
    std::vector<float> target;juce::String report,error;
    require(loadBassResponseTarget(settings.bassTargetFile,settings.bassTargetChannel,target,report,error,cancel),error);
    return target;
}

void account(size_t samples, size_t& bytes)
{
    require(samples <= maximumSamples, "Analysis source response exceeds 262144 samples.");
    bytes += samples * sizeof(float);
    require(bytes <= maximumSourceBytes, "Analysis BRIR/ORIR coefficient memory exceeds 64 MiB.");
}

void compareInverse(SpatialPreparationAnalysis& result, const HeadphoneRoomResult& recommended,
    const HeadphoneRoomResult& selected, MagnitudeDisplay& display, const Cancel& cancel)
{
    require(recommended.xtc.size() == 4 && selected.xtc.size() == 4,
            "Latency comparison requires all four FL/FR by ear XTC paths.");
    std::set<std::pair<int, int>> seen;
    for (const auto& reference : recommended.xtc)
    {
        checkpoint(cancel);
        require(reference.input >= 0 && reference.input < 2 && reference.output >= 0 && reference.output < 2
                && seen.emplace(reference.output, reference.input).second,
                "Latency comparison XTC paths have invalid or duplicate channel identities.");
        const auto match = std::find_if(selected.xtc.begin(), selected.xtc.end(), [&](const auto& path)
            { return path.input == reference.input && path.output == reference.output; });
        require(match != selected.xtc.end(), "Selected XTC inverse is missing a comparison path.");
        LatencyComparisonPath path;
        path.speakerId = reference.output == 0 ? "FL" : "FR";
        path.inputEar = reference.input;
        path.frequencyHz = display.frequencies();
        path.recommendedMagnitudeDb = display.curve(reference.taps);
        path.selectedMagnitudeDb = reference.taps == match->taps
            ? path.recommendedMagnitudeDb : display.curve(match->taps);
        path.differenceDb.resize(path.frequencyHz.size());
        for (size_t point = 0; point < path.frequencyHz.size(); ++point)
            path.differenceDb[point] = path.selectedMagnitudeDb[point] - path.recommendedMagnitudeDb[point];
        result.latencyPaths.push_back(std::move(path));
    }
}
} // namespace

SpatialImpulsePreview makeSpatialImpulsePreview(const std::array<std::vector<float>,2>& ears,
    const juce::String& scope,const std::function<bool()>& cancelled)
{
    SpatialImpulsePreview result;result.scope=scope;
    try
    {
        require(!ears[0].empty()&&ears[0].size()==ears[1].size()&&ears[0].size()<=1048576,
            "FL impulse preview requires two equal, bounded ear responses.");
        result.samples=ears[0].size();
        while((result.samples+result.samplesPerBin-1)/result.samplesPerBin>16384)result.samplesPerBin*=2;
        for(size_t ear=0;ear<2;++ear)
        {
            std::vector<float> first((result.samples+result.samplesPerBin-1)/result.samplesPerBin,-160.f);
            for(size_t n=0;n<result.samples;++n)
            {
                if((n&8191)==0)checkpoint(cancelled);
                require(std::isfinite(ears[ear][n]),"FL impulse preview contains nonfinite samples.");
                const float db=(float)(20*std::log10(std::max(1e-8,std::abs((double)ears[ear][n]))));
                first[n/result.samplesPerBin]=std::max(first[n/result.samplesPerBin],db);
                result.maximumDb=std::max(result.maximumDb,(double)db);
            }
            auto& levels=result.peakDb[ear];levels.push_back(std::move(first));
            while(levels.back().size()>1)
            {
                checkpoint(cancelled);const auto& previous=levels.back();
                std::vector<float> next;next.reserve((previous.size()+1)/2);
                for(size_t n=0;n<previous.size();n+=2)
                    next.push_back(n+1<previous.size()?std::max(previous[n],previous[n+1]):previous[n]);
                levels.push_back(std::move(next));
            }
        }
    }
    catch(const std::exception& e){result.peakDb={};result.samples=0;result.error=juce::String::fromUTF8(e.what());}
    return result;
}

SpatialPreparationAnalysis analyseSpatialPreparation(const SpatialConfiguration& configuration,
    const std::function<bool()>& cancelled)
{
    SpatialPreparationAnalysis result;
    try
    {
        checkpoint(cancelled);
        require(configuration.rawBrirPlayback && (configuration.field.enabled || configuration.destination == RenderDestination::headphones),
                "Preparation Analysis uses the measured raw BRIR headphone pipeline.");
        require(validBrirPlaybackTaps(configuration.brirPlaybackTaps), "Invalid BRIR import length for Analysis.");
        require(validLayoutKind(configuration.listeningLayout)
                && (!configuration.secondaryListeningLayout || validLayoutKind(*configuration.secondaryListeningLayout)),
                "Invalid selected Analysis layout.");
        require(validBrirSourcePreparationSettings(configuration.brirPreparation)
                && validFilterLatencySettings(configuration.filterLatency)
                && validHeadphoneRoomSettings(configuration.headphoneRoom), "Invalid preparation or latency settings.");

        auto needed = listeningLayoutFor(configuration);
        if(configuration.field.enabled||configuration.correctionMode==3||configuration.correctionMode==4)
        {
            needed.channels.clear();const auto catalogue=channelCatalogue();
            for(const auto& entry:configuration.virtualBrirs){const int at=findChannel(catalogue,entry.channelId);
                if(at>=0&&!catalogue.channels[(size_t)at].isLfe&&entry.stereoFile.isNotEmpty())needed.channels.push_back(catalogue.channels[(size_t)at]);}
        }
        else if (configuration.headphoneRoom.mode == 1) needed = makeLayout(LayoutKind::stereo);
        else if (!configuration.field.enabled && configuration.headphoneRoom.mode == 2)
            for (const auto& channel : makeLayout(LayoutKind::stereo).channels)
                if (findChannel(needed, channel.id) < 0) needed.channels.push_back(channel);
        needed=measuredResponseLayout(std::move(needed),configuration.virtualBrirs);
        require(!needed.channels.empty() && needed.channels.size() <= 32,
                "Preparation Analysis requires 1..32 selected directions.");
        juce::AudioFormatManager formats;
        formats.registerBasicFormats();
        MagnitudeDisplay display(cancelled);
        std::vector<StereoBrir> raw;
        size_t sourceBytes = 0;
        std::set<std::string> ids;
        const auto fieldPolicy=perceptualFieldPreparationPolicy(configuration);
        result.report = "Preparation Analysis is an immutable offline snapshot; installed playback and source files are unchanged.\n"
                        "Full retained-support FFT on one 512-point 20 Hz-24 kHz logarithmic display grid, 262144-point transform; "
                        "magnitude interpolation and -180 dB display floor (not guaranteed float-FFT accuracy at deep nulls). No independent normalization, smoothing or FDW in these curves.\n"
                        "Original BRIR = imported retained samples before recording-prefix removal. Effective original = selected prefix policy + direct/mean-ITD alignment + optional bass replacement and source decay. "
                        "Processed BRIR = effective original followed by optional source MIMO; this same processed source feeds all HRIR, direct, room and decoder references. Headphone EQ is excluded from these source stages.\n";
        result.report+=fieldPolicy.inactiveReason;
        for (const auto& channel : needed.channels)
        {
            checkpoint(cancelled);
            if (channel.isLfe) continue;
            require(ids.insert(channel.id).second, "Selected Analysis directions contain duplicate IDs.");
            const auto* entry = assignment(configuration, channel.id);
            require(entry != nullptr, "Missing BRIR: " + juce::String(channel.id));
            SpatialDirection direction{juce::String(channel.id), channel.azimuthDegrees, channel.elevationDegrees, channel.distanceMetres, false};
            auto loaded = loadStereoBrir(direction, juce::File(entry->stereoFile), formats,
                entry->leftChannel, entry->rightChannel, configuration.brirPlaybackTaps, cancelled, entry->stereoSha256);
            require((bool)loaded, loaded.error);
            account(loaded.response.ears[0].size(), sourceBytes);
            account(loaded.response.ears[1].size(), sourceBytes);
            if (loaded.sourceSamples > (juce::int64)loaded.response.ears[0].size())
                result.report << direction.id << ": imported tail limited from " << juce::String(loaded.sourceSamples)
                              << " to " << juce::String((int)loaded.response.ears[0].size()) << " samples.\n";
            juce::String omniError;
            if (entry->omniFile.isNotEmpty())
            {
                checkpoint(cancelled);
                if (!loadOmnidirectionalImpulse(loaded.response, juce::File(entry->omniFile), formats, omniError, entry->omniChannel))
                {
                    require(configuration.correctionMode==0, direction.id + ": " + omniError);
                    result.report << direction.id << ": optional ORIR unavailable: " << omniError << " BRIR curves remain available.\n";
                    loaded.response.omnidirectionalImpulse.clear();
                }
                checkpoint(cancelled);
            }
            else
            {
                require(configuration.correctionMode==0, "Attach an ORIR response for source correction: " + direction.id);
                result.report << direction.id << ": no optional ORIR attached; its ORIR curves are empty.\n";
            }
            account(loaded.response.omnidirectionalImpulse.size(), sourceBytes);
            PreparationChannelPlot plot;
            plot.id = direction.id;
            plot.frequencyHz = display.frequencies();
            for (size_t ear = 0; ear < 2; ++ear) plot.originalBrirDb[ear] = display.curve(loaded.response.ears[ear]);
            if (!loaded.response.omnidirectionalImpulse.empty())
                plot.originalOmniDb = display.curve(loaded.response.omnidirectionalImpulse);
            result.channels.push_back(std::move(plot));
            raw.push_back(std::move(loaded.response));
        }
        require(!raw.empty(), "No non-LFE BRIR directions selected for Analysis.");
        auto target = loadTarget(configuration.brirPreparation, formats, cancelled);
        result.report << "Prefix analysis source: " << (target.empty()?juce::String("no active bass replacement response"):
            configuration.brirPreparation.bassTargetFile+" | WAV channel "+juce::String(configuration.brirPreparation.bassTargetChannel+1)) << "\n";
        auto timing = prepareFilterLatency(raw, target, configuration.filterLatency, cancelled);
        require((bool)timing, timing.error);
        result.suggestedBrirTrimSamples = timing.suggestedBrirTrimSamples;
        result.suggestedTargetTrimSamples = timing.suggestedTargetTrimSamples;
        result.report += timing.report;
        if(configuration.correctionMode==3||configuration.correctionMode==4)
            require(applyBrirSourceOmniPrefix(timing.responses, timing.appliedBrirTrimSamples, result.error, cancelled), result.error);
        raw = std::move(timing.responses);
        target = std::move(timing.target);
        auto source = prepareProcessedBrirSource(raw, configuration, target, result.report, cancelled,
            [&](const std::vector<StereoBrir>& effective)
            {
                require(effective.size() == result.channels.size(), "Effective Analysis snapshot direction count changed.");
                for (size_t channel = 0; channel < effective.size(); ++channel)
                {
                    checkpoint(cancelled);
                    auto& plot = result.channels[channel];
                    require(plot.id == effective[channel].direction.id, "Effective Analysis snapshot direction order changed.");
                    for (size_t ear = 0; ear < 2; ++ear)
                        plot.bassBrirDb[ear] = display.curve(effective[channel].ears[ear]);
                    if (!effective[channel].omnidirectionalImpulse.empty())
                        plot.effectiveOmniDb = display.curve(effective[channel].omnidirectionalImpulse);
                }
            });
        require((bool)source, source.error);
        result.report += source.report;
        result.sourcePreparationDelayMs = (source.commonLeadSamples+source.delaySamples) / 48.0;
        result.report << "Prepared source origin: " << source.commonLeadSamples << " samples of BRIR lead + "
                      << source.delaySamples << " samples of processing delay.\n";
        for (size_t channel = 0; channel < source.responses.size(); ++channel)
        {
            for (size_t ear = 0; ear < 2; ++ear)
                result.channels[channel].correctedBrirDb[ear] = display.curve(source.responses[channel].ears[ear]);
            if (!source.responses[channel].omnidirectionalImpulse.empty())
                result.channels[channel].correctedOmniDb = display.curve(source.responses[channel].omnidirectionalImpulse);
        }
        // No later phase needs the imported copies/target. Release them before
        // the inverse and complete H*C allocate their own bounded workspaces.
        raw.clear(); raw.shrink_to_fit();
        target.clear(); target.shrink_to_fit();
        if(configuration.field.enabled)
        {
            auto decay=configuration.headphoneEtc;
            decay.enabled=configuration.field.mode>0&&configuration.field.directPolicy==1;
            if(decay.enabled){juce::String report,error;require(resolveEtcResponseTarget(configuration.headphoneEtcTargetCsv,decay,report,error,cancelled),error);result.report+=report;}
            auto field=preparePerceptualField(source.responses,fieldPolicy.field,cancelled,decay,fieldPolicy.decoderContext,&source.responses,configuration.correctionMode==0&&configuration.headphoneRoom.decayEnabled);
            require((bool)field,field.error);require(field.responses.size()==result.channels.size(),"Field analysis direction count changed.");
            for(size_t channel=0;channel<field.responses.size();++channel)for(size_t ear=0;ear<2;++ear)
                result.channels[channel].fieldBrirDb[ear]=display.curve(field.responses[channel].ears[ear]);
            checkpoint(cancelled);result.hasField=true;result.decoderReferenceFingerprint=field.decoderReferenceFingerprint;
            result.report+=field.report;
            result.report+="Common field curves include Direct/Early/Late before output trim, Headphone EQ, physical XTC and hardware correction. They are defect diagnostics, not a perceptual quality score. Physical XTC calibration is inspected in its own editor.\n";
            return result;
        }
        if (configuration.headphoneRoom.mode == 0)
        {
            result.report += "Speaker Virtualization with Stereo XTC off: no XTC inverse or modelling-delay recommendation is applicable. "
                             "Recording-prefix suggestions and source-preparation delay remain available.\n";
            return result;
        }

        // A failed inverse does not discard already valid source-stage plots.
        try
        {
            auto envelope = configuration.headphoneEtc;
            envelope.enabled = configuration.headphoneRoom.mode!=0&&configuration.headphoneRoom.designPreparation==2;
            if (envelope.enabled)
            {
                juce::String report,error;
                require(resolveEtcResponseTarget(configuration.headphoneEtcTargetCsv,envelope,report,error,cancelled),error);
                appendDecayOrderReport(envelope,configuration.brirPreparation.bassEnabled,report);
                result.report+=report;
            }
            auto recommendedSettings = configuration.headphoneRoom;
            recommendedSettings.automaticDelay = true;
            recommendedSettings.decayEnabled = false; // Source decay is already in the processed BRIR.
            // A manual requested delay is not the recommendation search bound.
            // Use the program default bound for this independent comparison.
            if (!configuration.headphoneRoom.automaticDelay) recommendedSettings.designDelayMs = 32.0;
            auto recommended = prepareHeadphoneRoom(source.responses, recommendedSettings, envelope, cancelled);
            require((bool)recommended, recommended.error);
            checkpoint(cancelled);
            result.recommendedModellingMs = (double)recommended.modellingDelaySamples / 48.0;
            result.recommendedTotalReferenceMs = (double)recommended.delaySamples / 48.0;
            const bool useRecommended = configuration.headphoneRoom.automaticDelay
                || (int)std::llround(configuration.headphoneRoom.designDelayMs * 48.0) == recommended.modellingDelaySamples;
            if (useRecommended)
            {
                result.selectedModellingMs = result.recommendedModellingMs;
                result.selectedTotalReferenceMs = result.recommendedTotalReferenceMs;
                compareInverse(result, recommended, recommended, display, cancelled);
                result.report += "Recommended and selected modelling delays are identical; one inverse design is reused and all displayed magnitude differences are exactly zero.\n";
            }
            else
            {
                auto selectedSettings = configuration.headphoneRoom;
                selectedSettings.automaticDelay = false;
                selectedSettings.decayEnabled = false;
                auto selected = prepareHeadphoneRoom(source.responses, selectedSettings, envelope, cancelled);
                require((bool)selected, selected.error);
                result.selectedModellingMs = (double)selected.modellingDelaySamples / 48.0;
                result.selectedTotalReferenceMs = (double)selected.delaySamples / 48.0;
                compareInverse(result, recommended, selected, display, cancelled);
                result.report += "Selected-delay design:\n" + selected.report;
            }
            result.report += "Recommended-delay design:\n" + recommended.report;
            result.report << "Latency summary: recommended local modelling " << juce::String(result.recommendedModellingMs, 3)
                          << " ms; selected local modelling " << juce::String(result.selectedModellingMs, 3)
                          << " ms; recommended/selected total identity reference " << juce::String(result.recommendedTotalReferenceMs, 3)
                          << "/" << juce::String(result.selectedTotalReferenceMs, 3) << " ms.\n"
                          << "Prepared source reference " << juce::String(result.sourcePreparationDelayMs, 3)
                          << " ms. The XTC model measures its own processed plant origin ("
                          << juce::String((double)recommended.referenceOriginSamples / 48.0, 3)
                          << " ms), so do not add it twice. Total reference = processed recording origin + local modelling delay.\n"
                          << "Comparison curves are generated XTC C paths: FL/FR speaker outputs by L/R ear inputs, on the same physical coefficient scale. "
                             "Difference = selected minus recommended magnitude in dB; values below -180 dB use the display floor. "
                             "Source decay determines playback H; the selected design-only gate/ETC determines H_design for C. Playback remains H*C(H_design), with the selected optional reference gain. "
                             "These figures exclude device, loopback, runtime convolution transport, output-chain DSP and filter warmup.\n";
            result.hasLatencyComparison = true;
        }
        catch (const std::exception& error)
        {
            checkpoint(cancelled);
            result.latencyPaths.clear();
            result.hasLatencyComparison = false;
            result.report += "Latency/XTC comparison unavailable: " + juce::String::fromUTF8(error.what())
                + " Source-stage plots remain valid; no playback filters were installed.\n";
        }
        checkpoint(cancelled);
    }
    catch (const std::exception& error)
    {
        result.error = juce::String::fromUTF8(error.what());
        result.decoderReferenceFingerprint.clear();
        result.hasLatencyComparison = false;
        result.latencyPaths.clear();
    }
    return result;
}
} // namespace xtc::spatial
