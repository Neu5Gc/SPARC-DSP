#include "SourceOrirMimo.h"
#include "FftPlanCache.h"
#include <algorithm>
#include <complex>
#include <set>
#include <stdexcept>

namespace xtc::spatial
{
namespace
{
using Complex = std::complex<float>;
using Spectrum = std::vector<Complex>;
using Cancel = std::function<bool()>;
constexpr size_t maximumSamples = 262144;
constexpr size_t sourceIirSupport = 65536;
void checkpoint(const Cancel& c)
{ if(c && c()) throw std::runtime_error("Source ORIR MIMO superseded."); }
void require(bool condition, const juce::String& message)
{ if(!condition) throw std::runtime_error(message.toStdString()); }
void requireSourceIirBudget(size_t channels)
{require(channels*channels*sourceIirSupport*sizeof(float)<=128u*1024u*1024u,"Source IIR realization exceeds matrix budget.");}
bool finite(const std::vector<float>& x)
{ return !x.empty() && std::all_of(x.begin(),x.end(),[](float v){return std::isfinite(v);}); }
void requireQualifiedSourceArtifact(const LowbandMimoArtifact& artifact)
{
    std::string error;require(validateLowbandMimoArtifact(artifact,error),juce::String(error));
    const auto metadata=juce::JSON::parse(juce::String(artifact.metadataJson));
    const auto evidence=metadata["spatial_source"];
    bool sourceQualified=evidence.isObject()&&evidence["qualified"].isBool()&&(bool)evidence["qualified"]
        &&evidence["scope"].toString()=="source_orir_only";
    for(const auto* name:{"solver","realized_drive_grid","numeric","direct_gain_limits",
        "direct_acoustic_target","acoustic_target","realized_seat_protection"})
        sourceQualified=sourceQualified&&metadata["gates"][name].isBool()&&(bool)metadata["gates"][name];
    require(artifact.timingQualified&&((artifact.offlineQualified&&artifact.status=="offline_validated_pending_physical_acceptance")||sourceQualified),
        "RC matrix failed acoustic/numerical gates or has no source-domain qualification; existing renderer retained.");
}
int orderFor(size_t samples)
{ int order=0; for(size_t n=1;n<samples;n*=2)++order; return order; }
Spectrum transform(const std::vector<float>& x, const juce::dsp::FFT& fft, size_t size)
{
    Spectrum time(size), result(size);
    for(size_t n=0;n<x.size();++n)time[n]=x[n];
    fft.perform(time.data(),result.data(),false); return result;
}
std::vector<size_t> indices(const std::vector<StereoBrir>& source)
{
    std::vector<size_t> result; std::set<juce::String> ids;
    require(!source.empty() && source.size()<=32,"Source MIMO requires 1..32 BRIR entries.");
    for(size_t n=0;n<source.size();++n)
    {
        const auto& b=source[n];
        require(b.direction.id.isNotEmpty() && ids.insert(b.direction.id).second,"Source MIMO direction IDs must be unique.");
        require(b.sampleRate==48000 && finite(b.ears[0]) && finite(b.ears[1])
            && b.ears[0].size()==b.ears[1].size() && b.ears[0].size()<=maximumSamples,
            "Source MIMO requires finite 48 kHz paired-ear responses.");
        require(std::isfinite(b.direction.azimuthDegrees)&&std::isfinite(b.direction.elevationDegrees)
            &&std::isfinite(b.direction.distanceMetres)&&b.direction.distanceMetres>0,"Invalid source MIMO direction geometry.");
        if(!b.direction.lowFrequencyEffects)result.push_back(n);
    }
    require(result.size()>=2 && result.size()<=24,"Source MIMO requires 2..24 non-LFE directions.");
    return result;
}
double weight(double f,double upper)
{
    if(f<=10 || f>=upper)return 0;
    const double low=f>=20?1:0.5-0.5*std::cos(juce::MathConstants<double>::pi*(f-10)/10);
    const double high=f<=upper*.75?1:0.5+0.5*std::cos(juce::MathConstants<double>::pi*(f-upper*.75)/(upper*.25));
    return low*high;
}
}

SourceOrirMimoDesign designSourceOrirMimo(const std::vector<StereoBrir>& source,
    const SourceOrirMimoSettings& settings,const Cancel& cancel)
{
    SourceOrirMimoDesign result;
    try
    {
        checkpoint(cancel);
        require(settings.sharedTimeAndLevelReference,"Source MIMO requires confirmed common ORIR/BRIR time and level references; independently aligned/normalised captures are not valid.");
        require(std::isfinite(settings.upperHz) && settings.upperHz>=40 && settings.upperHz<=300
            && std::isfinite(settings.regularization) && settings.regularization>=0.001 && settings.regularization<=1,
            "Invalid source MIMO bandwidth/regularization.");
        const auto selected=indices(source); const size_t channels=selected.size();
        size_t longest=0;
        std::vector<std::vector<float>> targets;
        for(auto index:selected)
        {
            checkpoint(cancel); const auto& b=source[index];
            require(finite(b.omnidirectionalImpulse) && b.omnidirectionalImpulse.size()<=maximumSamples,
                b.direction.id+": missing/nonfinite/oversized ORIR.");
            const auto arrival=detectBrirDirectArrival(b.omnidirectionalImpulse,12,cancel);
            require((bool)arrival,b.direction.id+": ORIR arrival: "+arrival.error);
            auto target=b.omnidirectionalImpulse;
            const size_t keep=(size_t)arrival.peakSample+SourceOrirMimoSettings::directProtection;
            const size_t end=keep+SourceOrirMimoSettings::directFade;
            for(size_t n=keep;n<target.size();++n)
                target[n]=n>=end?0:(float)(target[n]*(.5+.5*std::cos(juce::MathConstants<double>::pi*(n-keep)/SourceOrirMimoSettings::directFade)));
            targets.push_back(std::move(target));
            longest=std::max(longest,b.omnidirectionalImpulse.size()); result.ids.push_back(b.direction.id);
        }
        const int order=orderFor(longest+SourceOrirMimoSettings::taps-1);
        const size_t size=size_t{1}<<order;
        // Workspaces are bounded before allocating. No N*N*FFT retained tensor.
        require(size*(channels+6)*sizeof(Complex)+size*(channels*(sizeof(double)+sizeof(float))+3*sizeof(double))+channels*channels*SourceOrirMimoSettings::taps*sizeof(float)<384u*1024u*1024u,
            "Source MIMO design exceeds the 384 MiB workspace budget.");
        const FftPlanCache::Lease fftPlan(order);const auto& fft=fftPlan.fft();
        std::vector<Spectrum> h; h.reserve(channels);
        for(auto index:selected){checkpoint(cancel);h.push_back(transform(source[index].omnidirectionalImpulse,fft,size));}
        std::vector<double> power(size), rowDrive(size*channels,0);
        std::vector<float> stopbandRow(size*channels,0);
        double maximumPower=0;
        for(size_t k=0;k<size;++k)
        { for(const auto& row:h)power[k]+=std::norm(row[k]); maximumPower=std::max(maximumPower,power[k]); }
        require(maximumPower>1e-20,"Source ORIR set is silent.");
        // Analytic frequency-dependent regularization, not post-hoc output trim.
        // For G=DI+H^H R/(s+lambda), each correction-row L1 norm equals
        // |H_i| sum_j |R_j|/(s+lambda). Bound it by gainLimit-1 so that
        // ||G_row||_1 <= gainLimit. Reserve1dB for finite causal projection;
        // the actual FIR is still independently checked at the original6dB gate.
        std::vector<double> residualSum(size),denominator(size);
        for(size_t input=0;input<channels;++input)
        {
            checkpoint(cancel);const auto target=transform(targets[input],fft,size);
            for(size_t k=0;k<size;++k)
            {const double f=48000.0*std::min(k,size-k)/size;residualSum[k]+=std::abs(target[k]-h[input][k])*weight(f,settings.upperHz);}
        }
        const double correctionBudget=std::pow(10.,SourceOrirMimoSettings::idealRowGainDb/20.)-1;
        for(size_t k=0;k<size;++k)
        {
            double strongest=0;for(const auto& row:h)strongest=std::max(strongest,(double)std::abs(row[k]));
            denominator[k]=std::max(power[k]*(1+settings.regularization)+maximumPower*1e-8,strongest*residualSum[k]/correctionBudget);
        }
        result.paths.resize(channels*channels);
        double before=0, after=0, targetEnergy=0, discarded=0, correctionEnergy=0;
        double bandBefore=0, bandAfter=0, bandTarget=0;
        for(size_t input=0;input<channels;++input)
        {
            checkpoint(cancel);
            auto t=transform(targets[input],fft,size);
            Spectrum desired(size), accumulated(size), residual(size), spectrum(size), time(size);
            double columnBefore=0,columnAfter=0,columnBandBefore=0,columnBandAfter=0,columnTarget=0;
            for(size_t k=0;k<size;++k)
            {
                const double f=48000.0*std::min(k,size-k)/size;
                const Complex delay=static_cast<Complex>(std::polar(1.0,-2*juce::MathConstants<double>::pi*k*result.referenceDelaySamples/size));
                const auto difference=(t[k]-h[input][k])*(float)weight(f,settings.upperHz);
                desired[k]=(h[input][k]+difference)*delay;
                residual[k]=difference*delay;
                before+=std::norm(residual[k]); targetEnergy+=std::norm(desired[k]);
                columnBefore+=std::norm(residual[k]);columnTarget+=std::norm(desired[k]);
                if(f>=20 && f<=settings.upperHz){bandBefore+=std::norm(residual[k]);bandTarget+=std::norm(desired[k]);columnBandBefore+=std::norm(residual[k]);}
            }
            for(size_t output=0;output<channels;++output)
            {
                checkpoint(cancel);
                for(size_t k=0;k<size;++k)
                    spectrum[k]=std::conj(h[output][k])*residual[k]/(float)denominator[k];
                // Denominator = HH^H + lambda; base ridge + analytic row bound.
                fft.perform(spectrum.data(),time.data(),true);
                auto& path=result.paths[output*channels+input];path.resize(SourceOrirMimoSettings::taps);
                for(size_t n=0;n<size;++n)
                {
                    const double energy=std::norm(time[n]); correctionEnergy+=energy;
                    if(n>=path.size()){discarded+=energy;continue;}
                    const double lead=n>=384?1:0.5-0.5*std::cos(juce::MathConstants<double>::pi*n/383.0);
                    const double tail=n<path.size()-256?1:0.5+0.5*std::cos(juce::MathConstants<double>::pi*(n-(path.size()-256))/255.0);
                    const double taper=lead*tail;discarded+=energy*(1-taper)*(1-taper);
                    path[n]=(float)(time[n].real()*taper);
                }
                if(output==input)path[(size_t)result.referenceDelaySamples]+=1;
                require(finite(path),"Source MIMO produced nonfinite FIR coefficients.");
                spectrum=transform(path,fft,size);
                for(size_t k=0;k<size;++k)
                {
                    accumulated[k]+=h[output][k]*spectrum[k];
                    rowDrive[output*size+k]+=std::abs(spectrum[k]);
                    const double f=48000.0*std::min(k,size-k)/size;
                    if(f>=2*settings.upperHz)
                    {
                        const Complex identity=output==input?static_cast<Complex>(std::polar(1.0,-2*juce::MathConstants<double>::pi*k*result.referenceDelaySamples/size)):Complex{};
                        stopbandRow[output*size+k]+=std::abs(spectrum[k]-identity);
                    }
                }
            }
            for(size_t k=0;k<size;++k)
            {
                const double error=std::norm(accumulated[k]-desired[k]);after+=error;columnAfter+=error;
                const double f=48000.0*std::min(k,size-k)/size;
                if(f>=20 && f<=settings.upperHz){bandAfter+=error;columnBandAfter+=error;}
            }
            require(columnAfter<=columnBefore*1.002+columnTarget*1e-12
                && columnBandAfter<=columnBandBefore*1.002+columnTarget*1e-12,
                "A source MIMO input worsens the realized full-grid/low-band target; existing renderer retained.");
        }
        const double drive=*std::max_element(rowDrive.begin(),rowDrive.end());
        result.maximumRowGainDb=20*std::log10(std::max(1e-30,drive));
        result.beforeError=std::sqrt(before/std::max(1e-30,targetEnergy));
        result.afterError=std::sqrt(after/std::max(1e-30,targetEnergy));
        result.bandBeforeError=std::sqrt(bandBefore/std::max(1e-30,bandTarget));
        result.bandAfterError=std::sqrt(bandAfter/std::max(1e-30,bandTarget));
        result.maximumStopbandCorrectionDb=20*std::log10(std::max(1e-15f,*std::max_element(stopbandRow.begin(),stopbandRow.end())));
        result.discardedCorrectionEnergy=discarded/std::max(1e-30,correctionEnergy);
        require(std::isfinite(result.afterError) && result.afterError<=result.beforeError*1.001+1e-6,
            "Finite causal source MIMO does not improve the selected direct target; existing renderer retained.");
        require(result.maximumRowGainDb<=6.0,"Source MIMO exceeds +6 dB coherent row-drive limit; existing renderer retained.");
        require(result.maximumStopbandCorrectionDb<=-35,"Finite source MIMO leaks above its low-band support (-35 dB row correction limit from twice the upper transition); existing renderer retained.");
        result.report="Source ORIR MIMO: one measured receiver x "+juce::String((int)channels)+" sources; single-position source correction, not physical-room/multipoint qualification.\n"
            "Target: original ORIR through trusted direct peak+8 ms, then12 ms cosine fade. Short direct/early target; no measured HATS LF extrapolation, flattening or minimum-phase claim.\n"
            "Identity-centred joint least squares; "+juce::String(settings.upperHz,1)+" Hz upper transition; relative regularization "+juce::String(settings.regularization,4)+".\n"
            "Frequency-dependent lambda also enforces an analytic5dB coherent-row design bound, with1dB reserved for finite projection and a separate6dB realized-FIR acceptance gate. No repeated gain repair/flattening.\n"
            "Actual float causal FIR: 8192 taps/path, 384-sample correction lead taper/256-sample tail taper; identity delta unchanged. One baked 480-sample (10 ms) reference, no extra runtime buffer. Full N x N matrix shared by L/R ears; no output trim.\n"
            "Full-grid target relative error: "+juce::String(result.beforeError,6)+" -> "+juce::String(result.afterError,6)
            +"; maximum coherent row drive "+juce::String(result.maximumRowGainDb,3)+" dB; causal projection correction-error energy fraction "+juce::String(result.discardedCorrectionEnergy,6)+".\n";
        result.report+="20 Hz..upper target relative error: "+juce::String(result.bandBeforeError,6)+" -> "+juce::String(result.bandAfterError,6)
            +"; each input checked separately. Above 2x upper, max coherent correction row "+juce::String(result.maximumStopbandCorrectionDb,3)+" dB (limit -35 dB relative to unity).\n";
    }
    catch(const std::exception& e){result.error=e.what();result.paths.clear();}
    return result;
}

SourceOrirMimoDesign sourceOrirMimoFromArtifact(const std::vector<StereoBrir>& source,
    const LowbandMimoArtifact& artifact,const Cancel& cancel)
{
    SourceOrirMimoDesign result;
    try
    {
        checkpoint(cancel);requireQualifiedSourceArtifact(artifact);
        const auto selected=indices(source);const size_t channels=selected.size();
        require(artifact.inputIds.size()<=channels&&artifact.outputIds.size()==channels,"Source MIMO requires every output matched to a non-LFE BRIR direction and named input primaries.");
        std::vector<int> inputs,outputs;
        for(auto index:selected)
        {
            const auto id=source[index].direction.id;result.ids.push_back(id);
            const auto in=std::find(artifact.inputIds.begin(),artifact.inputIds.end(),id.toStdString());
            const auto out=std::find(artifact.outputIds.begin(),artifact.outputIds.end(),id.toStdString());
            require(out!=artifact.outputIds.end(),"Matrix/BRIR source identity mismatch: "+id);
            inputs.push_back(in==artifact.inputIds.end()?-1:(int)(in-artifact.inputIds.begin()));outputs.push_back((int)(out-artifact.outputIds.begin()));
            require(inputs.back()<0||artifact.primaryOutputs[(size_t)inputs.back()]==outputs.back(),"Source MIMO primary mapping must retain the same named direction.");
        }
        for(const auto& id:artifact.inputIds)require(std::any_of(result.ids.begin(),result.ids.end(),[&](const auto& sourceId){return sourceId.toStdString()==id;}),"Unknown source input in RC matrix.");
        result.referenceDelaySamples=artifact.referenceDelaySamples;
        result.paths.resize(channels*channels);
        if(artifact.backend==LowbandMimoArtifact::Backend::fir)
        {
            require((size_t)artifact.firLength<=maximumSamples,"Source MIMO FIR exceeds full support capacity.");
            for(size_t out=0;out<channels;++out)for(size_t in=0;in<channels;++in)
            {
                checkpoint(cancel);if(inputs[in]<0){auto& path=result.paths[out*channels+in];path.assign((size_t)artifact.firLength,0);if(out==in)path[(size_t)artifact.referenceDelaySamples]=1;continue;}
                const size_t start=((size_t)outputs[out]*artifact.inputIds.size()+(size_t)inputs[in])*(size_t)artifact.firLength;
                result.paths[out*channels+in].assign(artifact.fir.begin()+start,artifact.fir.begin()+start+artifact.firLength);
            }
        }
        else
        {
            // Geometric zero-input tail and dense complex response are checked
            // against the original analytic IIR, not against a re-fitted model.
            constexpr size_t support=sourceIirSupport, horizon=support*2;
            requireSourceIirBudget(channels);
            struct State {double z1=0,z2=0;double tick(double x,const LowbandMimoArtifact::Sos& c){const auto y=c[0]*x+z1;z1=c[1]*x-c[4]*y+z2;z2=c[2]*x-c[5]*y;return y;}};
            const int fftOrder=17;const auto& fft=FftPlanCache::get(fftOrder);
            for(size_t out=0;out<channels;++out)for(size_t in=0;in<channels;++in)
            {
                checkpoint(cancel);if(inputs[in]<0){auto& path=result.paths[out*channels+in];path.assign(support,0);if(out==in)path[0]=1;continue;}
                const size_t cell=(size_t)outputs[out]*artifact.inputIds.size()+(size_t)inputs[in];
                std::vector<State> parallel((size_t)artifact.parallelSections),lp(artifact.lowpass.size()),eq(artifact.direct[(size_t)outputs[out]].size());
                auto& path=result.paths[out*channels+in];path.resize(support);double total=0,tail=0;
                for(size_t t=0;t<horizon;++t)
                {
                    if((t&4095)==0)checkpoint(cancel);const double x=t==0?1:0;double y=artifact.feed[cell]*x;
                    for(int section=0;section<artifact.parallelSections;++section)y+=parallel[(size_t)section].tick(x,artifact.parallel[cell*(size_t)artifact.parallelSections+(size_t)section]);
                    for(size_t section=0;section<lp.size();++section)y=lp[section].tick(y,artifact.lowpass[section]);
                    if(outputs[out]==artifact.primaryOutputs[(size_t)inputs[in]])y+=x;
                    for(size_t section=0;section<eq.size();++section)y=eq[section].tick(y,artifact.direct[(size_t)outputs[out]][section]);
                    require(std::isfinite(y),"Nonfinite IIR source realization.");total+=y*y;
                    if(t<support)path[t]=(float)y;else tail+=y*y;
                }
                require(tail<=std::max(1e-30,total)*1e-12,"Source IIR tail exceeds -120 dB energy at finite support; no truncation accepted.");
                const auto spectrum=transform(path,fft,horizon);double worst=0;
                for(size_t bin=0;bin<=horizon/2;++bin)
                {
                    const auto expected=lowbandMimoResponse(artifact,outputs[out],inputs[in],48000.0*bin/horizon);
                    worst=std::max(worst,std::abs(std::complex<double>(spectrum[bin])-expected)/std::max(1.0,std::abs(expected)));
                }
                require(worst<=1e-5,"Source IIR finite realization exceeds -100 dB dense-grid complex error; existing renderer retained.");
            }
            result.report="IIR realization: 65536 taps/path, original parallel+LP+DirectEQ topology; tail energy <= -120 dB and 131072-point dense-grid relative complex error <= -100 dB. This is a checked finite approximation, not infinite support identity.\n";
        }
        result.report+="Source ORIR MIMO: complete shared RC "+juce::String(artifact.backend==LowbandMimoArtifact::Backend::fir?"FIR":"IIR")+" artifact; DirectEQ included once, all cross paths shared by both ears.\n"
            "Rectangular RC matrices replace only their named source input columns; other directions retain the original response with common reference alignment.\n"
            "Source-domain validation does not qualify physical multipoint playback. Declared RC buffering is not inserted during offline BRIR composition.\n"
            "Original generator settings/evidence: "+juce::String(artifact.metadataJson)+"\n";
    }
    catch(const std::exception& e){result.error=e.what();result.paths.clear();}
    return result;
}

namespace
{
SourceOrirMimoAdmission admitSourceShape(const std::vector<StereoBrir>& source,
    const std::vector<juce::String>& ids,int referenceDelay,size_t taps,const Cancel& cancel)
{
    SourceOrirMimoAdmission result;
    try
    {
        checkpoint(cancel);
        const auto selected=indices(source);const size_t channels=selected.size();
        require(ids.size()==channels && referenceDelay>=0 && referenceDelay<=720,
            "Source MIMO dimensions/reference delay do not match BRIR.");
        require(taps>0&&taps<=maximumSamples,"Invalid source MIMO path.");
        size_t longest=0;
        for(size_t n=0;n<channels;++n)
        {
            require(source[selected[n]].direction.id==ids[n],"Source MIMO channel order mismatch.");
            longest=std::max(longest,source[selected[n]].ears[0].size());
            require(finite(source[selected[n]].omnidirectionalImpulse),"Source MIMO composition requires matching ORIR.");
            longest=std::max(longest,source[selected[n]].omnidirectionalImpulse.size());
        }
        require(longest+taps-1<=maximumSamples,"Full MIMO BRIR/ORIR convolution exceeds 262144 samples; no tail was truncated.");
        result.samples=longest+taps-1;result.fftOrder=orderFor(result.samples);result.fftSamples=size_t{1}<<result.fftOrder;
        result.workspaceBytes=channels*channels*taps*sizeof(float)+result.fftSamples*(channels+4)*sizeof(Complex)+source.size()*3*result.samples*sizeof(float);
        require(result.workspaceBytes<=384u*1024u*1024u,"Full source matrix composition exceeds the worker memory budget.");
        for(const auto& b:source)if(b.direction.lowFrequencyEffects)
        {
            for(const auto& ear:b.ears)
                require(ear.size()+(size_t)referenceDelay<=maximumSamples,"Delayed LFE exceeds source capacity.");
            if(!b.omnidirectionalImpulse.empty())
                require(finite(b.omnidirectionalImpulse)&&b.omnidirectionalImpulse.size()+(size_t)referenceDelay<=maximumSamples,"Invalid/oversized delayed LFE ORIR.");
        }
        checkpoint(cancel);result.sourceIndices=selected;
    }
    catch(const std::exception& e){result.error=e.what();result.sourceIndices.clear();}
    return result;
}
}

SourceOrirMimoAdmission admitSourceOrirMimo(const std::vector<StereoBrir>& source,
    const SourceOrirMimoDesign& design,const Cancel& cancel)
{
    SourceOrirMimoAdmission rejected;
    if(!design){rejected.error="Cannot apply invalid source MIMO design.";return rejected;}
    size_t taps=0;
    for(const auto& path:design.paths)
    {
        if(!finite(path)||path.size()>maximumSamples){rejected.error="Invalid source MIMO path.";return rejected;}
        taps=std::max(taps,path.size());
    }
    return admitSourceShape(source,design.ids,design.referenceDelaySamples,taps,cancel);
}

SourceOrirMimoAdmission admitSourceOrirMimo(const std::vector<StereoBrir>& source,
    const LowbandMimoArtifact& artifact,const Cancel& cancel)
{
    SourceOrirMimoAdmission rejected;
    try
    {
        checkpoint(cancel);requireQualifiedSourceArtifact(artifact);
        const auto selected=indices(source);
        require(artifact.outputIds.size()==selected.size()&&artifact.inputIds.size()<=selected.size(),
            "Source MIMO requires every output matched to a non-LFE BRIR direction and named input primaries.");
        std::vector<juce::String> ids;
        for(auto index:selected)
        {
            const auto id=source[index].direction.id;ids.push_back(id);
            const auto out=std::find(artifact.outputIds.begin(),artifact.outputIds.end(),id.toStdString());
            require(out!=artifact.outputIds.end(),"Matrix/BRIR source identity mismatch: "+id);
            const auto in=std::find(artifact.inputIds.begin(),artifact.inputIds.end(),id.toStdString());
            require(in==artifact.inputIds.end()||artifact.primaryOutputs[(size_t)(in-artifact.inputIds.begin())]==(int)(out-artifact.outputIds.begin()),
                "Source MIMO primary mapping must retain the same named direction.");
        }
        for(const auto& id:artifact.inputIds)
            require(std::any_of(ids.begin(),ids.end(),[&](const auto& sourceId){return sourceId.toStdString()==id;}),"Unknown source input in RC matrix.");
        if(artifact.backend==LowbandMimoArtifact::Backend::iir)requireSourceIirBudget(selected.size());
        return admitSourceShape(source,ids,artifact.referenceDelaySamples,
            artifact.backend==LowbandMimoArtifact::Backend::fir?(size_t)artifact.firLength:sourceIirSupport,cancel);
    }
    catch(const std::exception& e){rejected.error=e.what();}
    return rejected;
}

PreparedSpatialBrir applySourceOrirMimo(const std::vector<StereoBrir>& source,
    const SourceOrirMimoDesign& design,const Cancel& cancel)
{
    PreparedSpatialBrir result;
    try
    {
        const auto admission=admitSourceOrirMimo(source,design,cancel);
        require((bool)admission,admission.error);
        const auto& selected=admission.sourceIndices;const size_t channels=selected.size();
        const auto length=admission.samples,size=admission.fftSamples;const int order=admission.fftOrder;
        const FftPlanCache::Lease fftPlan(order);const auto& fft=fftPlan.fft();result.responses=source;result.timing.resize(source.size());
        for(int component=0;component<3;++component)
        {
            std::vector<Spectrum> original;original.reserve(channels);
            for(auto index:selected)
            {checkpoint(cancel);original.push_back(transform(component<2?source[index].ears[(size_t)component]:source[index].omnidirectionalImpulse,fft,size));}
            for(size_t input=0;input<channels;++input)
            {
                Spectrum sum(size),time(size);
                for(size_t output=0;output<channels;++output)
                {
                    checkpoint(cancel);const auto g=transform(design.paths[output*channels+input],fft,size);
                    for(size_t k=0;k<size;++k)sum[k]+=original[output][k]*g[k];
                }
                fft.perform(sum.data(),time.data(),true);
                auto& dest=component<2?result.responses[selected[input]].ears[(size_t)component]:result.responses[selected[input]].omnidirectionalImpulse;
                dest.resize(length);for(size_t n=0;n<length;++n)dest[n]=time[n].real();
                require(finite(dest),"Nonfinite source MIMO composition.");
            }
        }
        for(auto& b:result.responses)if(b.direction.lowFrequencyEffects)
        {
            for(auto& ear:b.ears)
            {
                require(ear.size()+(size_t)design.referenceDelaySamples<=maximumSamples,"Delayed LFE exceeds source capacity.");
                ear.insert(ear.begin(),(size_t)design.referenceDelaySamples,0);
            }
            if(!b.omnidirectionalImpulse.empty())
            {
                require(finite(b.omnidirectionalImpulse)&&b.omnidirectionalImpulse.size()+(size_t)design.referenceDelaySamples<=maximumSamples,"Invalid/oversized delayed LFE ORIR.");
                b.omnidirectionalImpulse.insert(b.omnidirectionalImpulse.begin(),(size_t)design.referenceDelaySamples,0);
            }
        }
        checkpoint(cancel);
    }
    catch(const std::exception& e){result.error=e.what();result.responses.clear();}
    return result;
}
}
