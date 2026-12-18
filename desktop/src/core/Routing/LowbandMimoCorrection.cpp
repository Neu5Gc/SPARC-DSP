#include "LowbandMimoCorrection.h"
#include "Spatialization/MimoConvolver.h"
#include <algorithm>
#include <cmath>
#include <limits>
#include <new>

namespace xtc
{
namespace
{
constexpr std::size_t budget = 128u * 1024u * 1024u;
bool reject (std::string& error, const char* text) { error = text; return false; }
bool stable (const LowbandMimoArtifact::Sos& s)
{
    for (double v : s) if (!std::isfinite(v)) return false;
    return s[3] == 1.0 && std::abs(s[5]) < 1.0
        && 1.0+s[4]+s[5] > 0.0 && 1.0-s[4]+s[5] > 0.0;
}
double poleRadius (const LowbandMimoArtifact::Sos& s)
{
    const double d=s[4]*s[4]-4*s[5];
    if(d<0) return std::sqrt(std::abs(s[5]));
    return std::max(std::abs((-s[4]+std::sqrt(d))/2),std::abs((-s[4]-std::sqrt(d))/2));
}
bool ids (const std::vector<std::string>& values)
{
    if(values.empty() || values.size()>24) return false;
    for(std::size_t i=0;i<values.size();++i)
    {
        if(values[i].empty() || values[i].size()>128 || values[i].find('\0')!=std::string::npos) return false;
        for(std::size_t j=0;j<i;++j) if(values[i]==values[j]) return false;
    }
    return true;
}
}

bool validateLowbandMimoArtifact (const LowbandMimoArtifact& a, std::string& error)
{
    error.clear();
    if(a.backend!=LowbandMimoArtifact::Backend::fir && a.backend!=LowbandMimoArtifact::Backend::iir)
        return reject(error,"Unknown MIMO backend.");
    if(a.sampleRate!=48000 || !ids(a.inputIds) || !ids(a.outputIds) || a.inputIds.size()>a.outputIds.size())
        return reject(error,"MIMO requires 48 kHz and distinct 1..24 input/output IDs (K<=N).");
    const auto k=a.inputIds.size(),n=a.outputIds.size(),cells=k*n;
    if(a.primaryOutputs.size()!=k || a.pathDelaySamples.size()!=cells || a.stageId.empty() || a.stageId.size()>128)
        return reject(error,"Invalid primary mapping, stage identity or delay matrix.");
    for(std::size_t j=0;j<k;++j)
    {
        if(a.primaryOutputs[j]<0 || a.primaryOutputs[j]>=(int)n) return reject(error,"Primary output is outside the matrix.");
        for(std::size_t p=0;p<j;++p) if(a.primaryOutputs[p]==a.primaryOutputs[j]) return reject(error,"Primary outputs must be distinct.");
    }
    if(!a.directEqIncluded || !a.lowbandMimoIncluded || a.referenceDelaySamples<0
       || a.declaredNewBufferSamples<0 || a.maximumAdditionalSamples<0 || a.maximumAdditionalSamples>720
       || a.referenceDelaySamples>a.maximumAdditionalSamples
       || a.declaredNewBufferSamples>a.maximumAdditionalSamples-a.referenceDelaySamples)
        return reject(error,"Invalid baked correction or additional-latency contract.");
    for(int d:a.pathDelaySamples) if(d<0 || d>524288) return reject(error,"Invalid path timing metadata.");
    if(a.backend==LowbandMimoArtifact::Backend::fir)
    {
        if(a.firLength<1 || a.firLength>spatial::MimoConvolver::maxTapsPerPath
           || cells*(std::size_t)a.firLength>budget/sizeof(float)
           || a.fir.size()!=cells*(std::size_t)a.firLength || a.referenceDelaySamples>=a.firLength)
            return reject(error,"Invalid FIR matrix dimensions or coefficient budget.");
        for(float v:a.fir) if(!std::isfinite(v)) return reject(error,"Nonfinite FIR coefficient.");
        if(!a.parallel.empty() || !a.feed.empty() || !a.lowpass.empty() || !a.direct.empty())
            return reject(error,"FIR artifact must contain final kernels, not a second EQ/IIR path.");
    }
    else
    {
        if(!a.fir.empty() || a.firLength!=0 || a.parallelSections<0 || a.parallelSections>32
           || a.feed.size()!=cells || a.parallel.size()!=cells*(std::size_t)a.parallelSections
           || a.lowpass.size()>32 || a.direct.size()!=n || a.referenceDelaySamples!=0 || a.declaredNewBufferSamples!=0)
            return reject(error,"Invalid zero-delay IIR matrix dimensions/composition.");
        for(int d:a.pathDelaySamples) if(d!=0) return reject(error,"IIR path delays must be zero.");
        for(double v:a.feed) if(!std::isfinite(v)) return reject(error,"Nonfinite IIR feedthrough.");
        for(std::size_t c=0;c<cells;++c) for(int s=0;s<a.parallelSections;++s)
        {
            const auto& v=a.parallel[c*(std::size_t)a.parallelSections+s];
            if(!stable(v)) return reject(error,"Unstable or unnormalized IIR section.");
            const auto& shared=a.parallel[(std::size_t)s];
            for(int t=3;t<6;++t) if(v[t]!=shared[t]) return reject(error,"IIR denominators must be shared.");
        }
        for(const auto& v:a.lowpass) if(!stable(v)) return reject(error,"Invalid correction low-pass section.");
        for(const auto& row:a.direct)
        {
            if(row.size()>32) return reject(error,"Too many direct EQ sections.");
            for(const auto& v:row) if(!stable(v)) return reject(error,"Invalid output direct EQ section.");
        }
    }
    return true;
}

std::complex<double> lowbandMimoResponse(const LowbandMimoArtifact& a,int output,int input,double hz) noexcept
{
    using C=std::complex<double>;
    if(output<0 || input<0 || output>=(int)a.outputIds.size() || input>=(int)a.inputIds.size()
       || !std::isfinite(hz) || hz<0 || hz>a.sampleRate*.5)
        return {std::numeric_limits<double>::quiet_NaN(),0};
    const C z=std::polar(1.0,-2*3.14159265358979323846*hz/a.sampleRate);
    const auto cell=(std::size_t)output*a.inputIds.size()+input;
    auto sos=[&](const LowbandMimoArtifact::Sos& s){return (s[0]+s[1]*z+s[2]*z*z)/(s[3]+s[4]*z+s[5]*z*z);};
    if(a.backend==LowbandMimoArtifact::Backend::fir)
    {
        C value=0;const auto at=cell*(std::size_t)a.firLength;
        for(int n=a.firLength;n-->0;)value=value*z+(double)a.fir[at+(std::size_t)n];
        return value;
    }
    C value=a.feed[cell];
    for(int p=0;p<a.parallelSections;++p)value+=sos(a.parallel[cell*(std::size_t)a.parallelSections+p]);
    for(const auto& s:a.lowpass)value*=sos(s);
    if(a.primaryOutputs[(std::size_t)input]==output)value+=1.;
    for(const auto& s:a.direct[(std::size_t)output])value*=sos(s);
    return value;
}

struct LowbandMimoCorrection::State
{
    struct Delay { double a=0,b=0; };
    std::shared_ptr<const LowbandMimoArtifact> model;
    spatial::MimoConvolver fir;
    std::vector<float> input;
    std::vector<Delay> poles,lp,eq;
    std::vector<double> current;
    std::vector<int> primary,eqOffset;
    int k=0,n=0,capacity=0,warmup=0,baselineLatency=0;
    bool fault=false;
    Resources usage;
    static double section(double x,const LowbandMimoArtifact::Sos& c,Delay& d) noexcept
    {
        const double y=c[0]*x+d.a;
        d.a=c[1]*x-c[4]*y+d.b;d.b=c[2]*x-c[5]*y;return y;
    }
};

LowbandMimoCorrection::LowbandMimoCorrection()=default;
LowbandMimoCorrection::~LowbandMimoCorrection()=default;
LowbandMimoCorrection::LowbandMimoCorrection(LowbandMimoCorrection&&) noexcept=default;
LowbandMimoCorrection& LowbandMimoCorrection::operator=(LowbandMimoCorrection&&) noexcept=default;

bool LowbandMimoCorrection::prepare(std::shared_ptr<const LowbandMimoArtifact> a,int rate,int block,const Binding& b,std::string& e)
{return prepareImpl(std::move(a),rate,block,b,e,false);}
bool LowbandMimoCorrection::prepareDiagnosticProbe(std::shared_ptr<const LowbandMimoArtifact> a,int rate,int block,const Binding& b,std::string& e)
{return prepareImpl(std::move(a),rate,block,b,e,true);}
bool LowbandMimoCorrection::prepareImpl(std::shared_ptr<const LowbandMimoArtifact> a,int rate,int block,const Binding& b,std::string& e,bool probe)
{
    if(!a || !validateLowbandMimoArtifact(*a,e)) return false;
    if(rate!=a->sampleRate || block<1 || block>spatial::MimoConvolver::maxBlockSize)
        return reject(e,"MIMO sample rate/block capacity mismatch.");
    if(!probe && (a->sourceOnly || !a->offlineQualified || !a->timingQualified || a->status!="offline_validated_pending_physical_acceptance"))
        return reject(e,"MIMO artifact is diagnostic_rejected or lacks offline qualification; cannot install.");
    if(b.inputIds!=a->inputIds || b.outputIds!=a->outputIds)
        return reject(e,"MIMO ordered input/output binding IDs do not match.");
    if(b.baselineProcessingLatencySamples<0 || b.baselineProcessingLatencySamples>8192)
        return reject(e,"Invalid previous-stage buffering ledger.");
    if(b.directEqAlreadyApplied || b.roomCorrectionAlreadyApplied
       || std::find(b.alreadyAppliedStageIds.begin(),b.alreadyAppliedStageIds.end(),a->stageId)!=b.alreadyAppliedStageIds.end())
        return reject(e,"MIMO would duplicate an existing correction stage.");
    try
    {
        auto s=std::make_unique<State>();s->model=std::move(a);s->k=(int)s->model->inputIds.size();s->n=(int)s->model->outputIds.size();s->capacity=block;s->baselineLatency=b.baselineProcessingLatencySamples;
        auto& m=*s->model;s->usage.inputChannels=s->k;s->usage.outputChannels=s->n;s->usage.diagnosticProbe=probe;
        s->usage.artifactBytes=m.encodedBytes.size()+m.fir.size()*sizeof(float)+m.feed.size()*sizeof(double)+m.parallel.size()*sizeof(LowbandMimoArtifact::Sos);
        s->usage.artifactBytes+=m.lowpass.size()*sizeof(LowbandMimoArtifact::Sos);
        for(const auto& row:m.direct)s->usage.artifactBytes+=row.size()*sizeof(LowbandMimoArtifact::Sos);
        if(m.backend==LowbandMimoArtifact::Backend::fir)
        {
            std::vector<spatial::MimoConvolver::Path> paths;paths.reserve((std::size_t)s->n*s->k);
            for(int i=0;i<s->n;++i) for(int j=0;j<s->k;++j)
            {
                const auto first=m.fir.begin()+((std::size_t)i*s->k+j)*m.firLength;
                paths.push_back({j,i,std::vector<float>(first,first+m.firLength)});
            }
            if(!s->fir.prepare(s->k,s->n,block,paths,e,true)) return false;
            const auto r=s->fir.resources();s->usage.allocatedBytes=r.allocatedBytes;
            s->usage.complexMultiplyAddsPerPartition=r.complexMultiplyAddsPerPartition;s->usage.firLength=m.firLength;
            s->warmup=r.longestImpulse+s->fir.latencySamples();
        }
        else
        {
            s->input.resize((std::size_t)s->k*block);s->poles.resize((std::size_t)s->k*m.parallelSections);s->current.resize(s->poles.size());
            s->lp.resize((std::size_t)s->n*m.lowpass.size());s->primary.assign(s->n,-1);s->eqOffset.resize(s->n);
            for(int j=0;j<s->k;++j)s->primary[(std::size_t)m.primaryOutputs[(std::size_t)j]]=j;
            std::size_t count=0;double radius=0;
            for(int i=0;i<s->n;++i){s->eqOffset[(std::size_t)i]=(int)count;count+=m.direct[(std::size_t)i].size();}
            s->eq.resize(count);
            for(const auto& v:m.parallel)radius=std::max(radius,poleRadius(v));
            for(const auto& v:m.lowpass)radius=std::max(radius,poleRadius(v));
            for(const auto& row:m.direct)for(const auto& v:row)radius=std::max(radius,poleRadius(v));
            const double settle=radius>0?std::ceil(std::log(1e-9)/std::log(radius)):0;
            if(!std::isfinite(settle) || settle>480000) return reject(e,"IIR settling estimate exceeds the prepared limit.");
            s->warmup=(int)settle;s->usage.parallelSections=m.parallelSections;
            s->usage.allocatedBytes=s->input.size()*sizeof(float)+(s->poles.size()+s->lp.size()+s->eq.size())*sizeof(State::Delay)+s->current.size()*sizeof(double);
            s->usage.allocatedBytes+=(s->primary.size()+s->eqOffset.size())*sizeof(int);
        }
        if(s->usage.allocatedBytes>budget)return reject(e,"MIMO prepared buffers exceed capacity.");
        const int addedBuffer=std::max(0,s->fir.latencySamples()-s->baselineLatency);
        if(addedBuffer>m.declaredNewBufferSamples || m.referenceDelaySamples+addedBuffer>m.maximumAdditionalSamples)
            return reject(e,"Actual native buffering exceeds the artifact's added-delay budget.");
        state.swap(s);e.clear();return true;
    }
    catch(const std::bad_alloc&){return reject(e,"MIMO could not allocate prepared capacity.");}
}

void LowbandMimoCorrection::reset() noexcept
{
    if(!state)return;state->fault=false;
    if(state->model->backend==LowbandMimoArtifact::Backend::fir){state->fir.reset();return;}
    std::fill(state->poles.begin(),state->poles.end(),State::Delay{});std::fill(state->lp.begin(),state->lp.end(),State::Delay{});
    std::fill(state->eq.begin(),state->eq.end(),State::Delay{});std::fill(state->current.begin(),state->current.end(),0.);
}
bool LowbandMimoCorrection::process(const float* const* input,int k,float* const* output,int n,int samples) noexcept
{
    if(!state || k!=state->k || n!=state->n || samples<0 || samples>state->capacity)return false;
    if(samples==0)return true;
    if(state->model->backend==LowbandMimoArtifact::Backend::fir)return state->fir.process(input,k,output,n,samples);
    if(!output)return false;
    const auto bytes=(std::size_t)samples*sizeof(float);
    for(int i=0;i<n;++i)
    {
        if(!output[i])return false;const auto a=reinterpret_cast<std::uintptr_t>(output[i]);
        if(a>std::numeric_limits<std::uintptr_t>::max()-bytes)return false;
        for(int j=0;j<i;++j){const auto b=reinterpret_cast<std::uintptr_t>(output[j]);if(a<b+bytes && b<a+bytes)return false;}
    }
    auto& s=*state;auto silence=[&](){for(int i=0;i<n;++i)std::fill_n(output[i],samples,0.f);};
    if(s.fault){silence();return false;}
    for(int j=0;j<k;++j)for(int t=0;t<samples;++t)
    {
        float x=input && input[j]?input[j][t]:0.f;
        if(!std::isfinite(x)){s.fault=true;silence();return false;}
        s.input[(std::size_t)j*s.capacity+t]=x;
    }
    const auto& m=*s.model;const auto sections=(std::size_t)m.parallelSections;
    for(int t=0;t<samples;++t)
    {
        for(int j=0;j<k;++j)for(std::size_t p=0;p<sections;++p)
        {
            const auto at=(std::size_t)j*sections+p;const auto& a=m.parallel[p];auto& d=s.poles[at];
            s.current[at]=(double)s.input[(std::size_t)j*s.capacity+t]-a[4]*d.a-a[5]*d.b;
            if(!std::isfinite(s.current[at])){s.fault=true;silence();return false;}
        }
        for(int i=0;i<n;++i)
        {
            double y=0;
            for(int j=0;j<k;++j)
            {
                const auto cell=(std::size_t)i*k+j;y+=m.feed[cell]*s.input[(std::size_t)j*s.capacity+t];
                for(std::size_t p=0;p<sections;++p){const auto at=(std::size_t)j*sections+p;const auto& c=m.parallel[cell*sections+p];y+=c[0]*s.current[at]+c[1]*s.poles[at].a+c[2]*s.poles[at].b;}
            }
            for(std::size_t p=0;p<m.lowpass.size();++p)y=State::section(y,m.lowpass[p],s.lp[(std::size_t)i*m.lowpass.size()+p]);
            if(s.primary[(std::size_t)i]>=0)y+=s.input[(std::size_t)s.primary[(std::size_t)i]*s.capacity+t];
            for(std::size_t p=0;p<m.direct[(std::size_t)i].size();++p)y=State::section(y,m.direct[(std::size_t)i][p],s.eq[(std::size_t)s.eqOffset[(std::size_t)i]+p]);
            const float value=(float)y;if(!std::isfinite(value)){s.fault=true;silence();return false;}output[i][t]=value;
        }
        for(std::size_t p=0;p<s.poles.size();++p){s.poles[p].b=s.poles[p].a;s.poles[p].a=s.current[p];}
    }
    return true;
}
bool LowbandMimoCorrection::isPrepared()const noexcept{return state!=nullptr;}
bool LowbandMimoCorrection::hasFault()const noexcept{return state && (state->fault || state->fir.hasFault());}
int LowbandMimoCorrection::inputCount()const noexcept{return state?state->k:0;}
int LowbandMimoCorrection::outputCount()const noexcept{return state?state->n:0;}
int LowbandMimoCorrection::maximumBlockSize()const noexcept{return state?state->capacity:0;}
int LowbandMimoCorrection::processingLatencySamples()const noexcept{return state?state->fir.latencySamples():0;}
int LowbandMimoCorrection::referenceDelaySamples()const noexcept{return state?state->model->referenceDelaySamples:0;}
int LowbandMimoCorrection::alignmentSamples()const noexcept{return processingLatencySamples()+referenceDelaySamples();}
int LowbandMimoCorrection::additionalLatencySamples()const noexcept{return state?referenceDelaySamples()+std::max(0,processingLatencySamples()-state->baselineLatency):0;}
int LowbandMimoCorrection::warmupSamples()const noexcept{return state?state->warmup:0;}
LowbandMimoCorrection::Resources LowbandMimoCorrection::resources()const noexcept{return state?state->usage:Resources{};}
std::shared_ptr<const LowbandMimoArtifact> LowbandMimoCorrection::artifact()const noexcept{return state?state->model:nullptr;}
std::complex<double> LowbandMimoCorrection::response(int output,int input,double hz)const noexcept
{return state?lowbandMimoResponse(*state->model,output,input,hz):std::complex<double>{std::numeric_limits<double>::quiet_NaN(),0};}
} // namespace xtc
