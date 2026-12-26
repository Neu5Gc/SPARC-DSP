#include "FilterLatency.h"
#include "FftPlanCache.h"

#include <algorithm>
#include <cmath>
#include <complex>
#include <limits>
#include <set>
#include <stdexcept>

namespace xtc::spatial
{
namespace
{
constexpr double sampleRate = 48000.0;
constexpr size_t maximumSamples = 262144;
constexpr int minimumRemaining = 64, onsetGuard = 32;
using Cancel = std::function<bool()>;

void require (bool condition, const char* message)
{ if (! condition) throw std::runtime_error (message); }
void checkpoint (const Cancel& cancel)
{ if (cancel && cancel()) throw std::runtime_error ("Filter latency preparation cancelled."); }
int samples (double ms) { return (int) std::llround (ms * sampleRate / 1000.0); }
double milliseconds (int count) { return count * 1000.0 / sampleRate; }
void validateSignal (const std::vector<float>& signal, const Cancel& cancel)
{
    require (signal.size() >= minimumRemaining && signal.size() <= maximumSamples,
             "Filter latency inputs require 64..262144 samples.");
    for (size_t n = 0; n < signal.size(); ++n)
    {
        if ((n & 4095u) == 0) checkpoint (cancel);
        require (std::isfinite (signal[n]), "Filter latency input contains a nonfinite sample.");
    }
}
int globalPeak (const std::vector<float>& signal)
{
    const auto peak = std::max_element (signal.begin(), signal.end(), [] (float a, float b) { return std::abs(a) < std::abs(b); });
    return peak == signal.end() || *peak == 0.0f ? -1 : (int) std::distance (signal.begin(), peak);
}
struct Energy { double total = 0.0, removed = 0.0; };
Energy energy (const std::vector<float>& signal, int trim, const Cancel& cancel)
{
    Energy result;
    for (size_t n = 0; n < signal.size(); ++n)
    {
        if ((n & 4095u) == 0) checkpoint(cancel);
        const double power = (double) signal[n] * signal[n];
        result.total += power; if (n < (size_t) trim) result.removed += power;
    }
    return result;
}
double removedDb (Energy e)
{ return e.total > 0.0 ? 10.0 * std::log10 (std::max (1.0e-30, e.removed / e.total)) : -300.0; }
void trimPrefix (std::vector<float>& signal, int count)
{ if (count > 0) signal.erase (signal.begin(), signal.begin() + count); }
juce::String position (int sample)
{ return juce::String(sample) + " samples / " + juce::String(milliseconds(sample),3) + " ms"; }

struct PrefixAssessment { int trim=0; double energyDb=-300, relativeError=0, magnitudeDb=0; };
PrefixAssessment assessTargetPrefix(const std::vector<float>& signal,int limit,const Cancel& cancel)
{
    PrefixAssessment result;
    const auto total=energy(signal,0,cancel).total;
    if(total<=0||limit<=0)return result;
    double removed=0;
    for(int n=0;n<limit;++n)
    {
        if((n&4095)==0)checkpoint(cancel);
        const double next=removed+(double)signal[(size_t)n]*signal[(size_t)n];
        if(next>total*1e-6)break;
        removed=next;result.trim=n+1;
    }
    if(result.trim==0)return result;
    int order=6;while((size_t(1)<<order)<signal.size())++order;
    const size_t size=size_t(1)<<order;
    const FftPlanCache::Lease fftPlan(order);const auto& fft=fftPlan.fft();
    std::vector<std::complex<float>> time(size),original(size),prefix(size);
    for(size_t n=0;n<signal.size();++n)time[n]=signal[n];
    fft.perform(time.data(),original.data(),false);checkpoint(cancel);
    const int first=(int)std::ceil(20.0*size/sampleRate),last=(int)std::floor(20000.0*size/sampleRate);
    double bandMaximum=0;
    for(int k=first;k<=last;++k)bandMaximum=std::max(bandMaximum,(double)std::abs(original[(size_t)k]));
    if(bandMaximum<=0)return {};
    const double floor=bandMaximum*.001;
    // Compare at the ORIGINAL origin: a pure delay change is not filter damage.
    // Back off rather than assume the spectral error is monotonic in cut length.
    for(int attempt=0;attempt<20&&result.trim>0;++attempt)
    {
        checkpoint(cancel);std::fill(time.begin(),time.end(),std::complex<float>{});
        for(int n=0;n<result.trim;++n)time[(size_t)n]=signal[(size_t)n];
        fft.perform(time.data(),prefix.data(),false);checkpoint(cancel);
        result.relativeError=0;result.magnitudeDb=0;
        for(int k=first;k<=last;++k)
        {
            if((k&4095)==0)checkpoint(cancel);
            const auto before=original[(size_t)k],after=before-prefix[(size_t)k];
            const double reference=std::max(floor,(double)std::abs(before));
            result.relativeError=std::max(result.relativeError,(double)std::abs(prefix[(size_t)k])/reference);
            result.magnitudeDb=std::max(result.magnitudeDb,std::abs(20*std::log10(std::max(floor,(double)std::abs(after))/reference)));
        }
        if(result.relativeError<=.01)
        {result.energyDb=removedDb(energy(signal,result.trim,cancel));return result;}
        result.trim/=2;
    }
    return {}; // Zero removal always preserves the response.
}
} // namespace

bool validFilterLatencySettings (const FilterLatencySettings& s) noexcept
{
    const auto inRange=[](double value,double maximum){return std::isfinite(value)&&value>=0.0&&value<=maximum;};
    return s.mode>=0&&s.mode<=3&&s.targetPrefixPolicy>=0&&s.targetPrefixPolicy<=1&&inRange(s.brirPrePeakMs,1000)&&inRange(s.targetPrePeakMs,1000)
        &&inRange(s.manualBrirTrimMs,10000)&&inRange(s.manualTargetTrimMs,10000);
}

FilterLatencyResult prepareFilterLatency (const std::vector<StereoBrir>& source,
    const std::vector<float>& target, const FilterLatencySettings& settings, const Cancel& cancel)
{
    FilterLatencyResult result;
    try
    {
        checkpoint(cancel);
        require(validFilterLatencySettings(settings),"Invalid filter latency settings.");
        require(!source.empty()&&source.size()<=32,"Filter latency preparation requires 1..32 BRIR directions.");
        std::set<juce::String> ids;
        size_t shortest=maximumSamples;
        for(const auto& item:source)
        {
            require(!item.direction.id.isEmpty()&&ids.insert(item.direction.id).second,"Filter latency BRIR directions require unique IDs.");
            require(std::isfinite(item.sampleRate)&&std::abs(item.sampleRate-sampleRate)<1.0e-6,"Filter latency preparation requires 48 kHz BRIR inputs.");
            require(item.ears[0].size()==item.ears[1].size(),"Filter latency preparation requires equal left/right support per direction.");
            for(const auto& ear:item.ears){validateSignal(ear,cancel);shortest=std::min(shortest,ear.size());}
        }
        if(!target.empty())validateSignal(target,cancel);
        result.responses=source;result.target=target;
        const char* modes[]{"Preserve","Suggest only","Automatic","Manual"};
        result.report << "Filter recording-prefix latency: " << modes[settings.mode] << ". 48 kHz; retained samples are exact, without a fade or level change.\n";
        bool allBrirTrusted=true;
        int earliestOnset=std::numeric_limits<int>::max(),earliestPeak=std::numeric_limits<int>::max();
        for(const auto& item:source)for(size_t ear=0;ear<2;++ear)
        {
            checkpoint(cancel);
            const auto found=detectBrirDirectArrival(item.ears[ear],12.0,cancel);
            checkpoint(cancel);
            if(!found)
            {
                allBrirTrusted=false;
                result.report << item.direction.id << (ear==0?" L":" R") << ": untrusted direct arrival; " << found.error << "\n";
            }
            else
            {
                earliestOnset=std::min(earliestOnset,found.onsetSample);earliestPeak=std::min(earliestPeak,found.peakSample);
                result.report << item.direction.id << (ear==0?" L":" R") << ": original direct peak " << position(found.peakSample)
                              << ", onset " << found.onsetSample << ", SNR " << juce::String(found.snrDb,1) << " dB.\n";
            }
        }
        // A partial population's minimum is not evidence for the whole set.
        if(allBrirTrusted)result.earliestBrirPeakSample=earliestPeak;
        const int supportLimit=(int)shortest-minimumRemaining;
        const int trustedBrirLimit=allBrirTrusted?std::max(0,std::min(earliestOnset-onsetGuard,supportLimit)):0;
        if(allBrirTrusted)
            result.suggestedBrirTrimSamples=std::max(0,std::min(earliestPeak-samples(settings.brirPrePeakMs),trustedBrirLimit));
        else
            result.report << "BRIR automatic trim skipped: every ear/direction must have trusted direct-arrival evidence. No onset or common trim was invented.\n";

        BrirDirectArrival targetDirect;
        if(!target.empty())
        {
            result.targetPeakSample=globalPeak(target);
            if(result.targetPeakSample>=0)
            {
                result.suggestedTargetTrimSamples=std::max(0,std::min(result.targetPeakSample-samples(settings.targetPrePeakMs),
                                                                    (int)target.size()-minimumRemaining));
                targetDirect=detectBrirDirectArrival(target,12.0,cancel);checkpoint(cancel);
                result.targetPrePeakEnergyDb=removedDb(energy(target,result.targetPeakSample,cancel));
                result.report << "Bass replacement response: global absolute peak " << position(result.targetPeakSample)
                              << ". Pre-peak energy / total " << juce::String(result.targetPrePeakEnergyDb,3) << " dB. This includes any recorded early response; it is not proof of FIR pre-ringing alone.\n";
                if(settings.targetPrefixPolicy==1)
                {
                    int limit=std::min(result.targetPeakSample-onsetGuard,(int)target.size()-minimumRemaining);
                    if(targetDirect)limit=std::min(limit,targetDirect.onsetSample-onsetGuard);
                    const auto assessed=assessTargetPrefix(target,std::max(0,limit),cancel);
                    result.suggestedTargetTrimSamples=assessed.trim;
                    result.targetSuggestionRemovedEnergyDb=assessed.energyDb;
                    result.targetSuggestionRelativeError=assessed.relativeError;
                    result.targetSuggestionMagnitudeChangeDb=assessed.magnitudeDb;
                    result.report << "Response-checked bass prefix suggestion: " << position(assessed.trim)
                        << "; remaining pre-peak " << juce::String(milliseconds(result.targetPeakSample-assessed.trim),3) << " ms.\n"
                        << "Candidate removed energy " << juce::String(assessed.energyDb,3) << " dB of total; maximum complex response error "
                        << juce::String(assessed.relativeError*100,4) << "%, magnitude change " << juce::String(assessed.magnitudeDb,4)
                        << " dB over 20..20000Hz (same original time origin). Limits: -60dB removed energy, 1% response error, -60dB spectral floor and 32-sample peak/onset guard. Numerical limits are not an audibility guarantee. Significant pre-ringing is retained; no fixed20ms is imposed.\n";
                }
                else result.report << "Legacy fixed bass pre-peak retention: " << juce::String(settings.targetPrePeakMs,3) << " ms. This peak is not a direct-arrival claim.\n";
                if(settings.targetPrefixPolicy==0&&result.targetPeakSample<samples(settings.targetPrePeakMs))
                    result.report << "Target already has less than the requested pre-peak interval; its existing origin is retained without inserting silence.\n";
                if(targetDirect)
                    result.report << "Target independent direct-arrival evidence: onset " << targetDirect.onsetSample << ", peak " << targetDirect.peakSample << " samples.\n";
                else result.report << "Target direct-arrival detection untrusted: " << targetDirect.error << " Global-peak target placement remains explicit.\n";
            }
            else result.report << "Target is silent; no peak suggestion or automatic target trim.\n";
        }
        else result.report << "No target supplied; target trim is inactive.\n";
        if(settings.mode==2)
        {
            result.appliedBrirTrimSamples=result.suggestedBrirTrimSamples;
            result.appliedTargetTrimSamples=result.suggestedTargetTrimSamples;
        }
        else if(settings.mode==3)
        {
            result.appliedBrirTrimSamples=samples(settings.manualBrirTrimMs);
            result.appliedTargetTrimSamples=samples(settings.manualTargetTrimMs);
            if(result.appliedBrirTrimSamples>0)
            {
                require(allBrirTrusted,"Positive manual BRIR trimming requires trusted direct-arrival evidence for every ear/direction.");
                require(result.appliedBrirTrimSamples<=trustedBrirLimit,
                        "Manual BRIR trim would lose a validated direct response/32-sample pre-onset guard or leave fewer than 64 samples.");
            }
            if(result.appliedTargetTrimSamples>0)
            {
                require(!target.empty()&&result.targetPeakSample>=0,"Positive manual target trimming requires a non-silent target.");
                int targetLimit=std::min(result.targetPeakSample,(int)target.size()-minimumRemaining);
                if(targetDirect)targetLimit=std::min(targetLimit,targetDirect.onsetSample-onsetGuard);
                require(result.appliedTargetTrimSamples<=std::max(0,targetLimit),
                        "Manual target trim would lose its peak/validated direct response or leave fewer than 64 samples.");
            }
        }
        result.report << "Suggested BRIR common prefix removal: " << position(result.suggestedBrirTrimSamples)
                      << "; target: " << position(result.suggestedTargetTrimSamples) << ".\n"
                      << "Applied BRIR common prefix removal: " << position(result.appliedBrirTrimSamples)
                      << "; target: " << position(result.appliedTargetTrimSamples) << ".\n";
        Energy summed;double worstRemovedDb=-300;
        for(size_t j=0;j<source.size();++j)for(size_t ear=0;ear<2;++ear)
        {
            const auto measured=energy(source[j].ears[ear],result.appliedBrirTrimSamples,cancel);
            summed.total+=measured.total;summed.removed+=measured.removed;worstRemovedDb=std::max(worstRemovedDb,removedDb(measured));
            trimPrefix(result.responses[j].ears[ear],result.appliedBrirTrimSamples);
        }
        result.report << "Removed BRIR prefix energy / original total: " << juce::String(removedDb(summed),3)
                      << " dB (worst individual ear " << juce::String(worstRemovedDb,3) << " dB; zero removal shown as <= -300 dB).\n";
        if(result.earliestBrirPeakSample>=0)
            result.report << "Remaining earliest BRIR direct peak: " << position(result.earliestBrirPeakSample-result.appliedBrirTrimSamples) << ". All inter-ear and inter-direction sample offsets are unchanged.\n";
        else result.report << "Remaining BRIR direct time origin unknown; recordings retained with zero common trim.\n";
        if(!target.empty())
        {
            const auto measured=energy(target,result.appliedTargetTrimSamples,cancel);
            trimPrefix(result.target,result.appliedTargetTrimSamples);
            result.report << "Removed target prefix energy / original total: " << juce::String(removedDb(measured),3) << " dB.\n";
            if(result.targetPeakSample>=0)
                result.report << "Remaining target global peak: " << position(result.targetPeakSample-result.appliedTargetTrimSamples) << ".\n";
            if(targetDirect&&result.appliedTargetTrimSamples>targetDirect.onsetSample-onsetGuard)
                result.report << "Target peak-based automatic trim crosses the independently detected direct onset/guard; early response may be removed. Inspect the reported removed energy. The requested pre-peak interval is retained.\n";
        }
        result.report << "This is recording-prefix/reference time, not device latency, inverse modelling delay, convolution block latency, generation time or filter-install warmup. Omni responses and source files are unchanged.\n";
        checkpoint(cancel);
    }
    catch(const std::exception& e)
    {result.responses.clear();result.target.clear();result.error=juce::String::fromUTF8(e.what());}
    return result;
}
} // namespace xtc::spatial
