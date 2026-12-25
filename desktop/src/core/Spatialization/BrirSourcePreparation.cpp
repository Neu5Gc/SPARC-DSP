#include "BrirSourcePreparation.h"
#include "BrirCorrespondenceAlignment.h"

#include <algorithm>
#include <cmath>
#include <complex>
#include <limits>
#include <numeric>
#include <set>
#include <stdexcept>

namespace xtc::spatial
{
namespace
{
constexpr double pi = 3.14159265358979323846, fs = 48000.0;
constexpr int pointsPerOctave = 96, kernelSize = 2049, kernelDelay = 1024;
constexpr size_t maximumInput = 262144, maximumOutput = 262144;
using Complex = std::complex<double>;
using Cancel = std::function<bool()>;

void require (bool ok, const char* text) { if (! ok) throw std::runtime_error (text); }
void checkpoint (const Cancel& cancel)
{ if (cancel && cancel()) throw std::runtime_error ("BRIR source preparation cancelled."); }
double db (double amplitude) { return 20.0 * std::log10 (std::max (amplitude, 1.0e-30)); }
double linear (double valueDb) { return std::pow (10.0, valueDb / 20.0); }
double rise (double f, double low, double high)
{
    const double t = std::clamp (std::log (f / low) / std::log (high / low), 0.0, 1.0);
    return 0.5 - 0.5 * std::cos (pi * t);
}
double bassWeight (double f, const BrirSourcePreparationSettings& settings)
{
    if (f <= settings.crossoverLowHz) return 1.0;
    if (f >= settings.crossoverHighHz) return 0.0;
    return 1.0 - rise (f, settings.crossoverLowHz, settings.crossoverHighHz);
}
bool finiteSignal (const std::vector<float>& samples, size_t maximum)
{
    return samples.size() >= 64 && samples.size() <= maximum
        && std::all_of (samples.begin(), samples.end(), [] (float value) { return std::isfinite (value); });
}
int maximumIndex (const std::vector<float>& samples)
{
    const auto found = std::max_element (samples.begin(), samples.end(), [] (float a, float b) { return std::abs(a) < std::abs(b); });
    require (found != samples.end() && std::abs (*found) > 1.0e-25f, "BRIR preparation cannot analyse a silent response.");
    return (int) std::distance (samples.begin(), found);
}
std::vector<double> frequencies()
{
    std::vector<double> values;
    for (int i = 0; ; ++i)
    {
        const double f = 20.0 * std::pow (2.0, (double) i / pointsPerOctave);
        if (f > 20000.0) break;
        values.push_back (f);
    }
    return values;
}
std::vector<double> gaussianFdw (const std::vector<float>& samples, int originalPeak,
                                 const std::vector<double>& f, const Cancel& cancel)
{
    std::vector<double> result (f.size());
    for (size_t k = 0; k < f.size(); ++k)
    {
        checkpoint (cancel);
        const double sigmaSamples = 6.0 * fs / (2.0 * std::sqrt (2.0 * std::log (2.0)) * f[k]);
        const int radius = (int) std::floor (4.0 * sigmaSamples);
        const int begin = std::max (0, originalPeak - radius);
        const int end = std::min ((int) samples.size() - 1, originalPeak + radius);
        Complex sum {};
        const auto step = std::polar (1.0, -2.0 * pi * f[k] / fs);
        auto phase = std::polar (1.0, -2.0 * pi * f[k] * (begin - originalPeak) / fs);
        for (int n = begin; n <= end; ++n)
        {
            const double t = (n - originalPeak) / sigmaSamples;
            sum += (double) samples[(size_t) n] * std::exp (-0.5 * t * t) * phase;
            phase *= step;
        }
        result[k] = db (std::abs (sum));
    }
    // Gaussian magnitude-dB smoothing, nearest-edge extension, FWHM 1/3 oct.
    const double sigma = pointsPerOctave / (6.0 * std::sqrt (2.0 * std::log (2.0)));
    const int radius = (int) std::floor (4.0 * sigma + 0.5);
    std::vector<double> smoothed (result.size());
    for (int k = 0; k < (int) result.size(); ++k)
    {
        double sum = 0.0, weight = 0.0;
        for (int j = -radius; j <= radius; ++j)
        {
            const double w = std::exp (-0.5 * j * j / (sigma * sigma));
            sum += w * result[(size_t) std::clamp (k + j, 0, (int) result.size() - 1)]; weight += w;
        }
        smoothed[(size_t) k] = sum / weight;
    }
    return smoothed;
}
double bandMean (const std::vector<double>& values, const std::vector<double>& f, double lo, double hi)
{
    double sum = 0.0; int count = 0;
    for (size_t k = 0; k < f.size(); ++k) if (f[k] >= lo && f[k] <= hi) { sum += values[k]; ++count; }
    require (count > 0, "BRIR preparation analysis band is empty.");
    return sum / count;
}
double median (std::vector<double> values)
{
    require (! values.empty(), "BRIR preparation has no unique reference responses.");
    std::sort (values.begin(), values.end());
    const auto n = values.size(); return (values[n / 2] + values[(n - 1) / 2]) * 0.5;
}
void fft (std::vector<Complex>& values, bool inverse, const Cancel& cancel)
{
    const auto n = values.size();
    for (size_t i = 1, j = 0; i < n; ++i)
    {
        auto bit = n >> 1; for (; j & bit; bit >>= 1) j ^= bit; j ^= bit;
        if (i < j) std::swap (values[i], values[j]);
    }
    for (size_t length = 2; length <= n; length <<= 1)
    {
        checkpoint (cancel);
        const auto step = std::polar (1.0, (inverse ? 2.0 : -2.0) * pi / (double) length);
        for (size_t offset = 0; offset < n; offset += length)
        {
            Complex phase = 1.0;
            for (size_t j = 0; j < length / 2; ++j)
            {
                const auto a = values[offset+j], b = values[offset+j+length/2] * phase;
                values[offset+j] = a+b; values[offset+j+length/2] = a-b; phase *= step;
            }
        }
    }
    if (inverse) for (auto& v : values) v /= (double) n;
}
std::vector<double> bassKernel (const BrirSourcePreparationSettings& settings, const Cancel& cancel)
{
    // Frequency sampling with a large zero-phase grid; symmetric Blackman
    // window makes a bounded causal FIR approximation, not D27's infinite FFT mask.
    constexpr size_t grid = 65536;
    std::vector<Complex> spectrum (grid);
    for (size_t k = 0; k < grid; ++k)
        spectrum[k] = bassWeight (fs * (double) std::min (k, grid-k) / grid, settings);
    fft (spectrum, true, cancel);
    std::vector<double> kernel (kernelSize);
    for (int n = 0; n < kernelSize; ++n)
    {
        const int lag = n - kernelDelay;
        const double w = .42 - .5*std::cos (2*pi*n/(kernelSize-1)) + .08*std::cos (4*pi*n/(kernelSize-1));
        kernel[(size_t) n] = spectrum[(size_t) (lag < 0 ? (int) grid + lag : lag)].real() * w;
    }
    // Unit DC is a crossover definition, not an audio-output normalisation.
    const double dc = std::accumulate (kernel.begin(), kernel.end(), 0.0);
    require (std::isfinite (dc) && dc > .5, "Native BRIR bass crossover DC is invalid.");
    for (auto& value : kernel) value /= dc;
    return kernel;
}
std::vector<float> blend (const std::vector<float>& b, const std::vector<float>& target, int sourceLead,
                          int targetLead, double gain, const std::vector<Complex>& kernel,
                          size_t outputLength, const BrirSourcePreparationSettings& settings,
                          BrirSourcePreparationResult& result, const Cancel& cancel)
{
    std::vector<Complex> original (kernel.size()), replacement (kernel.size());
    for (size_t n = 0; n < b.size(); ++n) original[n+(size_t)sourceLead] = b[n];
    for (size_t n = 0; n < target.size(); ++n) replacement[n+(size_t)targetLead] = target[n] * gain;
    fft (original, false, cancel); fft (replacement, false, cancel);
    for (size_t k = 0; k < kernel.size(); ++k)
    {
        const auto delay = std::polar (1.0, -2.0*pi*(double)k*kernelDelay/(double)kernel.size());
        const auto a = (delay-kernel[k])*original[k], bPart = kernel[k]*replacement[k];
        const double f = fs*(double)k/kernel.size();
        if (f >= settings.crossoverLowHz && f <= settings.crossoverHighHz)
        {
            const double denominator = std::abs(a)+std::abs(bPart);
            if (denominator > 1.0e-25)
            {
                const double cancellation = db (std::abs(a+bPart)/denominator);
                if (cancellation < result.worstCancellationDb)
                { result.worstCancellationDb = cancellation; result.worstCancellationFrequencyHz = f; }
            }
        }
        original[k] = a+bPart;
    }
    fft (original, true, cancel);
    std::vector<float> output (outputLength);
    for (size_t n = 0; n < output.size(); ++n)
    {
        output[n] = (float) original[n].real();
        require (std::isfinite (output[n]), "Native bass blend exceeds finite audio range.");
    }
    return output;
}
// ORIR follows the direction's mean ear shift with the same full-support
// 1025-tap Kaiser interpolation policy used by correspondence alignment.
double referenceI0(double x)
{
    double term=1,sum=1;
    for(int n=1;n<80;++n){term*=x*x/(4.0*n*n);sum+=term;if(term<sum*1e-16)break;}
    return sum;
}
std::vector<float> placeReference(const std::vector<float>& input,double delay,const Cancel& cancel)
{
    require(std::isfinite(delay)&&delay>=512,"Invalid ORIR head-centre alignment delay.");
    const int integer=(int)std::nearbyint(delay);const double fraction=delay-integer;
    const size_t length=input.size()+(size_t)integer+512;
    require(length<=maximumOutput,"Aligned ORIR full support exceeds 262144 samples.");
    std::vector<float> output(length,0);
    if(std::abs(fraction)<1e-10){std::copy(input.begin(),input.end(),output.begin()+integer);return output;}
    size_t count=1;while(count<input.size()+1024)count*=2;
    std::vector<Complex> signal(count),kernel(count);std::copy(input.begin(),input.end(),signal.begin());
    double sum=0;
    for(int k=-512;k<=512;++k)
    {
        const double x=k-fraction;
        const double value=(std::abs(x)<1e-12?1:std::sin(pi*x)/(pi*x))
            *referenceI0(12*std::sqrt(std::max(0.,1.-double(k*k)/(512.*512.))))/referenceI0(12);
        kernel[(size_t)(k+512)]=value;sum+=value;
    }
    for(auto& value:kernel)value/=sum;
    fft(signal,false,cancel);fft(kernel,false,cancel);
    for(size_t k=0;k<count;++k)signal[k]*=kernel[k];
    fft(signal,true,cancel);const size_t start=(size_t)(integer-512);
    for(size_t n=0;n<input.size()+1024;++n){if((n&8191u)==0)checkpoint(cancel);output[start+n]=(float)signal[n].real();}
    return output;
}
} // namespace

bool applyBrirSourceOmniPrefix(std::vector<StereoBrir>& source,int trim,
    juce::String& error,const std::function<bool()>& cancelled)
{
    try
    {
        require(trim>=0,"Invalid negative ORIR common prefix.");
        for(const auto& response:source)if(!response.omnidirectionalImpulse.empty())
        {
            checkpoint(cancelled);const auto& omni=response.omnidirectionalImpulse;
            require(finiteSignal(omni,maximumInput)&&size_t(trim)+64<=omni.size(),"Common BRIR prefix leaves an invalid/short ORIR.");
            if(trim>0)
            {
                const auto arrival=detectBrirDirectArrival(omni,12,cancelled);
                require(arrival&&trim<=arrival.onsetSample-32,"Common BRIR prefix consumes ORIR direct sound or its 32-sample guard.");
            }
        }
        for(auto& response:source)if(!response.omnidirectionalImpulse.empty()&&trim>0)
            response.omnidirectionalImpulse.erase(response.omnidirectionalImpulse.begin(),response.omnidirectionalImpulse.begin()+trim);
        checkpoint(cancelled);return true;
    }
    catch(const std::exception& e){error=juce::String::fromUTF8(e.what());return false;}
}

bool validBrirSourcePreparationSettings (const BrirSourcePreparationSettings& s) noexcept
{
    return std::isfinite(s.crossoverLowHz) && s.crossoverLowHz >= 20 && s.crossoverLowHz <= 1000
        && std::isfinite(s.crossoverHighHz) && s.crossoverHighHz > s.crossoverLowHz && s.crossoverHighHz <= 2000
        && s.bassTargetChannel >= 0 && s.bassTargetChannel < 1024;
}

BrirSourcePreparationResult prepareBrirSource (const std::vector<StereoBrir>& source,
    const BrirSourcePreparationSettings& settings, const std::vector<float>& targetMono, const Cancel& cancel,
    const std::function<void(const std::vector<StereoBrir>&)>& observeCorrected, bool processOmnidirectional)
{
    BrirSourcePreparationResult result;
    try
    {
        checkpoint (cancel);
        require (validBrirSourcePreparationSettings(settings), "Invalid BRIR source-preparation settings.");
        require (!source.empty() && source.size() <= 32, "BRIR source preparation requires 1..32 directions.");
        std::set<juce::String> ids;
        for (const auto& item : source)
        {
            require (!item.direction.id.isEmpty() && ids.insert(item.direction.id).second, "BRIR source directions need unique nonempty IDs.");
            if(processOmnidirectional&&!item.omnidirectionalImpulse.empty())
                require(finiteSignal(item.omnidirectionalImpulse,maximumInput),"Effective ORIR must contain finite 64..262144 samples.");
            require (std::isfinite(item.sampleRate) && std::abs(item.sampleRate-fs) < 1.0e-6, "Native BRIR preparation requires 48 kHz sources.");
            require (finiteSignal(item.ears[0],maximumInput) && finiteSignal(item.ears[1],maximumInput)
                     && item.ears[0].size()==item.ears[1].size(), "Native BRIR source ears require equal finite 64..262144 samples.");
        }
        result.responses = source;
        if (settings.bassEnabled || settings.alignDirectSound) result.channels.resize(source.size());
        int earliest = (int)maximumInput;
        for (size_t j = 0; j < source.size(); ++j)
        {
            checkpoint(cancel);
            if (!result.channels.empty()) result.channels[j].directionId = source[j].direction.id;
            if (settings.alignDirectSound) continue;
            for (size_t ear = 0; ear < 2; ++ear)
            {
                const auto& samples = source[j].ears[ear];
                const auto arrival = detectBrirDirectArrival(samples,12.0,cancel);
                if (settings.bassEnabled)
                {
                    require((bool)arrival, "Bass placement requires a credible original BRIR direct arrival with a quiet prefix.");
                    result.channels[j].originalEarPeaks[ear] = arrival.peakSample;
                }
                if (arrival) earliest = std::min(earliest,arrival.peakSample);
                else
                {
                    // Short recordings may lack a noise baseline. Count only exact silence then.
                    const auto first = std::find_if(samples.begin(),samples.end(),[](float s){return s!=0;});
                    if (first!=samples.end()) earliest = std::min(earliest,(int)(first-samples.begin()));
                }
            }
        }
        if (earliest < (int)maximumInput) result.commonLeadSamples = earliest;
        if (!settings.bassEnabled && !settings.alignDirectSound)
        {
            if (observeCorrected) observeCorrected(result.responses);
            checkpoint(cancel);
            result.report = "BRIR source preparation OFF: exact retained samples.\n";
            return result;
        }
        const auto f = frequencies();
        if (settings.alignDirectSound)
        {
            auto aligned = alignBrirCorrespondence(result.responses,cancel);
            if (!aligned) throw std::runtime_error(("BRIR feature alignment: " + aligned.prepared.error).toStdString());
            result.alignmentTiming = std::move(aligned.prepared.timing);
            result.alignmentHeadCentreSample = aligned.prepared.commonHeadCentreSample;
            result.commonLeadSamples = (int)std::lround(result.alignmentHeadCentreSample);
            result.responses = std::move(aligned.prepared.responses);
            for(size_t j=0;j<result.responses.size();++j)
                if(processOmnidirectional&&!source[j].omnidirectionalImpulse.empty())
                    result.responses[j].omnidirectionalImpulse=placeReference(source[j].omnidirectionalImpulse,
                        result.alignmentTiming[j].appliedShiftSamples,cancel);
            if(processOmnidirectional)result.report << "ORIR follows each direction's mean ear shift; full interpolation support and scale retained.\n";
            result.report << "Direct alignment ON: feature correspondence -> bass.\n" << aligned.report;
            for (size_t j=0;j<result.responses.size();++j)
            {
                result.channels[j].alignedCorrespondingPeaks=aligned.renderedPeaks[j];
                if(settings.bassEnabled)for(size_t ear=0;ear<2;++ear)
                    result.channels[j].originalEarPeaks[ear]=(int)std::llround(aligned.renderedPeaks[j][ear]);
            }
        }
        if (observeCorrected) observeCorrected(result.responses);
        checkpoint(cancel);
        if(settings.bassEnabled)
        {
            require(finiteSignal(targetMono,maximumInput), "Bass replacement requires a finite mono target of 64..262144 samples at 48 kHz.");
            const int targetPeak=maximumIndex(targetMono);
            // The bridge uses only 700..2000 Hz. Keep more than the full
            // +/-4-sigma smoothing support on each side, avoiding unnecessary
            // long low-frequency windows without changing any bridge value.
            std::vector<double> bridgeF;
            for(const auto frequency:f)if(frequency>=400&&frequency<=3500)bridgeF.push_back(frequency);
            const auto targetDb=gaussianFdw(targetMono,targetPeak,bridgeF,cancel);
            std::vector<std::vector<double>> earDb;
            // BRIR directions can share an ORIR while having different ears.
            // Bass statistics use the prepared BRIR pairs, not ORIR identities. The
            // bass population must not change when attaching an ORIR or merely
            // enabling unity EQ, and its median must be independent of ordering.
            for(size_t j=0;j<source.size();++j)if(!source[j].direction.lowFrequencyEffects)
                for(size_t ear=0;ear<2;++ear)
                    earDb.push_back(gaussianFdw(result.responses[j].ears[ear],result.channels[j].originalEarPeaks[ear],bridgeF,cancel));
            require(!earDb.empty(), "Bass bridge requires at least one selected non-LFE BRIR direction.");
            std::vector<double> medianCurve(bridgeF.size());
            for(size_t k=0;k<bridgeF.size();++k)
            {std::vector<double> values;for(const auto& v:earDb)values.push_back(v[k]);medianCurve[k]=median(std::move(values));}
            result.bassBridgeGainDb=bandMean(medianCurve,bridgeF,700,2000)-bandMean(targetDb,bridgeF,700,2000);
            require(std::isfinite(result.bassBridgeGainDb) && std::abs(result.bassBridgeGainDb)<=120, "Bass target bridge requires more than +/-120 dB of digital gain.");
            const double gain=linear(result.bassBridgeGainDb);
            int lead=0;for(const auto& c:result.channels)for(const auto peak:c.originalEarPeaks)lead=std::max(lead,targetPeak-peak);
            size_t support=0;
            for(size_t j=0;j<source.size();++j)for(size_t ear=0;ear<2;++ear)
            {
                support=std::max(support,result.responses[j].ears[ear].size()+(size_t)lead);
                support=std::max(support,targetMono.size()+(size_t)(lead+result.channels[j].originalEarPeaks[ear]-targetPeak));
            }
            const size_t outputLength=support+kernelSize-1;
            require(outputLength<=maximumOutput, "Native bass blend full support exceeds 262144 samples; choose a shorter explicit source/target recording.");
            result.bassKernel=bassKernel(settings,cancel);result.delaySamples=lead+kernelDelay;
            size_t fftSize=1;while(fftSize<outputLength)fftSize<<=1;
            std::vector<Complex> kernel(fftSize);std::copy(result.bassKernel.begin(),result.bassKernel.end(),kernel.begin());fft(kernel,false,cancel);
            for(size_t k=0;k<=fftSize/2;++k)
            {
                const auto zeroPhase=kernel[k]*std::polar(1.0,2*pi*(double)k*kernelDelay/(double)fftSize);
                result.crossoverMaximumWeightError=std::max(result.crossoverMaximumWeightError,std::abs(zeroPhase.real()-bassWeight(fs*(double)k/fftSize,settings)));
            }
            for(size_t j=0;j<source.size();++j)if(processOmnidirectional&&!result.responses[j].omnidirectionalImpulse.empty())
            {
                auto& omni=result.responses[j].omnidirectionalImpulse;
                const auto arrival=detectBrirDirectArrival(omni,12,cancel);
                require(bool(arrival),"Bass ORIR placement requires a credible direct arrival.");
                const int targetDelay=lead+arrival.peakSample-targetPeak;
                require(targetDelay>=0,"Bass ORIR target prefix precedes the shared causal reference; shorten the explicit target prefix.");
                const size_t omniLength=std::max(omni.size()+(size_t)lead,targetMono.size()+(size_t)targetDelay)+kernelSize-1;
                require(omniLength<=maximumOutput,"Bass ORIR full support exceeds 262144 samples.");
                size_t omniFft=1;while(omniFft<omniLength)omniFft*=2;
                std::vector<Complex> omniKernel(omniFft);
                std::copy(result.bassKernel.begin(),result.bassKernel.end(),omniKernel.begin());fft(omniKernel,false,cancel);
                omni=blend(omni,targetMono,lead,targetDelay,gain,omniKernel,omniLength,settings,result,cancel);
            }
            for(size_t j=0;j<source.size();++j)for(size_t ear=0;ear<2;++ear)
                result.responses[j].ears[ear]=blend(result.responses[j].ears[ear],targetMono,lead,
                    lead+result.channels[j].originalEarPeaks[ear]-targetPeak,gain,kernel,outputLength,settings,result,cancel);
            if(processOmnidirectional)result.report << "ORIR uses the same bass bridge gain and FIR delay at its own direct arrival; no normalization.\n";
            result.report << "Native measured-phase bass blend: delayed B + LP*(aligned target - B), " << juce::String(settings.crossoverLowHz,1)
                          << "-" << juce::String(settings.crossoverHighHz,1) << " Hz log-cosine target; 2049-tap Blackman FIR approximation (not archive zero-phase FFT identity).\n"
                          << "Native bass reference: both ears of all " << (int)(earDb.size()/2) << " selected non-LFE BRIR directions; no omni deduplication or automatic wide exclusion (archive used a fixed 19-direction reference).\n"
                          << "Native bridge estimator: Gaussian FDW 6 cycles + 1/3-octave dB smoothing; per-frequency median over all selected BRIR ears, then mean 700-2000 Hz. This differs from the archive's full-FFT/log-frequency per-ear level estimator; measured-phase blend and gain must be auditioned.\n"
                          << "One target bridge gain for selected set: " << juce::String(result.bassBridgeGainDb,3) << " dB; common delay " << result.delaySamples
                          << " samples (prefix lead " << lead << " + FIR 1024); full output support " << (int)outputLength << " samples. "
                          << (settings.alignDirectSound ? "Aligned detected ear peaks used for target placement.\n" : "Original ear peak offsets retained in target placement.\n")
                          << "Actual crossover maximum absolute weight error " << juce::String(result.crossoverMaximumWeightError,6)
                          << "; worst transition complex cancellation " << juce::String(result.worstCancellationDb,3) << " dB at "
                          << juce::String(result.worstCancellationFrequencyHz,2) << " Hz, relative to sum of component magnitudes.\n";
        }
        double peak=0.0,l1=0.0;size_t retainedSamples=0;
        for(const auto& item:result.responses)for(const auto& ear:item.ears)
        {retainedSamples=std::max(retainedSamples,ear.size());double sum=0.0;for(const auto v:ear){require(std::isfinite(v),"Prepared BRIR contains a nonfinite output.");peak=std::max(peak,std::abs((double)v));sum+=std::abs((double)v);}l1=std::max(l1,sum);}
        result.report << "Final maximum retained support " << (int)retainedSamples << " samples (" << juce::String((double)retainedSamples/fs,4)
                      << " s); response peak " << juce::String(peak,9) << ", maximum single-path L1 " << juce::String(l1,6)
                      << ". No output normalisation. Digital matching is not SPL calibration; FDW is not a physical anechoic measurement.\n";
        checkpoint(cancel);
    }
    catch(const std::exception& e){result.responses.clear();result.error=juce::String::fromUTF8(e.what());}
    return result;
}
} // namespace xtc::spatial
