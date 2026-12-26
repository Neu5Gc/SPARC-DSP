#pragma once
#include "SpatialGraph.h"
#include "Audio/Engine/RmsCoefficients.h"
#include "Routing/CorrectionEq.h"
#include "Routing/TrOutputProcessing.h"
#include "Xtc/Design/FilterDesignTypes.h"
#include "Routing/LowbandMimoCorrection.h"
#include <atomic>

namespace xtc::spatial
{
// Actual loaded runtime coefficients, shared without copying on the control path.
struct FixedRmsResult
{
    double gainDb=0,referencePower=0,processedPower=0;
    double inputCeilingDb=0,recommendedInputDb=-6,maximumTransferDb=0;
    int limitingStage=0;
    juce::String error;
    bool limited=false,silentReference=false;
};

// Worker only. Equal-power, independent input channels on a 16384-point,
// 48-kHz Fourier grid, 20 Hz..20 kHz. Full FIR support is folded onto this
// periodic reference, never truncated. This is electrical reference RMS, not
// programme loudness or an acoustic listening-position level calibration.
inline FixedRmsResult calculateFixedRms(const SpatialGraphDesign& graph,
    const OutputMatrixFilters& matrices,const RmsFirBank* xtc,
    const std::vector<OutputChannelConfig>& outputs,
    const std::vector<std::shared_ptr<const RmsOutputFir>>& outputFirs,
    const std::atomic<bool>& cancelled,const MimoRmsReference* matrix=nullptr,
    const std::vector<std::shared_ptr<const RmsOutputFir>>& calibrationFirs={})
{
    using C=std::complex<float>;
    constexpr int size=16384,bins=size/2+1;
    struct Spectrum {int in=0,out=0;std::vector<C> h;};
    FixedRmsResult result;
    juce::dsp::FFT fft(14);
    std::vector<C> time(size),frequency(size);
    size_t bytes=0;
    const auto spectrum=[&](const std::vector<float>& taps)
    {
        if((bytes+=(size_t)bins*sizeof(C))>192u*1024u*1024u)throw juce::String("RMS reference exceeds its 192 MiB preparation budget.");
        std::fill(time.begin(),time.end(),C{});
        for(size_t n=0;n<taps.size();++n)
        {if((n&4095u)==0&&cancelled.load())throw juce::String("RMS preparation superseded.");if(!std::isfinite(taps[n]))throw juce::String("Invalid RMS coefficient.");time[n%size]+=taps[n];}
        fft.perform(time.data(),frequency.data(),false);
        return std::vector<C>(frequency.begin(),frequency.begin()+bins);
    };
    const auto bank=[&](const auto& paths)
    {std::vector<Spectrum> b;for(const auto& p:paths)b.push_back({p.input,p.output,spectrum(p.taps)});return b;};
    try
    {
        const auto u=bank(graph.upmix),b=bank(graph.binaural),o=bank(graph.outputs),c=bank(matrices.c),d=bank(matrices.d);
        std::vector<std::vector<C>> matrixFir;
        const auto replaced=[&](size_t out){return matrix&&matrix->artifact&&std::find(matrix->outputs.begin(),matrix->outputs.end(),(int)out)!=matrix->outputs.end();};
        if(matrix&&matrix->artifact)
        {
            const auto& m=*matrix->artifact;
            if(matrix->inputs.size()!=m.inputIds.size()||matrix->outputs.size()!=m.outputIds.size())throw juce::String("Invalid matrix RMS binding.");
            if(m.backend==xtc::LowbandMimoArtifact::Backend::fir)
                for(size_t row=0;row<m.outputIds.size();++row)for(size_t col=0;col<m.inputIds.size();++col)
                {
                    const auto first=m.fir.begin()+(row*m.inputIds.size()+col)*(size_t)m.firLength;
                    matrixFir.push_back(spectrum(std::vector<float>(first,first+m.firLength)));
                }
        }
        std::array<std::vector<C>,4> x;
        if(xtc)for(int p=0;p<4;++p)x[(size_t)p]=spectrum(xtc->taps[(size_t)p]);
        std::vector<std::vector<C>> outFir(outputs.size());
        std::vector<std::vector<C>> calibrationFir(outputs.size());
        std::vector<std::vector<juce::dsp::IIR::Coefficients<float>::Ptr>> calibrationEq(outputs.size());
        std::vector<std::vector<juce::dsp::IIR::Coefficients<float>::Ptr>> eq(outputs.size());
        for(size_t out=0;out<outputs.size();++out)
        {
            if(const auto* calibration=physicalResponseCalibration(outputs[out]);calibration&&calibration->enabled)
            {
                for(const auto& band:calibration->peqBands)if(band.enabled)calibrationEq[out].push_back(correctionEqCoefficients(48000,band));
                if(out<calibrationFirs.size()&&calibrationFirs[out])
                {
                    const auto& fir=*calibrationFirs[out];
                    if(fir.sampleRate!=48000&&fir.taps.size()>1)
                    {
                        const double ratio=fir.sampleRate/48000.0;
                        if(!std::isfinite(ratio)||ratio<=0)throw juce::String("Invalid calibration FIR sample rate.");
                        const int length=juce::roundToInt(std::max(1.0,fir.taps.size()/ratio));
                        juce::AudioBuffer<float> original(1,(int)fir.taps.size());original.copyFrom(0,0,fir.taps.data(),(int)fir.taps.size());
                        juce::MemoryAudioSource source(original,false);juce::ResamplingAudioSource resampler(&source,false,1);
                        resampler.setResamplingRatio(ratio);resampler.prepareToPlay(length,fir.sampleRate);
                        juce::AudioBuffer<float> converted(1,length);resampler.getNextAudioBlock({&converted,0,length});converted.applyGain((float)ratio);
                        calibrationFir[out]=spectrum(std::vector<float>(converted.getReadPointer(0),converted.getReadPointer(0)+length));
                    }
                    else calibrationFir[out]=spectrum(fir.taps);
                }
                else if(calibration->convolution.mode!=InputConvolutionMode::off)throw juce::String("A physical response FIR has not finished installing.");
            }
            if(outputs[out].role==OutputRole::none||replaced(out))continue;
            if(out<outputFirs.size()&&outputFirs[out])
            {
                const auto& fir=*outputFirs[out];
                if(fir.sampleRate!=48000&&fir.taps.size()>1)
                {
                    // Match JUCE 8.0.12 Convolution, Trim::no/Normalise::no:
                    // same resampler, rounded length and source/destination gain.
                    const double ratio=fir.sampleRate/48000.0;
                    if(!std::isfinite(ratio)||ratio<=0)throw juce::String("Invalid output FIR sample rate.");
                    const int length=juce::roundToInt(std::max(1.0,fir.taps.size()/ratio));
                    juce::AudioBuffer<float> original(1,(int)fir.taps.size());
                    original.copyFrom(0,0,fir.taps.data(),(int)fir.taps.size());
                    juce::MemoryAudioSource source(original,false);
                    juce::ResamplingAudioSource resampler(&source,false,1);
                    resampler.setResamplingRatio(ratio);resampler.prepareToPlay(length,fir.sampleRate);
                    juce::AudioBuffer<float> converted(1,length);
                    resampler.getNextAudioBlock({&converted,0,length});converted.applyGain((float)ratio);
                    outFir[out]=spectrum(std::vector<float>(converted.getReadPointer(0),converted.getReadPointer(0)+length));
                }
                else outFir[out]=spectrum(fir.taps);
            }
            else if(outputs[out].convolution.mode!=InputConvolutionMode::off)
                throw juce::String("An output FIR has not finished installing.");
            for(const auto& band:outputs[out].dsp.peqBands)if(band.enabled)eq[out].push_back(correctionEqCoefficients(48000,band));
        }
        std::array<bool,32> active{};
        std::array<double,10> stageMaximum{};
        double finalAudioMaximum=0;
        std::vector<double> tactileUpperGain(outputs.size(),1);
        std::vector<TrSlopeResponse> tactileSlope(outputs.size());
        for(size_t out=0;out<outputs.size();++out)if(outputs[out].role==OutputRole::tr)
        {
            const auto& dsp=outputs[out].dsp;double db=std::isfinite(dsp.trDeviceGainDb)?std::clamp(dsp.trDeviceGainDb,-60.0,12.0):0;
            tactileSlope[out]=makeTrSlopeResponse(dsp.trSlope,48000);
            if(dsp.trCompressor.enabled)db+=sanitiseTrCompressorConfig(dsp.trCompressor).makeupDb;
            tactileUpperGain[out]=std::pow(10.0,db/20.0); // Downward compression can only reduce this bound.
        }
        int referenceBins=0;
        const auto response=[](const auto& filters,C z)
        {C v(1);for(const auto& q:filters)v*=((float)q.b0+(float)q.b1*z+(float)q.b2*z*z)/(C(1)+(float)q.a1*z+(float)q.a2*z*z);return v;};
        const auto matrixResponse=[&](size_t row,size_t col,int k,C z)
        {
            const auto& m=*matrix->artifact;const size_t cell=row*m.inputIds.size()+col;
            if(m.backend==xtc::LowbandMimoArtifact::Backend::fir)return matrixFir[cell][(size_t)k];
            using D=std::complex<double>;const D zd(z.real(),z.imag());
            const auto section=[&](const auto& q){return (q[0]+q[1]*zd+q[2]*zd*zd)/(q[3]+q[4]*zd+q[5]*zd*zd);};
            D correction=m.feed[cell];
            for(int s=0;s<m.parallelSections;++s)correction+=section(m.parallel[cell*(size_t)m.parallelSections+(size_t)s]);
            D low(1),direct(1);for(const auto& q:m.lowpass)low*=section(q);for(const auto& q:m.direct[row])direct*=section(q);
            const D h=direct*((m.primaryOutputs[col]==(int)row?D(1):D(0))+low*correction);
            return C((float)h.real(),(float)h.imag());
        };
        const auto apply=[](const auto& paths,const auto& input,auto& output,int k)
        {output.fill(C{});for(const auto& p:paths)if(p.in>=0&&p.in<32&&p.out>=0&&p.out<32)output[(size_t)p.out]+=p.h[(size_t)k]*input[(size_t)p.in];};
        const auto earPair = graph.sceneGraph && graph.configuration.destination == RenderDestination::headphones
            ? sceneEarOutputs(graph.configuration,graph.outputBindings) : std::array<int,2>{-1,-1};
        const auto earBank = [&](size_t out)
        {
            const int ear = (int)out==earPair[0] ? 0 : (int)out==earPair[1] ? 1 : -1;
            return ear<0 ? -1 : graph.configuration.postEq.linked ? 0 : ear+1;
        };
        for(int k=0;k<bins;++k)
        {
            const double hz=48000.0*k/size;const bool rmsBand=hz>=20&&hz<=20000;
            if(cancelled.load())throw juce::String("RMS preparation superseded.");
            if(rmsBand)++referenceBins;
            std::array<std::array<double,32>,10> magnitudes{};
            std::array<double,32> finalAudio{};
            const auto observe=[&](int stage,const auto& values){for(size_t i=0;i<values.size();++i)magnitudes[(size_t)stage][i]+=std::abs(values[i]);};
            const C z=std::polar(1.f,(float)(-juce::MathConstants<double>::twoPi*k/size));
            for(int source=0;source<graph.matrixInputs&&source<16;++source)
            {
                std::array<C,32> input{},scene{},ear{},rendered{},feeds{},middle{},hardware{};
                std::array<double,32> movingBound{};
                input[(size_t)source]=1;
                apply(u,input,scene,k);
                if(graph.sceneGraph)
                {
                    apply(o,scene,rendered,k);
                    for(size_t out=0;out<outputs.size()&&out<32;++out)
                    {
                        if(const int bank=earBank(out); bank>=0)
                            rendered[out]*=response(graph.postEqFilters[(size_t)bank],z);
                    }
                    hardware=rendered;observe(0,input);observe(1,scene);observe(3,rendered);observe(6,hardware);
                    const bool moving=std::any_of(graph.sceneSources.begin(),graph.sceneSources.end(),[&](const auto& s){return s.input==source&&s.kind==SceneSourceKind::object;});
                    if(moving)
                    {
                        double gain=0;for(const auto& s:graph.sceneSources)if(s.input==source)gain+=s.gain;
                        // Unit-sum interpolation stays inside the convex hull of
                        // basis transfers; metadata gain cannot exceed its design.
                        for(const auto& p:o)movingBound[(size_t)p.out]=std::max(movingBound[(size_t)p.out],gain*std::abs(p.h[(size_t)k]));
                        for(size_t out=0;out<outputs.size()&&out<32;++out)
                        {
                            magnitudes[3][out]+=std::max(0.,movingBound[out]-std::abs(rendered[out]));
                            if(const int bank=earBank(out); bank>=0)
                                movingBound[out]*=std::abs(response(graph.postEqFilters[(size_t)bank],z));
                        }
                    }
                }
                else
                {
                apply(b,scene,ear,k);apply(o,ear,rendered,k);
                observe(0,input);observe(1,scene);observe(2,ear);observe(3,rendered);
                for(int e=0;e<2;++e)rendered[(size_t)e]*=response(graph.postEqFilters[graph.configuration.postEq.linked?0:(size_t)e+1],z);
                observe(4,rendered);
                if(xtc)
                {
                    feeds[0]=(x[(size_t)FilterPath::speakerLeftFromLeft][(size_t)k]*rendered[0]+x[(size_t)FilterPath::speakerLeftFromRight][(size_t)k]*rendered[1])*xtc->trim;
                    feeds[1]=(x[(size_t)FilterPath::speakerRightFromLeft][(size_t)k]*rendered[0]+x[(size_t)FilterPath::speakerRightFromRight][(size_t)k]*rendered[1])*xtc->trim;
                }
                else {feeds[0]=rendered[0];feeds[1]=rendered[1];}
                // Native matrices use separate original-input feeds only for
                // Direct channels and dedicated TR/LFE routes, with aligned transport.
                observe(5,feeds);
                feeds[(size_t)source+2]=1;
                apply(c,feeds,middle,k);apply(d,middle,hardware,k);observe(6,hardware);
                }
                if(matrix&&matrix->artifact)
                {
                    const auto before=hardware;const auto beforeBound=movingBound;
                    for(size_t row=0;row<matrix->outputs.size();++row)
                    {
                        const int out=matrix->outputs[row];hardware[(size_t)out]=0;movingBound[(size_t)out]=0;
                        for(size_t col=0;col<matrix->inputs.size();++col)
                        {
                            const int in=matrix->inputs[col];const auto h=matrixResponse(row,col,k,z);
                            hardware[(size_t)out]+=h*before[(size_t)in];movingBound[(size_t)out]+=std::abs(h)*beforeBound[(size_t)in];
                        }
                    }
                }
                for(size_t out=0;out<outputs.size()&&out<32;++out)
                {
                    const auto& config=outputs[out];
                    if(config.role==OutputRole::none)continue;
                    C h=hardware[out];
                    double bound=std::max((double)std::abs(h),movingBound[out]);
                    if(!replaced(out))
                    {
                    for(const auto& q:eq[out]){const auto* a=q->getRawCoefficients();const auto f=(a[0]+a[1]*z+a[2]*z*z)/(C(1)+a[3]*z+a[4]*z*z);h*=f;bound*=std::abs(f);}
                    // Fractional output delay has a linear-interpolation magnitude.
                    const double delay=std::clamp(config.dsp.delayMs,0.0,999.0)*48.0;
                    const float fraction=(float)(delay-std::floor(delay));h*=C(1-fraction)+fraction*z;
                    h*=juce::Decibels::decibelsToGain((float)config.dsp.gainDb);
                    bound*=std::abs(C(1-fraction)+fraction*z)*juce::Decibels::decibelsToGain((float)config.dsp.gainDb);
                    magnitudes[7][out]+=bound;
                    if(!outFir[out].empty()){h*=outFir[out][(size_t)k];bound*=std::abs(outFir[out][(size_t)k]);}
                    }
                    magnitudes[8][out]+=bound;
                    // Keep physical calibration out of automatic RMS makeup:
                    // an absolute/relative device response must not be undone.
                    // Include its actual final transfer in the safety envelope.
                    if(const auto* calibration=physicalResponseCalibration(config);calibration&&calibration->enabled)
                    {
                        for(const auto& q:calibrationEq[out]){const auto* a=q->getRawCoefficients();bound*=std::abs((a[0]+a[1]*z+a[2]*z*z)/(C(1)+a[3]*z+a[4]*z*z));}
                        bound*=juce::Decibels::decibelsToGain((float)calibration->gainDb);
                        if(!calibrationFir[out].empty())bound*=std::abs(calibrationFir[out][(size_t)k]);
                    }
                    if(config.role==OutputRole::tr){magnitudes[9][out]+=bound*tactileUpperGain[out];continue;}
                    finalAudio[out]+=bound;
                    const double power=std::norm(h);if(!std::isfinite(power))throw juce::String("RMS reference overflowed.");
                    if(rmsBand){result.processedPower+=power;if(power>1e-20)active[(size_t)source]=true;}
                }
            }
            for(size_t out=0;out<outputs.size()&&out<32;++out)
                if(outputs[out].role==OutputRole::tr)
                    magnitudes[9][out]*=std::pow(10.0,tactileSlope[out].gainDbAtFrequency(hz)/20.0);
            // Coherent full-scale sinusoid envelope for each internal stage;
            // this is not an arbitrary-waveform L1/true-peak guarantee.
            for(size_t stage=0;stage<stageMaximum.size();++stage)
                for(double value:magnitudes[stage])stageMaximum[stage]=std::max(stageMaximum[stage],value);
            for(double value:finalAudio)finalAudioMaximum=std::max(finalAudioMaximum,value);
        }
        result.referencePower=(double)referenceBins*std::count(active.begin(),active.end(),true);
        const bool tactileOnly=result.referencePower<=0&&stageMaximum[9]>1e-12;
        if(!tactileOnly&&(result.referencePower<=0||result.processedPower<=1e-24)){result.silentReference=true;throw juce::String("No non-silent routed reference; automatic gain is unavailable.");}
        const auto gain=tactileOnly?0.0:10*std::log10(result.referencePower/result.processedPower);
        result.gainDb=std::clamp(gain,-60.0,96.0);result.limited=result.gainDb!=gain;
        stageMaximum[9]=std::max(stageMaximum[9],finalAudioMaximum)*std::pow(10.0,result.gainDb/20.0);
        const auto largest=std::max_element(stageMaximum.begin(),stageMaximum.end());
        result.limitingStage=(int)std::distance(stageMaximum.begin(),largest);
        result.maximumTransferDb=20*std::log10(std::max(1.0,*largest));
        result.inputCeilingDb=std::clamp(-result.maximumTransferDb-3.0,-60.0,0.0);
        result.recommendedInputDb=std::max(-60.0,result.inputCeilingDb-6.0);
    }
    catch(const juce::String& error){result.error=error;}
    catch(...){result.error="RMS preparation failed; no gain was installed.";}
    return result;
}
}
