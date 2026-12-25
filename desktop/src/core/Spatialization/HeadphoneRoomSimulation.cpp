#include "HeadphoneRoomSimulation.h"
#include "BandDistributedXtc.h"
#include "Xtc/Generation/GeneratorRenderer.h"
#include "Xtc/Processing/MonoCorrection.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <limits>
#include <set>
#include <stdexcept>

namespace xtc::spatial
{
namespace
{
using Complex = std::complex<double>;
using Spectrum = std::vector<Complex>;
constexpr std::size_t maximumBrirTaps = 262144;
constexpr std::size_t xtcTaps = 4096;
constexpr double twoPi = 6.283185307179586476925286766559;

void require (bool valid, const char* message)
{
    if (! valid) throw std::runtime_error (message);
}

void checkCancelled (const std::function<bool()>& cancelled)
{
    if (cancelled && cancelled()) throw std::runtime_error ("Headphone room preparation cancelled.");
}

void transform (Spectrum& values, bool inverse, const std::function<bool()>& cancelled)
{
    const auto count = values.size();
    for (std::size_t i = 1, j = 0; i < count; ++i)
    {
        if ((i & 8191u) == 0) checkCancelled (cancelled);
        auto bit = count >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) std::swap (values[i], values[j]);
    }
    for (std::size_t length = 2; length <= count; length <<= 1)
    {
        checkCancelled (cancelled);
        const auto step = std::polar (1.0, (inverse ? twoPi : -twoPi) / (double) length);
        for (std::size_t start = 0; start < count; start += length)
        {
            Complex phase = 1.0;
            for (std::size_t j = 0; j < length / 2; ++j)
            {
                const auto first = values[start + j];
                const auto second = values[start + j + length / 2] * phase;
                values[start + j] = first + second;
                values[start + j + length / 2] = first - second;
                phase *= step;
            }
        }
    }
    if (inverse) for (auto& value : values) value /= (double) count;
}

Spectrum spectrum (const std::vector<float>& signal, std::size_t count,
                   const std::function<bool()>& cancelled)
{
    Spectrum result (count);
    for (std::size_t i = 0; i < signal.size(); ++i) result[i] = signal[i];
    transform (result, false, cancelled);
    return result;
}

int referenceOrigin (const std::array<const StereoBrir*, 2>& plant,
    juce::String& report, const std::function<bool()>& cancelled)
{
    int origin = std::numeric_limits<int>::max();
    for (const auto* speaker : plant)
        for (std::size_t ear = 0; ear < 2; ++ear)
        {
            checkCancelled (cancelled);
            const auto& samples = speaker->ears[ear];
            const auto largest = std::max_element (samples.begin(), samples.end(),
                [] (float a, float b) { return std::abs (a) < std::abs (b); });
            if (*largest == 0.0f) continue; // Silent cross-paths cannot define time origin.
            const auto direct = detectBrirDirectArrival (samples, 12.0, cancelled);
            checkCancelled (cancelled);
            const int peak = direct ? direct.peakSample : (int) std::distance (samples.begin(), largest);
            origin = std::min (origin, peak);
            report += speaker->direction.id + (ear == 0 ? " left" : " right") + " model-origin anchor "
                + juce::String (peak) + (direct ? " (validated direct peak).\n"
                    : " (absolute-peak fallback: " + direct.error + ").\n");
        }
    require (origin != std::numeric_limits<int>::max(), "Headphone room plant is silent.");
    report += "Common reference origin " + juce::String (origin)
        + " samples (minimum non-silent path anchor); shifts only the desired identity reference. "
          "Playback retains every source-room sample and its prefix; any design-only extraction is reported separately.\n";
    return origin;
}

std::vector<MimoConvolver::Path> combine (const std::array<const StereoBrir*, 2>& plant,
    const std::vector<MimoConvolver::Path>& inverse, const std::function<bool()>& cancelled,double plantScale=1.0)
{
    require(std::isfinite(plantScale)&&plantScale>0,"Invalid virtual playback plant reference scale.");
    std::array<std::size_t, 2> support {};
    for (std::size_t ear = 0; ear < 2; ++ear)
        for (const auto* speaker : plant)
            support[ear] = std::max (support[ear], speaker->ears[ear].size() + xtcTaps - 1);
    const auto longest = std::max (support[0], support[1]);
    require (longest <= maximumBrirTaps + xtcTaps - 1, "Headphone room transfer exceeds complete linear support capacity.");
    std::size_t count = 1;
    while (count < longest) count <<= 1;
    std::array<std::array<Spectrum, 2>, 2> h, c;
    for (std::size_t speaker = 0; speaker < 2; ++speaker)
        for (std::size_t ear = 0; ear < 2; ++ear)
            h[ear][speaker] = spectrum (plant[speaker]->ears[ear], count, cancelled);

    require (inverse.size() == 4, "Headphone room XTC must contain four paths.");
    for (const auto& path : inverse)
    {
        require (path.input >= 0 && path.input < 2 && path.output >= 0 && path.output < 2
            && path.taps.size() == xtcTaps, "Headphone room XTC path is invalid.");
        auto& destination = c[(std::size_t) path.output][(std::size_t) path.input];
        require (destination.empty(), "Headphone room XTC contains a duplicate path.");
        destination = spectrum (path.taps, count, cancelled);
    }
    std::vector<MimoConvolver::Path> result;
    result.reserve (4);
    for (int ear = 0; ear < 2; ++ear)
        for (int input = 0; input < 2; ++input)
        {
            checkCancelled (cancelled);
            Spectrum response (count);
            for (std::size_t k = 0; k < count; ++k)
            {
                if ((k & 8191u) == 0) checkCancelled (cancelled);
                response[k] = h[(std::size_t) ear][0][k] * c[0][(std::size_t) input][k]
                    + h[(std::size_t) ear][1][k] * c[1][(std::size_t) input][k];
            }
            transform (response, true, cancelled);
            MimoConvolver::Path path { input, ear, std::vector<float> (support[(std::size_t) ear]) };
            for (std::size_t i = 0; i < path.taps.size(); ++i)
            {
                const double sample=response[i].real()*plantScale;
                require (std::isfinite (sample) && std::isfinite (response[i].imag())
                    && std::abs (sample) <= std::numeric_limits<float>::max(),
                    "Headphone room transfer contains nonfinite or out-of-range coefficients.");
                path.taps[i] = (float) sample;
            }
            result.push_back (std::move (path));
        }
    return result;
}
} // namespace

bool validHeadphoneRoomSettings (const HeadphoneRoomSettings& settings) noexcept
{
    return settings.mode >= 0 && settings.mode <= 2
        && settings.designPreparation>=0 && settings.designPreparation<=2
        && std::isfinite(settings.designWindowMs) && settings.designWindowMs>=.5 && settings.designWindowMs<=20
        && std::isfinite (settings.relativeRegularization)
        && settings.relativeRegularization >= 1.0e-8 && settings.relativeRegularization <= 1.0
        && generation::valid(settings.generator)
        && (!settings.physicalReferencePlayback||(settings.useSpeakerGenerator&&(settings.mode==0||settings.mode==1)))
        && settings.generator.positionRange==generation::PositionRange::point && !settings.generator.positionPenalty
        && std::isfinite (settings.designDelayMs) && settings.designDelayMs >= 0.0 && settings.designDelayMs <= 64.0;
}

HeadphoneRoomResult prepareHeadphoneRoom (const std::vector<StereoBrir>& source,
    const HeadphoneRoomSettings& settings, const acoustic::EtcSettings& envelope,
    const std::function<bool()>& cancelled, bool processOmnidirectional)
{
    HeadphoneRoomResult result;
    const auto preparationStarted=juce::Time::getMillisecondCounterHiRes();
    try
    {
        checkCancelled (cancelled);
        require (validHeadphoneRoomSettings (settings), "Invalid headphone room mode, regularization (1e-8 to 1), or modelling delay (0 to 64 ms).");
        require(settings.mode == 0 || (settings.mode == 1 && settings.useSpeakerGenerator
                && generation::publicStereoSupported(settings.generator)), "Unsupported virtual XTC settings.");
        const bool monoRequested=settings.mode!=0&&settings.generator.monoCorrection!=generation::MonoCorrectionMode::off;
        require(!monoRequested||(settings.mode==1&&settings.useSpeakerGenerator),
            "Mono correction requires fixed stereo audition with the selected Speaker generator; multichannel and legacy ear-target modes are unsupported.");
        require (! source.empty() && source.size() <= 32, "Headphone room preparation requires 1 to 32 BRIR directions.");
        std::set<juce::String> ids;
        for (const auto& response : source)
        {
            checkCancelled (cancelled);
            require (response.sampleRate == 48000.0, "Headphone room preparation requires 48 kHz BRIRs.");
            require (response.direction.id.isNotEmpty() && ids.insert (response.direction.id).second,
                "Headphone room BRIR directions must have unique nonempty identifiers.");
            for (const auto& ear : response.ears)
            {
                require (! ear.empty() && ear.size() <= maximumBrirTaps,
                    "Headphone room BRIR paths must contain 1 to 262144 samples.");
                for (float value : ear) require (std::isfinite (value), "Headphone room BRIR contains nonfinite samples.");
            }
        }
        result.responses = source;
        result.report = "Headphone room: retained BRIR sample-zero timing and recorded scale; no independent ear/path alignment or normalization.\n";
        if (settings.decayEnabled)
        {
            auto decay = envelope;
            decay.enabled = true;
            result.analysis.resize (result.responses.size());
            for (std::size_t index = 0; index < result.responses.size(); ++index)
            {
                auto& response = result.responses[index];
                auto& analysis = result.analysis[index];
                analysis.before = response.ears;
                checkCancelled (cancelled);
                if (response.direction.lowFrequencyEffects) continue;
                std::array<BrirDirectArrival, 2> arrival;
                for (std::size_t ear = 0; ear < 2; ++ear)
                {
                    arrival[ear] = detectBrirDirectArrival (response.ears[ear], 12.0, cancelled);
                    if (! arrival[ear]) throw std::runtime_error ((response.direction.id
                        + (ear == 0 ? " left: " : " right: ") + arrival[ear].error).toStdString());
                }
                const int direct = std::max (arrival[0].peakSample, arrival[1].peakSample);
                auto matched = acoustic::matchEtcEnvelope ({ response.ears[0], response.ears[1] },
                    response.sampleRate, direct, decay, cancelled);
                if (! matched) throw std::runtime_error ((response.direction.id + ": "
                    + juce::String (matched.cancelled ? "ETC cancelled." : matched.error)).toStdString());
                response.ears[0] = std::move (matched.channels[0]);
                response.ears[1] = std::move (matched.channels[1]);
                analysis.etc = std::move (matched.traces);
                if(processOmnidirectional&&!response.omnidirectionalImpulse.empty())
                {
                    const auto directOmni=detectBrirDirectArrival(response.omnidirectionalImpulse,12,cancelled);
                    require(bool(directOmni),"Source ETC requires a credible ORIR direct arrival.");
                    auto omni=acoustic::matchEtcEnvelope({response.omnidirectionalImpulse},response.sampleRate,
                        directOmni.peakSample,decay,cancelled);
                    if(!omni)throw std::runtime_error(omni.cancelled?"Source ORIR ETC cancelled.":omni.error);
                    response.omnidirectionalImpulse=std::move(omni.channels[0]);
                }
                result.report += response.direction.id + ": direct L/R " + juce::String (arrival[0].peakSample)
                    + "/" + juce::String (arrival[1].peakSample) + ", protected prefix "
                    + juce::String (matched.protectedSamples) + " samples; total energy "
                    + juce::String (matched.energyChangeDb, 3) + " dB; late energy "
                    + juce::String (matched.lateEnergyChangeDb, 3) + " dB. "
                    + juce::String (matched.report) + "\n";
            }
        }
        else result.report += "Anechoic-like ETC decay is off: supplied BRIR samples are unchanged.\n";

        if (settings.mode == 0)
        {
            result.report += "Speaker Virtualization; Stereo XTC is off.\n";
            checkCancelled (cancelled);
            return result;
        }
        std::array<const StereoBrir*, 2> plant {};
        for (const auto& response : result.responses)
        {
            if (response.direction.lowFrequencyEffects) continue;
            if (response.direction.id == "FL") plant[0] = &response;
            if (response.direction.id == "FR") plant[1] = &response;
        }
        require (plant[0] != nullptr && plant[1] != nullptr,
            "Headphone room XTC requires both FL and FR BRIRs from the same selected room.");
        // Playback H remains the selected source room. Only C's design plant is extracted.
        const auto playbackPlant=plant;
        std::array<StereoBrir,2> designResponses{*plant[0],*plant[1]};
        const bool research = settings.useSpeakerGenerator && generation::isResearchXtc (settings.generator.kind);
        const int preparation = research ? 0 : settings.designPreparation;
        if(preparation!=0)
        {
            for(auto& response:designResponses)
            {
                const auto left=detectBrirDirectArrival(response.ears[0],12.0,cancelled);
                const auto right=detectBrirDirectArrival(response.ears[1],12.0,cancelled);
                require(left&&right,"Virtual XTC direct extraction requires credible L/R arrivals.");
                const int direct=std::max(left.peakSample,right.peakSample);
                if(preparation==1)
                {
                    const int end=direct+(int)std::lround(settings.designWindowMs*48);
                    for(auto& ear:response.ears)
                        for(int n=end;n<(int)ear.size();++n)
                            ear[(size_t)n]*=n>=end+48?0.f:(float)(.5+.5*std::cos(juce::MathConstants<double>::pi*(n-end)/48.));
                }
                else
                {
                    auto decay=envelope;decay.enabled=true;
                    auto extracted=acoustic::matchEtcEnvelope({response.ears[0],response.ears[1]},48000,direct,decay,cancelled);
                    if(!extracted)throw std::runtime_error(extracted.cancelled
                        ? "Virtual XTC design ETC cancelled."
                        : (extracted.error.empty()?"Virtual XTC design ETC extraction failed.":extracted.error));
                    response.ears={std::move(extracted.channels[0]),std::move(extracted.channels[1])};
                    result.report+=response.direction.id+": design-only ETC late energy "+juce::String(extracted.lateEnergyChangeDb,3)+" dB.\n";
                }
            }
        }
        // The design FFT needs equal support. Keep playback lengths and sample zero intact.
        std::size_t support=0;
        for(const auto& response:designResponses)
            for(const auto& ear:response.ears)support=std::max(support,ear.size());
        for(auto& response:designResponses)
            for(auto& ear:response.ears)ear.resize(support);
        plant={&designResponses[0],&designResponses[1]};
        result.report+="One imported FL/FR BRIR set: playback H retained; XTC design response = "
            +juce::String(preparation==0?"full response":preparation==1?"short linked-ear gate":"frequency-dependent anechoic decay")
            +". Audition is retained H * C(design response). No separate virtual-XTC measurement import.\n";
        BandXtcSettings design;
        design.relativeRegularization = settings.relativeRegularization;
        design.isCancelled = cancelled;
        design.maximumPlantTaps = (int) maximumBrirTaps;
        design.referenceOriginSamples = referenceOrigin (playbackPlant, result.report, cancelled);
        result.referenceOriginSamples=design.referenceOriginSamples;
        design.referenceDelaySamples = research ? 1920 : (int) std::llround (settings.designDelayMs * 48.0);
        design.automaticDelay = settings.automaticDelay;
        // Explicitly scoped defect correction: solve the retained causal FIR
        // instead of scaling away the measured truncation-induced overshoot.
        design.refineFiniteSupport = true;
        BandXtcResult inverse;
        if (!settings.useSpeakerGenerator)
        {
            inverse = designBandDistributedXtc ({ plant[0]->ears, plant[1]->ears }, design);
            if (! inverse.success()) throw std::runtime_error (inverse.error);
            result.xtc = inverse.paths;
            result.delaySamples = inverse.delaySamples;
            result.modellingDelaySamples=inverse.delaySamples-result.referenceOriginSamples;
            result.unscaledTransferPeakDb = inverse.peakTransferGainDb;
            result.designTransferRmsError = inverse.transferRmsError;
        }
        else
        {
            // Intentional WAV order FLL, FLR, FRL, FRR; no second conditioning.
            const auto contextStarted=juce::Time::getMillisecondCounterHiRes();
            auto measurement=BrirData::createFromChannels("Prepared headphone FL/FR room",48000,
                {plant[0]->ears[0],plant[0]->ears[1],plant[1]->ears[0],plant[1]->ears[1]});
            require(measurement!=nullptr,"Cannot form headphone XTC design input.");
            adaptive::Settings request;
            request.generator=generation::forStereoPlayback(settings.generator); request.outputGainDb=0;
            const bool fdrp=generation::isFdrp(settings.generator.kind);
            const int generatorDelay=design.referenceDelaySamples+(fdrp?result.referenceOriginSamples:0);
            require(generatorDelay<3840,"FDRP recording origin plus modelling delay exceeds its 3840-tap core. Remove a common recording prefix or select a shorter delay.");
            request.filterLength=4096; request.designDelaySamples=generatorDelay+(fdrp?128:0);
            request.publicStaticMinimumRegularizationDb=adaptive::publicStaticMinimumRegularizationOffDb;
            auto context=adaptive::createDesign(*measurement,request,adaptive::StaticDesignSource::personalizedMeasuredBrir);
            checkCancelled(cancelled);
            require(context && context->isValid(),"Speaker XTC design context is invalid.");
            result.report+="XTC context preparation ms: "+juce::String(juce::Time::getMillisecondCounterHiRes()-contextStarted,3)+".\n";
            const auto bankStarted=juce::Time::getMillisecondCounterHiRes();
            auto bank=generation::renderBank({generation::singlePosition(context)},cancelled,
                {generatorDelay,settings.automaticDelay,fdrp?result.referenceOriginSamples:0});
            if(!bank)throw std::runtime_error(bank.error.toStdString());
            result.report+="XTC selected-generator bank ms: "+juce::String(juce::Time::getMillisecondCounterHiRes()-bankStarted,3)+".\n";
            const auto& filter=bank.filters.front();
            if(settings.physicalReferencePlayback)
            {
                if(research)
                    result.report+="Research XTC retains its declared raw-BRIR input units; no public physical-reference scale is inserted.\n";
                else
                {
                    require(filter.publicStaticPhysicalPlant,"Virtual audition generator does not declare compatible physical-reference units.");
                    require(std::isfinite(filter.publicStaticPhysicalPlantScale)&&filter.publicStaticPhysicalPlantScale>0,
                        "Virtual audition generator has an invalid physical-reference scale.");
                    result.playbackPlantScale=filter.publicStaticPhysicalPlantScale;
                    result.report+="Virtual playback plant uses the generator's same common a="+juce::String(result.playbackPlantScale,12)
                        +" on H only: (aH)*C. Physical C and source recordings are unchanged; this is not output trim or RMS matching.\n";
                }
            }
            if(monoRequested)
            {
                // Playback copies the exact unscaled C, not its suggested
                // input attenuation. Bind to those same taps at canonical trim1.
                auto monoSource=filter;monoSource.outputTrimLinear=1.0;
                juce::String monoError;
                auto monoProfile=buildMonoCorrectionProfile(monoSource,monoError,cancelled);
                if(!monoProfile)throw std::runtime_error((monoError.isNotEmpty()?monoError:juce::String("Virtual Stereo mono preparation failed.")).toStdString());
                result.monoParentW4=filter.impulseResponses;
                result.monoProfile=std::move(monoProfile);
            }
            for(int output=0;output<2;++output)for(int input=0;input<2;++input)
                result.xtc.push_back({input,output,filter.impulseResponses[(size_t)(output*2+input)]});
            result.modellingDelaySamples=filter.designDelaySamples-(fdrp?result.referenceOriginSamples:0);
            result.delaySamples=result.referenceOriginSamples+result.modellingDelaySamples;
            result.report+="Speaker generator requested: "+juce::String(generation::name(settings.generator.kind))
                +"; effective: "+juce::String(generation::name(filter.effectiveGenerator))+".\n";
            if(settings.generator.kind==generation::GeneratorKind::fdrpImproved)
                result.report+="The retired Improved selection uses FDRP (Original) for new stereo filters.\n";
            if (research)
                result.report += "Research XTC uses the complete current FL/FR BRIR and compares its direct, early and full responses.\n";
            else
                result.report+="Same Speaker generator, one measured position, no extra conditioning. Native Speaker target (FDRP: identity; RACE/Regularized: ipsilateral response) and common physical scale retained; not the legacy unit-ear inverse. Suggested input trim is not applied automatically.\n";
            result.report+=filter.summary+"\n";
        }
        plant=playbackPlant;
        const auto compositionStarted=juce::Time::getMillisecondCounterHiRes();
        result.transfer = combine (plant, result.xtc, cancelled,result.playbackPlantScale);
        result.report+="XTC full H*C composition ms: "+juce::String(juce::Time::getMillisecondCounterHiRes()-compositionStarted,3)+".\n";
        if(settings.useSpeakerGenerator||settings.designPreparation!=0)
        {
            generation::math::Impulses h; size_t fftSize=1;
            for(const auto& path:result.transfer)
            {
                h[(size_t)(path.output*2+path.input)].assign(path.taps.begin(),path.taps.end());
                while(fftSize<path.taps.size())fftSize*=2;
            }
            const auto response=generation::math::spectrumFromImpulses(h,fftSize);
            double peak=0;
            for(size_t k=0;k<response.size();++k)
            {
                if((k&8191u)==0)checkCancelled(cancelled);
                const double hz=48000.0*k/fftSize;
                if(hz<20||hz>20000)continue;
                const auto& m=response[k];
                const double aa=std::norm(m[0])+std::norm(m[2]),dd=std::norm(m[1])+std::norm(m[3]);
                const auto cross=std::conj(m[0])*m[1]+std::conj(m[2])*m[3];
                peak=std::max(peak,std::sqrt(std::max(0.0,.5*(aa+dd+std::sqrt((aa-dd)*(aa-dd)+4*std::norm(cross))))));
            }
            result.unscaledTransferPeakDb=20*std::log10(std::max(1e-20,peak));
            result.report+="Actual unscaled H*C peak (20 Hz-20 kHz): "+juce::String(result.unscaledTransferPeakDb,4)+" dB.\n";
        }
        result.finalTransferPeakDb=result.unscaledTransferPeakDb;
        result.report+="XTC preparation through spectral QA ms: "+juce::String(juce::Time::getMillisecondCounterHiRes()-preparationStarted,3)+".\n";
        if (settings.mode == 1 && settings.matchReferenceLevel)
        {
            // User-selected stereo comparison reference, disabled by default.
            // This runs only AFTER the finite inverse passes its unscaled QA.
            double referenceEnergy = 0.0, transferEnergy = 0.0;
            for (const auto* speaker : plant) for (const auto& ear : speaker->ears)
                for (float value : ear) referenceEnergy += (double) value * value*result.playbackPlantScale*result.playbackPlantScale;
            for (const auto& path : result.transfer)
                for (float value : path.taps) transferEnergy += (double) value * value;
            require (referenceEnergy > 0.0 && transferEnergy > 0.0
                && std::isfinite (referenceEnergy) && std::isfinite (transferEnergy),
                "Headphone room white-noise reference energy is invalid.");
            const double gain = std::sqrt (referenceEnergy / transferEnergy);
            require (std::isfinite (gain) && gain > 0.0, "Headphone room reference gain is invalid.");
            if(result.monoProfile)result.monoReferenceGainLinear=gain;
            result.referenceLevelGainDb = 20.0 * std::log10 (gain);
            for (auto& path : result.xtc) for (auto& value : path.taps)
            {
                value = (float) ((double) value * gain);
                require (std::isfinite (value), "Headphone room reference-matched XTC exceeds float32 range.");
            }
            // Re-render final float32 C to preserve the exact paired H*C model.
            result.transfer = combine (plant, result.xtc, cancelled,result.playbackPlantScale);
            result.finalTransferPeakDb = result.unscaledTransferPeakDb + result.referenceLevelGainDb;
            result.report += "Selected stereo reference level: one common " + juce::String (result.referenceLevelGainDb, 6)
                + " dB factor on C and H*C, matching total output white-noise energy of the processed FL/FR BRIR "
                  "for both ears and independent inputs. This optional comparison reference is not peak limiting.\n";
        }
        else result.report += settings.mode == 2
            ? "Multichannel target scale retained; stereo reference-level matching is inactive.\n"
              : (settings.useSpeakerGenerator?"Stereo reference-level matching is off; native Speaker target scale retained.\n"
                                             :"Stereo reference-level matching is off; unit ear-target scale retained.\n");
        result.report += settings.mode == 1
            ? "Stereo ear input -> XTC -> simulated FL/FR BRIR -> Headphone EQ.\n"
            : "Multichannel BRIR ear target -> XTC -> simulated FL/FR BRIR -> Headphone EQ.\n";
        if(result.monoProfile)
            result.report+=result.monoProfile->description()+" Nonlinear common processing precedes C/H*C. Its parent is the unscaled virtual C at trim 1; the existing optional common comparison gain remains separate. Linear H*C QA and reference RMS exclude this programme-dependent stage; they do not certify its full output or subjective quality.\n";
        result.report += "C is designed from H_design (the selected full/gated/decayed response); playback retains the complete source-room waveform. "
            +juce::String(settings.physicalReferencePlayback?"Playback plant uses the explicitly recorded generator-reference units; physical C is unchanged. "
                :"Legacy raw-recording H*C scale is retained. ")
            +"Full linear convolution retained; optional comparison-reference matching remains separate.\n";
        if(!settings.useSpeakerGenerator)
        {
        result.report += "Finite causal inverse: fixed requested regularization, 3840-tap constrained core plus the common 257-tap LP; "
            + juce::String (inverse.refinementIterations) + " CG iterations across both inputs. Design-response H_design*C dense-grid peak "
            + juce::String (inverse.beforeRefinementPeakTransferGainDb, 4) + " -> "
            + juce::String (inverse.peakTransferGainDb, 4) + " dB; flat 20 Hz-20 kHz relative RMS error "
            + juce::String (inverse.beforeRefinementRmsError, 6) + " -> " + juce::String (inverse.transferRmsError, 6)
            + ". These design QA values precede optional reference matching; retained playback H*C final peak "
            + juce::String (result.finalTransferPeakDb, 4)
            + " dB. Finite support remains an approximation, not an ideal inverse or clipping guarantee.\n";
        for (std::size_t input = 0; input < inverse.refinementColumns.size(); ++input)
        {
            const auto& diagnostic = inverse.refinementColumns[input];
            result.report += juce::String (input == 0 ? "Left" : "Right") + " input finite solve: "
                + juce::String (diagnostic.iterations) + " iterations; " + juce::String (diagnostic.stopReason)
                + "; true residual norm " + juce::String (diagnostic.initialTrueResidualNorm, 12)
                + " -> " + juce::String (diagnostic.finalTrueResidualNorm, 12)
                + ", relative to initial " + juce::String (diagnostic.relativeTrueResidual, 12)
                + "; fixed-regularization objective " + juce::String (diagnostic.objectiveBefore, 9)
                + " -> " + juce::String (diagnostic.objectiveAfter, 9) + ".\n";
        }
        result.report += "Generator: existing regularized band-distributed XTC (one FL/FR pair), relative regularization "
            + juce::String (settings.relativeRegularization, 8) + "; scalar regularization "
            + juce::String (inverse.regularization, 12) + ". Design-response FIR QA: relative ear error "
            + juce::String (inverse.relativeEarError, 6) + ", mean XTC " + juce::String (inverse.meanXtcDb, 2)
            + " dB, peak filter gain " + juce::String (inverse.peakFilterGainDb, 2) + " dB.\n";
        result.report += "Design-response FIR band QA (Hz / relative ear error / XTC dB / filter gain dB):\n";
        for (const auto& band : inverse.bands)
            result.report += juce::String (band.frequencyHz, 1) + " / "
                + juce::String (band.achievedRelativeEarError, 6) + " / "
                + juce::String (band.achievedXtcDb, 2) + " / "
                + juce::String (band.achievedFilterGainDb, 2) + "\n";
        }
        if (research)
            result.report += "Research FIR modelling delay: 1920 samples (40 ms). Reference arrival: "
                + juce::String (result.referenceOriginSamples) + " samples.\n";
        else
        {
        result.report += "Common modelling delay " + juce::String (result.delaySamples)
            + " samples (reference origin " + juce::String (design.referenceOriginSamples)
            + " + local " + juce::String (result.modellingDelaySamples)
            + "); existing 257-tap minimum-phase 20-22 kHz low-pass adds frequency-dependent phase, "
              "not a fixed 128-sample delay. This transfer does not include runtime convolution transport latency.\n";
        result.report += juce::String (settings.automaticDelay ? "Automatic local-delay search bounded by " : "Manual local delay ")
            + juce::String (settings.designDelayMs, 3) + " ms (" + juce::String (design.referenceDelaySamples) + " samples).\n";
        }
        result.report += "Headphone simulation of this exact BRIR model; not a measurement of physical speaker cancellation "
            "or a guarantee of anechoic reconstruction.\n";
        checkCancelled (cancelled);
        return result;
    }
    catch (const std::exception& error)
    {
        result.monoProfile.reset();result.monoParentW4={};result.monoReferenceGainLinear=1.0;
        result.responses.clear();
        result.analysis.clear();
        result.transfer.clear();
        result.xtc.clear();
        result.delaySamples = 0;
        result.error = juce::String::fromUTF8 (error.what());
        return result;
    }
}
} // namespace xtc::spatial
