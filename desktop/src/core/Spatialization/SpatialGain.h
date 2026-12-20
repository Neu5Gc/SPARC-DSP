#pragma once
#include "MimoConvolver.h"
#include "SpatialPostEq.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <functional>
#include <vector>

namespace xtc::spatial
{
// Recorded BRIR amplitude is arbitrary. Allow normalization of quiet recordings
// independently of the user's +/-24 dB trim, while bounding pathological data.
inline constexpr double minimumSpatialAutoGainDb = -60.0;
inline constexpr double maximumSpatialAutoGainDb = 96.0;
struct SpatialGainEstimate
{
    double gainDb=0,peakLinear=0;
    double referencePower=0,processedPower=0;
    bool hasLoudnessReference=false;
    bool limited=false;
    juce::String error;
    explicit operator bool() const noexcept {return error.isEmpty();}
};

// Offline sampled-response estimate, not a sample-peak guarantee or playback
// AGC. The inputs here are the Upmix matrix inputs (VST output lanes when used);
// plugin dynamics are deliberately outside this fixed-filter calculation.
inline SpatialGainEstimate estimateSpatialGain(
    const std::vector<MimoConvolver::Path>& upmix,
    const std::vector<MimoConvolver::Path>& binaural,
    int matrixInputs,int virtualChannels,
    const std::array<std::vector<PostEqBiquad>,2>& earEq,
    const std::function<bool()>& cancelled={},
    const std::vector<MimoConvolver::Path>& earTransfer={},
    bool matchBypassLoudness=false)
{
    using Complex=std::complex<double>;
    using Path=MimoConvolver::Path;
    const auto fail=[](const char* message){SpatialGainEstimate r;r.error=message;return r;};
    const auto stop=[&]{return cancelled&&cancelled();};
    if(stop())return fail("Spatial gain estimation cancelled.");
    if(matrixInputs<1||matrixInputs>32||virtualChannels<1||virtualChannels>32
        ||upmix.size()>(size_t)(matrixInputs*virtualChannels)||binaural.size()>(size_t)(virtualChannels*2))
        return fail("Spatial gain matrix dimensions or path count are invalid.");
    std::array<std::array<const Path*,32>,32> upstream{};
    std::array<std::array<const Path*,2>,32> ears{};
    std::array<std::array<const Path*,2>,2> transferPaths{};
    size_t longestUpmix=1,longestBrir=1;
    size_t longestTransfer=1;
    bool upstreamNonzero=false,brirNonzero=false;
    const auto inspect=[&](const Path& p,int inputs,int outputs,size_t& longest,bool& nonzero,int tapLimit)
    {
        if(p.input<0||p.input>=inputs||p.output<0||p.output>=outputs
            ||p.taps.size()>(size_t)tapLimit)return false;
        longest=std::max(longest,p.taps.size());
        for(size_t n=0;n<p.taps.size();++n)
        {
            if((n&4095u)==0&&stop())return false;
            if(!std::isfinite(p.taps[n]))return false;
            nonzero|=p.taps[n]!=0;
        }
        return true;
    };
    for(const auto& p:upmix)
    {
        if(!inspect(p,matrixInputs,virtualChannels,longestUpmix,upstreamNonzero,MimoConvolver::maxTapsPerPath))
            return fail("Invalid Upmix FIR or cancelled spatial gain estimation.");
        auto& cell=upstream[(size_t)p.output][(size_t)p.input];
        if(cell)return fail("Duplicate Upmix matrix cell in spatial gain estimate.");
        cell=&p;
    }
    for(const auto& p:binaural)
    {
        if(!inspect(p,virtualChannels,2,longestBrir,brirNonzero,MimoConvolver::maxTapsPerPath))
            return fail("Invalid binaural FIR or cancelled spatial gain estimation.");
        auto& cell=ears[(size_t)p.input][(size_t)p.output];
        if(cell)return fail("Duplicate binaural matrix cell in spatial gain estimate.");
        cell=&p;
    }
    for(const auto& bank:earEq)
    {
        if(bank.size()>64)return fail("Spatial gain EQ exceeds 64 stages per ear.");
        for(const auto& q:bank)
        {
            for(const auto value:{q.b0,q.b1,q.b2,q.a1,q.a2})
                if(!std::isfinite(value)||std::abs(value)>1e12)return fail("Invalid spatial gain EQ coefficient.");
            const auto root=std::sqrt(Complex(q.a1*q.a1-4*q.a2,0));
            if(std::abs((-q.a1+root)*.5)>=1-1e-12||std::abs((-q.a1-root)*.5)>=1-1e-12)
                return fail("Unstable spatial gain EQ stage.");
        }
    }
    if(earTransfer.size()>4)return fail("Spatial gain ear transfer must be a 2x2 matrix.");
    bool transferNonzero=earTransfer.empty();
    for(const auto& p:earTransfer)
    {
        if(!inspect(p,2,2,longestTransfer,transferNonzero,MimoConvolver::maxTapsPerPath))return fail("Invalid spatial gain ear transfer.");
        auto& cell=transferPaths[(size_t)p.output][(size_t)p.input];
        if(cell)return fail("Duplicate ear transfer cell in spatial gain estimate.");
        cell=&p;
    }
    if(stop())return fail("Spatial gain estimation cancelled.");
    if(!upstreamNonzero||!brirNonzero||!transferNonzero)return {};

    // At least twice the complete cascaded FIR support; a minimum grid also
    // samples frequency-dependent EQ when both FIR matrices contain deltas.
    size_t fftSize=16384;
    const auto paddedSupport=2*(longestUpmix+longestBrir+longestTransfer-2);
    while(fftSize<paddedSupport)fftSize*=2;
    const size_t bins=fftSize/2+1;
    // Stream upstream paths. The optional room matrix adds four spectra, not
    // a separately composed long FIR for every multichannel input. All of this
    // allocation belongs to the worker and is absent from the audio callback.
    std::vector<Complex> work(fftSize);
    std::array<std::vector<Complex>,2> sourceSpectrum;
    std::array<std::array<std::vector<Complex>,2>,2> effective;
    std::array<std::vector<double>,2> power;
    std::vector<double> referencePower(bins,0.0);
    for(auto& values:sourceSpectrum)values.resize(bins);
    for(auto& source:effective)for(auto& ear:source)ear.resize(bins);
    for(auto& values:power)values.assign(bins,0);
    const auto transform=[&](const Path& p)
    {
        if(stop())return false;
        std::fill(work.begin(),work.end(),Complex{});
        for(size_t n=0;n<p.taps.size();++n)work[n]=p.taps[n];
        for(size_t i=1,j=0;i<fftSize;++i)
        {
            if((i&4095u)==0&&stop())return false;
            size_t bit=fftSize>>1;
            for(;j&bit;bit>>=1)j^=bit;
            j^=bit;if(i<j)std::swap(work[i],work[j]);
        }
        for(size_t length=2;length<=fftSize;length*=2)
        {
            if(stop())return false;
            const auto step=std::polar(1.0,-juce::MathConstants<double>::twoPi/(double)length);
            for(size_t first=0;first<fftSize;first+=length)
            {
                if((first&4095u)==0&&stop())return false;
                Complex phase(1,0);
                for(size_t n=0;n<length/2;++n)
                {
                    const auto a=work[first+n],b=work[first+n+length/2]*phase;
                    work[first+n]=a+b;work[first+n+length/2]=a-b;phase*=step;
                }
            }
        }
        return !stop();
    };
    std::array<std::array<std::vector<Complex>,2>,2> transferSpectrum;
    if(!earTransfer.empty())for(int output=0;output<2;++output)for(int input=0;input<2;++input)
    {
        auto& values=transferSpectrum[(size_t)output][(size_t)input];values.assign(bins,{});
        const auto* p=transferPaths[(size_t)output][(size_t)input];if(!p||p->taps.empty())continue;
        if(p->taps.size()==1)std::fill(values.begin(),values.end(),Complex(p->taps[0],0));
        else
        {
            if(!transform(*p))return fail("Spatial gain estimation cancelled.");
            std::copy_n(work.begin(),bins,values.begin());
        }
    }
    // Stream two independent source lanes at once. Never cache all virtual
    // spectra, and do not take magnitudes before same-source routes combine.
    for(int firstInput=0;firstInput<matrixInputs;firstInput+=2)
    {
        if(stop())return fail("Spatial gain estimation cancelled.");
        for(auto& source:effective)for(auto& ear:source)std::fill(ear.begin(),ear.end(),Complex{});
        for(int virtualChannel=0;virtualChannel<virtualChannels;++virtualChannel)
        {
            std::array<bool,2> connected{};
            for(int lane=0;lane<2&&firstInput+lane<matrixInputs;++lane)
            {
                const auto* p=upstream[(size_t)virtualChannel][(size_t)(firstInput+lane)];
                if(!p||p->taps.empty())continue;
                connected[(size_t)lane]=true;
                if(p->taps.size()==1)std::fill(sourceSpectrum[(size_t)lane].begin(),sourceSpectrum[(size_t)lane].end(),Complex(p->taps[0],0));
                else
                {
                    if(!transform(*p))return fail("Spatial gain estimation cancelled.");
                    std::copy_n(work.begin(),bins,sourceSpectrum[(size_t)lane].begin());
                }
            }
            if(!connected[0]&&!connected[1])continue;
            // Spatializer bypass feeds BUS1 FL/FR directly, without ear EQ.
            // Preserve the same Upmix and independent input power assumptions.
            if(matchBypassLoudness && virtualChannel<2)
                for(int lane=0;lane<2;++lane)if(connected[(size_t)lane])
                    for(size_t k=0;k<bins;++k)
                        referencePower[k]+=std::norm(sourceSpectrum[(size_t)lane][k]);
            for(int ear=0;ear<2;++ear)
            {
                const auto* p=ears[(size_t)virtualChannel][(size_t)ear];
                if(!p||p->taps.empty())continue;
                const bool scalar=p->taps.size()==1;
                if(!scalar&&!transform(*p))return fail("Spatial gain estimation cancelled.");
                for(int lane=0;lane<2;++lane)if(connected[(size_t)lane])
                    for(size_t k=0;k<bins;++k)
                    {
                        if((k&4095u)==0&&stop())return fail("Spatial gain estimation cancelled.");
                        effective[(size_t)lane][(size_t)ear][k]+=sourceSpectrum[(size_t)lane][k]*(scalar?Complex(p->taps[0],0):work[k]);
                    }
            }
        }
        for(int lane=0;lane<2&&firstInput+lane<matrixInputs;++lane)for(int ear=0;ear<2;++ear)
            for(size_t k=0;k<bins;++k)
            {
                if((k&4095u)==0&&stop())return fail("Spatial gain estimation cancelled.");
                const auto sample=earTransfer.empty()?effective[(size_t)lane][(size_t)ear][k]
                    :transferSpectrum[(size_t)ear][0][k]*effective[(size_t)lane][0][k]
                       +transferSpectrum[(size_t)ear][1][k]*effective[(size_t)lane][1][k];
                const auto value=std::norm(sample);
                power[(size_t)ear][k]+=value;
                if(!std::isfinite(power[(size_t)ear][k]))return fail("Spatial gain transfer overflowed.");
            }
    }
    double peakPower=0,weightedReference=0,weightedProcessed=0;
    for(size_t k=0;k<bins;++k)
    {
        if((k&4095u)==0&&stop())return fail("Spatial gain estimation cancelled.");
        const auto z=std::polar(1.0,-juce::MathConstants<double>::twoPi*(double)k/(double)fftSize);
        const double hz=48000.0*(double)k/(double)fftSize;
        double weight=0;
        if(matchBypassLoudness && hz>=20 && hz<=20000)
        {
            // ITU-R BS.1770 K-weighting coefficients at 48 kHz, Tables 1/2.
            // Pink-reference spectral density 1/f is SPARC's offline policy;
            // this is not a gated programme LUFS or true-peak measurement.
            const auto shelf=(1.53512485958697-2.69169618940638*z+1.19839281085285*z*z)
                /(1.0-1.69065929318241*z+0.73248077421585*z*z);
            const auto highpass=(1.0-2.0*z+z*z)/(1.0-1.99004745483398*z+0.99007225036621*z*z);
            weight=std::norm(shelf*highpass)/hz;
            weightedReference+=referencePower[k]*weight;
        }
        for(int ear=0;ear<2;++ear)
        {
            if(power[(size_t)ear][k]==0)continue;
            Complex transfer(1,0);
            for(const auto& q:earEq[(size_t)ear])transfer*=(q.b0+q.b1*z+q.b2*z*z)/(1.0+q.a1*z+q.a2*z*z);
            const double corrected=power[(size_t)ear][k]*std::norm(transfer);
            if(!std::isfinite(corrected))return fail("Spatial gain EQ response overflowed.");
            peakPower=std::max(peakPower,corrected);
            weightedProcessed+=corrected*weight;
        }
    }
    if(stop())return fail("Spatial gain estimation cancelled.");
    SpatialGainEstimate result;
    result.peakLinear=std::sqrt(peakPower);
    if(result.peakLinear==0)return result; // Silence must not request a boost.
    result.referencePower=weightedReference;result.processedPower=weightedProcessed;
    result.hasLoudnessReference=weightedReference>1e-30&&weightedProcessed>1e-30
        &&std::isfinite(weightedReference)&&std::isfinite(weightedProcessed);
    if(matchBypassLoudness&&!result.hasLoudnessReference)return result;
    const auto requested=matchBypassLoudness
        ?10.0*std::log10(weightedReference/weightedProcessed)
        :-3.0-20.0*std::log10(result.peakLinear);
    result.gainDb=std::clamp(requested,minimumSpatialAutoGainDb,maximumSpatialAutoGainDb);
    result.limited=requested!=result.gainDb;
    return result;
}
}
