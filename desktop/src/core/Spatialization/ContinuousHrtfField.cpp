#include "ContinuousHrtfField.h"
#include "FftPlanCache.h"
#include "Xtc/SharedDummyHead/RigidSphereHrtf.h"
#include <algorithm>
#include <complex>
#include <numeric>
#include <stdexcept>
#include <cstring>
#include <limits>
#include <juce_cryptography/juce_cryptography.h>

namespace xtc::spatial
{
namespace
{
using Z = std::complex<float>;
using Spectrum = std::vector<Z>;
constexpr double rate = 48000, pi = juce::MathConstants<double>::pi;
constexpr int N = ContinuousHrtfField::fftSize, C = ContinuousHrtfField::centreSample;
constexpr int A = ContinuousHrtfField::bodyCentre, priorNodes = 65;
void check(bool ok, const char* why) {if(!ok)throw std::runtime_error(why);}
void checkpoint(const std::function<bool()>& cancel) {check(!cancel || !cancel(),"HRTF modelling cancelled.");}
std::array<double,3> unit(double az,double el)
{az*=pi/180;el*=pi/180;return {std::cos(az)*std::cos(el),std::sin(az)*std::cos(el),std::sin(el)};}
double dot(const std::array<double,3>& a,const std::array<double,3>& b)
{return a[0]*b[0]+a[1]*b[1]+a[2]*b[2];}
Spectrum transform(const std::vector<float>& input)
{
    const auto& fft=FftPlanCache::get(11); Spectrum x(N),y(N);
    for(size_t i=0;i<input.size()&&i<N;++i)x[i]=input[i];
    fft.perform(x.data(),y.data(),false);return y;
}
std::vector<float> inverse(const Spectrum& input)
{
    const auto& fft=FftPlanCache::get(11);Spectrum y(N);fft.perform(input.data(),y.data(),true);
    std::vector<float> result(N);for(int n=0;n<N;++n){result[(size_t)n]=y[(size_t)n].real();check(std::isfinite(result[(size_t)n]),"Nonfinite HRTF synthesis.");}return result;
}
int peak(const std::vector<float>& x)
{int at=0;for(int n=1;n<(int)x.size();++n)if(std::abs(x[(size_t)n])>std::abs(x[(size_t)at]))at=n;return at;}
void hermitian(Spectrum& x)
{x[0].imag(0);x[N/2].imag(0);for(int k=1;k<N/2;++k)x[(size_t)(N-k)]=std::conj(x[(size_t)k]);}
std::vector<float> place(const Spectrum& body,double offset)
{
    // The aligned inverse FFT has signed-time precursor samples at its end.
    // Place the spectrum BEFORE IFFT; treating those as a linear tail would
    // discard valid precursors instead of moving them into the causal guard.
    Spectrum spectrum(N);
    for(int k=0;k<=N/2;++k)
    {
        const auto delay=std::polar(1.,-2*pi*k*offset/N);
        spectrum[(size_t)k]=body[(size_t)k]*(Z)delay;
    }
    hermitian(spectrum);auto out=inverse(spectrum);double edge=0,total=0;
    for(int n=0;n<N;++n){const double power=(double)out[(size_t)n]*out[(size_t)n];total+=power;if(n<64||n>=N-64)edge+=power;}
    check(total>1.e-24&&edge/std::max(total,1.e-24)<1.e-5,"HRTF causal support insufficient; no automatic tail crop.");
    return out;
}
double itdPeak(const StereoBrir& h) {return peak(h.ears[1])-peak(h.ears[0]);}
// Worker-only low-frequency arrival alignment. Dominant signed HRIR peaks can
// change with direction without representing the binaural timing cue. Keep the
// complete measured direct response; remove/reapply this phase delay only when
// interpolating, never replace the measured magnitude or ear level difference.
double lowBandItd(const StereoBrir& h,const juce::dsp::FFT& fine)
{
    constexpr int analysis=8192,upsampled=131072;
    const auto& fft=FftPlanCache::get(13);
    std::vector<Z> time(analysis),left(analysis),right(analysis),cross(upsampled),correlation(upsampled);
    for(int ear=0;ear<2;++ear)
    {
        std::fill(time.begin(),time.end(),Z{});
        for(int n=0;n<N;++n)time[(size_t)n]=h.ears[(size_t)ear][(size_t)n];
        fft.perform(time.data(),ear==0?left.data():right.data(),false);
    }
    double power=0;
    for(int k=1;k<analysis/2;++k)
    {
        const double hz=k*rate/analysis;if(hz<300||hz>1500)continue;
        const auto value=right[(size_t)k]*std::conj(left[(size_t)k]);power+=std::abs(value);
        cross[(size_t)k]=value;cross[(size_t)(upsampled-k)]=std::conj(value);
    }
    check(power>1.e-24,"Measured direct response has insufficient low-band binaural timing energy.");
    fine.perform(cross.data(),correlation.data(),true);
    int best=-1536;float maximum=-std::numeric_limits<float>::infinity();
    for(int lag=-1536;lag<=1536;++lag)
    {const auto value=correlation[(size_t)((lag+upsampled)%upsampled)].real();if(value>maximum){maximum=value;best=lag;}}
    check(best>-1536&&best<1536,"Low-band HRTF timing exceeded the 2 ms search guard.");
    return best/16.;
}
double spectralError(const StereoBrir& a,const StereoBrir& b)
{
    double sum=0;int count=0;
    for(int ear=0;ear<2;++ear)
    {
        const auto x=transform(a.ears[(size_t)ear]),y=transform(b.ears[(size_t)ear]);
        for(double hz=200;hz<=16000;hz*=std::pow(2.,1./12))
        {
            const int k=(int)std::lround(hz*N/rate);
            const double e=20*std::log10(std::max(1.e-8f,std::abs(x[(size_t)k]))/std::max(1.e-8f,std::abs(y[(size_t)k])));
            sum+=e*e;++count;
        }
    }
    return std::sqrt(sum/count);
}
}

struct ContinuousHrtfField::Prior
{
    Settings config;
    std::array<Spectrum,priorNodes> body;
    std::array<double,priorNodes> earOffset{};
    Prior() = default; // Restore-only: no diffraction calculation or coefficient fitting.
    explicit Prior(const Settings& s,const std::function<bool()>& cancel):config(s)
    {
        for(int j=0;j<priorNodes;++j)
        {
            checkpoint(cancel);const double cosine=-1+2.*j/(priorNodes-1);
            Spectrum spectrum(N);
            for(int k=0;k<=N/2;++k)
            {
                if(k%128==0)checkpoint(cancel);
                const double hz=k*rate/N;
                auto h=shared_dummy_head::rigidSphereResponse(hz,s.earSpacingCm*.005,s.referenceDistanceMetres,cosine);
                check(std::isfinite(h.real())&&std::isfinite(h.imag()),"Rigid-sphere prior failed.");
                const double taper=hz<=20000?1.:.5+.5*std::cos(pi*(hz-20000)/4000);
                h*=std::polar(taper,-2*pi*k*C/N);
                spectrum[(size_t)k]={(float)h.real(),(float)h.imag()};
            }
            hermitian(spectrum);auto time=inverse(spectrum);const int p=peak(time);earOffset[(size_t)j]=p-C;
            for(int k=0;k<=N/2;++k)spectrum[(size_t)k]*=std::polar(1.f,(float)(2*pi*k*(p-A)/N));
            hermitian(spectrum);body[(size_t)j]=std::move(spectrum);
        }
    }
    std::pair<Spectrum,double> sample(double cosine) const
    {
        const double p=std::clamp((cosine+1)*.5*(priorNodes-1),0.,(double)priorNodes-1);
        const int lo=(int)std::floor(p),hi=std::min(lo+1,priorNodes-1);const float f=(float)(p-lo);
        Spectrum value(N);for(int k=0;k<N;++k)value[(size_t)k]=(1-f)*body[(size_t)lo][(size_t)k]+f*body[(size_t)hi][(size_t)k];
        return {std::move(value),(1-f)*earOffset[(size_t)lo]+f*earOffset[(size_t)hi]};
    }
};
struct ContinuousHrtfField::Node
{
    StereoBrir direct;
    std::array<double,3> direction{};
    std::array<Spectrum,2> aligned;
    double itd=0,itdResidual=0;
};

ContinuousHrtfField::Build ContinuousHrtfField::create(const std::vector<StereoBrir>& measured,const Settings& settings,
    const std::function<bool()>& cancel,std::shared_ptr<const Prior> prior,bool allowStereoPair)
{
    Build result;
    try
    {
        check(measured.size()>=(allowStereoPair?2u:3u)&&measured.size()<=128,"Continuous HRTF has insufficient measured directions.");
        check(std::isfinite(settings.earSpacingCm)&&settings.earSpacingCm>=10&&settings.earSpacingCm<=25
            &&std::isfinite(settings.referenceDistanceMetres)&&settings.referenceDistanceMetres>settings.earSpacingCm*.005
            &&std::isfinite(settings.directWindowMs)&&settings.directWindowMs>=.5&&settings.directWindowMs<=10,"Invalid HRTF geometry/window.");
        if(prior)check(prior->config==settings,"HRTF prior settings mismatch.");
        else prior=std::make_shared<Prior>(settings,cancel);
        auto model=std::make_shared<ContinuousHrtfField>();model->config=settings;model->sphere=std::move(prior);
        const auto& itdPlan=FftPlanCache::get(17); // too large to be retained: one for all directions
        for(const auto& h:measured)
        {
            checkpoint(cancel);if(h.direction.lowFrequencyEffects)continue;
            check(h.sampleRate==rate&&std::isfinite(h.direction.azimuthDegrees)&&std::isfinite(h.direction.elevationDegrees)
                &&h.direction.elevationDegrees>=-90&&h.direction.elevationDegrees<=90,"Invalid HRTF measurement direction/rate.");
            auto node=std::make_shared<Node>();node->direction=unit(h.direction.azimuthDegrees,h.direction.elevationDegrees);
            for(const auto& other:model->nodes)check(dot(node->direction,other->direction)<1-1.e-10,"Duplicate HRTF measurement direction.");
            std::array<BrirDirectArrival,2> arrival;
            for(int ear=0;ear<2;++ear)
            {
                check(!h.ears[(size_t)ear].empty()&&h.ears[(size_t)ear].size()<=262144,"Invalid HRTF measurement support.");
                for(float v:h.ears[(size_t)ear])check(std::isfinite(v),"Nonfinite HRTF measurement.");
                arrival[(size_t)ear]=detectBrirDirectArrival(h.ears[(size_t)ear],12,cancel);
                check((bool)arrival[(size_t)ear],"HRTF direct arrival is not trusted; inspect measurement.");
            }
            node->itd=arrival[1].peakSample-arrival[0].peakSample;
            check(std::abs(node->itd)<=96,"Measured peak ITD exceeds 2ms.");
            node->direct.direction=h.direction;
            std::array<double,2> baseOffset{};
            for(int ear=0;ear<2;++ear)
            {
                auto base=model->sphere->sample((ear==0?1:-1)*node->direction[1]);baseOffset[(size_t)ear]=base.second;
                std::vector<float> body(N);const int p=arrival[(size_t)ear].peakSample;
                const int end=(int)std::lround(settings.directWindowMs*48),fade=48;
                for(int relative=-128;relative<=end+fade;++relative)
                {
                    const int index=p+relative,target=A+relative;
                    if(index<0||index>=(int)h.ears[(size_t)ear].size()||target<0||target>=N)continue;
                    double window=1;
                    if(relative<-112)window=.5-.5*std::cos(pi*(relative+128)/16.);
                    if(relative>end)window=.5+.5*std::cos(pi*(relative-end)/fade);
                    body[(size_t)target]=(float)(h.ears[(size_t)ear][(size_t)index]*window);
                }
                auto spectrum=transform(body);
                for(int k=0;k<=N/2;++k){const double hz=k*rate/N;const float taper=hz<=20000?1.f:(float)(.5+.5*std::cos(pi*(hz-20000)/4000));spectrum[(size_t)k]*=taper;}
                hermitian(spectrum);
                node->aligned[(size_t)ear]=spectrum;
                node->direct.ears[(size_t)ear]=place(spectrum,C-A+(ear==0?-1:1)*node->itd*.5);
            }
            node->itd=lowBandItd(node->direct,itdPlan);
            for(int ear=0;ear<2;++ear)
            {
                auto aligned=transform(node->direct.ears[(size_t)ear]);
                const double remove=C-A+(ear==0?-.5:.5)*node->itd;
                for(int k=0;k<=N/2;++k)aligned[(size_t)k]*=std::polar(1.f,(float)(2*pi*k*remove/N));
                hermitian(aligned);node->aligned[(size_t)ear]=std::move(aligned);
            }
            node->itdResidual=node->itd-(baseOffset[1]-baseOffset[0]);model->nodes.push_back(std::move(node));
        }
        check(model->nodes.size()>=(allowStereoPair?2u:3u),"Insufficient directional HRTF measurements.");
        result.field=std::move(model);
    }
    catch(const std::exception& e){result.error=e.what();}
    return result;
}

ContinuousHrtfField::Query ContinuousHrtfField::query(double az,double el) const
{
    Query result;
    try
    {
        check(std::isfinite(az)&&std::isfinite(el)&&el>=-90&&el<=90,"Invalid HRTF query direction.");
        const auto direction=unit(az,el);std::vector<double> weights(nodes.size());double sum=0,best=-2;
        for(size_t j=0;j<nodes.size();++j)
        {
            const double d=std::clamp(dot(direction,nodes[j]->direction),-1.,1.);best=std::max(best,d);
            if(d>1-1.e-12){result.response=nodes[j]->direct;result.itdSamples=nodes[j]->itd;result.measuredAnchor=true;return result;}
            weights[j]=1/std::pow(1.e-5+1-d,2);sum+=weights[j];
        }
        result.nearestMeasuredDegrees=std::acos(best)*180/pi;
        const double confidence=std::exp(-std::pow(result.nearestMeasuredDegrees/60.,2));
        for(auto& w:weights)w/=sum;
        std::array<std::pair<Spectrum,double>,2> base{sphere->sample(direction[1]),sphere->sample(-direction[1])};
        double residualItd=0;for(size_t j=0;j<nodes.size();++j)residualItd+=weights[j]*nodes[j]->itdResidual;
        result.itdSamples=base[1].second-base[0].second+confidence*residualItd;
        result.response.direction={"model",std::remainder(az,360.),el,config.referenceDistanceMetres,false};
        for(int ear=0;ear<2;++ear)
        {
            Spectrum spectrum(N);
            for(int k=0;k<=N/2;++k)
            {
                std::complex<double> value{};
                for(size_t j=0;j<nodes.size();++j)value+=weights[j]*(std::complex<double>)nodes[j]->aligned[(size_t)ear][(size_t)k];
                spectrum[(size_t)k]={(float)value.real(),(float)value.imag()};
            }
            hermitian(spectrum);
            result.response.ears[(size_t)ear]=place(spectrum,C-A+(ear==0?-1:1)*result.itdSamples*.5);
        }
    }
    catch(const std::exception& e){result.response={};result.error=e.what();}
    return result;
}

ContinuousHrtfField::Query ContinuousHrtfField::rawBlend(double az,double el) const
{
    Query result;if(!std::isfinite(az)||!std::isfinite(el)||el<-90||el>90){result.error="Invalid baseline direction.";return result;}
    const auto direction=unit(az,el);std::vector<double> weights(nodes.size());double sum=0;
    for(size_t j=0;j<nodes.size();++j){weights[j]=1/std::pow(1.e-5+std::max(0.,1-dot(direction,nodes[j]->direction)),2);sum+=weights[j];}
    result.response.direction={"raw",az,el,config.referenceDistanceMetres,false};
    for(int ear=0;ear<2;++ear){auto& y=result.response.ears[(size_t)ear];y.resize(N);for(size_t j=0;j<nodes.size();++j)for(int n=0;n<N;++n)y[(size_t)n]+=(float)(weights[j]/sum*nodes[j]->direct.ears[(size_t)ear][(size_t)n]);}
    result.itdSamples=itdPeak(result.response);return result;
}
std::vector<StereoBrir> ContinuousHrtfField::measuredDirects() const
{std::vector<StereoBrir> result;for(const auto& node:nodes)result.push_back(node->direct);return result;}
juce::String ContinuousHrtfField::summary() const
{return "Continuous HRTF: sphere-diffraction ITD prior + measured low-band-time-aligned complex interpolation and ITD residuals; "+juce::String((int)nodes.size())+" directions. Binaural alignment uses 300..1500 Hz correlation, 1/16-sample lag grid; fractional placement preserves spectral magnitude. Measured spectral scale is retained for both ears. Full-sphere queries are estimates outside measured coverage; spectral extrapolation is limited by measured coverage (no new pinna/torso information). Direct window "+juce::String(config.directWindowMs,2)+" ms; common centre512 samples. Not callback-safe.\n";}

ContinuousHrtfField::Validation ContinuousHrtfField::leaveOneOut(const std::vector<StereoBrir>& measured,const Settings& settings,const std::function<bool()>& cancel)
{
    Validation result;try {
    const auto all=create(measured,settings,cancel);if(!all){result.error=all.error;return result;}
    const auto targets=all.field->measuredDirects();
    for(size_t held=0;held<measured.size();++held)
    {
        if(measured[held].direction.lowFrequencyEffects)continue;
        checkpoint(cancel);auto train=measured;train.erase(train.begin()+(std::ptrdiff_t)held);
        const auto fit=create(train,settings,cancel,all.field->prior());if(!fit){result.error=fit.error;return result;}
        const auto& point=measured[held].direction;const auto predicted=fit.field->query(point.azimuthDegrees,point.elevationDegrees);
        const auto raw=fit.field->rawBlend(point.azimuthDegrees,point.elevationDegrees);
        if(!predicted||!raw){result.error=predicted.error+raw.error;return result;}
        const auto target=std::find_if(targets.begin(),targets.end(),[&](const auto& h){return h.direction.azimuthDegrees==point.azimuthDegrees&&h.direction.elevationDegrees==point.elevationDegrees;});
        if(target==targets.end()){result.error="Missing held-out target.";return result;}
        result.rows.push_back({point.id,std::abs(itdPeak(predicted.response)-itdPeak(*target)),
            std::abs(itdPeak(raw.response)-itdPeak(*target)),spectralError(predicted.response,*target),spectralError(raw.response,*target)});
    }
    } catch(const std::exception& e){result.rows.clear();result.error=e.what();}
    return result;
}

// Native state v1. All numeric words are JUCE little endian IEEE float/double;
// spectra include ALL N bins and taps include ALL N samples, including signed
// zero. Header: magic[8], version/N/C/A:int32, rate:double, prior/node:int32,
// settings:3 doubles; then 65 {offset:double, spectrum:N complex<float>};
// nodes: UTF8 byte count:int32 + bytes, az/el/distance/rate:double, LFE:int32,
// unit:3 doubles, ITD/residual:2 doubles, direct:2*N floats,
// aligned:2*N complex<float>, omni count:int32 (must be zero).
// Last 32 bytes are SHA256 of every preceding byte, not of source measurements.
namespace
{
constexpr char stateMagic[8] {'S','P','C','F','S','T','A','T'};
constexpr size_t digestBytes = 32;
static_assert(sizeof(float)==4&&sizeof(double)==8&&std::numeric_limits<float>::is_iec559
    &&std::numeric_limits<double>::is_iec559,"Native HRTF state requires IEEE binary32/binary64.");
void stateSettings(const ContinuousHrtfField::Settings& s)
{
    check(std::isfinite(s.earSpacingCm)&&s.earSpacingCm>=10&&s.earSpacingCm<=25
        &&std::isfinite(s.referenceDistanceMetres)&&s.referenceDistanceMetres>s.earSpacingCm*.005
        &&std::isfinite(s.directWindowMs)&&s.directWindowMs>=.5&&s.directWindowMs<=10,
        "Invalid native HRTF settings.");
}
void stateSpectrum(const Spectrum& x)
{
    check(x.size()==N,"Invalid native HRTF spectrum size.");
    for(const auto z:x)check(std::isfinite(z.real())&&std::isfinite(z.imag()),"Nonfinite native HRTF spectrum.");
    check(x[0].imag()==0&&x[N/2].imag()==0,"Invalid native HRTF real-spectrum endpoints.");
    for(int k=1;k<N/2;++k)check(x[(size_t)(N-k)]==std::conj(x[(size_t)k]),"Invalid native HRTF conjugate spectrum.");
}
void stateDirect(const std::vector<float>& x)
{
    check(x.size()==N,"Invalid native HRTF direct size.");
    double power=0;for(float v:x){check(std::isfinite(v),"Nonfinite native HRTF direct.");power+=(double)v*v;}
    check(power>1.e-24,"Empty native HRTF direct energy.");
}
double stateOffset(const std::array<double,priorNodes>& offsets,double cosine)
{
    const double p=std::clamp((cosine+1)*.5*(priorNodes-1),0.,(double)priorNodes-1);
    const int lo=(int)std::floor(p),hi=std::min(lo+1,priorNodes-1);const float f=(float)(p-lo);
    return (1-f)*offsets[(size_t)lo]+f*offsets[(size_t)hi];
}
void stateNode(const StereoBrir& direct,const std::array<double,3>& direction,
               double itd,double residual,const std::array<double,priorNodes>& offsets)
{
    const auto& d=direct.direction;
    check(direct.sampleRate==rate&&!d.lowFrequencyEffects&&direct.omnidirectionalImpulse.empty()
        &&std::isfinite(d.azimuthDegrees)&&std::isfinite(d.elevationDegrees)
        &&d.elevationDegrees>=-90&&d.elevationDegrees<=90&&std::isfinite(d.distanceMetres),
        "Invalid native HRTF anchor metadata.");
    const auto expected=unit(d.azimuthDegrees,d.elevationDegrees);
    for(size_t k=0;k<3;++k)check(std::isfinite(direction[k])&&std::abs(direction[k]-expected[k])<=1.e-12,
        "Invalid native HRTF unit direction.");
    check(std::isfinite(itd)&&std::abs(itd)<96&&itd*16==std::round(itd*16)
        &&std::isfinite(residual)&&std::abs(residual)<=N+96,
        "Invalid native HRTF timing bounds.");
    const double base=stateOffset(offsets,-direction[1])-stateOffset(offsets,direction[1]);
    check(std::abs(residual-(itd-base))<=1.e-10,"Inconsistent native HRTF timing residual.");
}
struct StateWriter
{
    juce::MemoryOutputStream stream;
    const std::function<bool()>& cancel;
    explicit StateWriter(const std::function<bool()>& c):cancel(c) {}
    void room(size_t n)
    {
        check(stream.getDataSize()<=ContinuousHrtfField::maximumStateBytes-digestBytes
            &&n<=ContinuousHrtfField::maximumStateBytes-digestBytes-stream.getDataSize(),"Native HRTF state exceeds size limit.");
    }
    void integer(int v){room(4);check(stream.writeInt(v),"Native HRTF state write failed.");}
    void real(double v){room(8);check(std::isfinite(v),"Nonfinite native HRTF state.");check(stream.writeDouble(v),"Native HRTF state write failed.");}
    void samples(const std::vector<float>& x)
    {
        stateDirect(x);room(N*sizeof(float));
        for(int n=0;n<N;++n){if(n%256==0)checkpoint(cancel);check(stream.writeFloat(x[(size_t)n]),"Native HRTF state write failed.");}
    }
    void spectrum(const Spectrum& x)
    {
        stateSpectrum(x);room(N*2*sizeof(float));
        for(int k=0;k<N;++k){if(k%256==0)checkpoint(cancel);check(stream.writeFloat(x[(size_t)k].real())&&stream.writeFloat(x[(size_t)k].imag()),"Native HRTF state write failed.");}
    }
    void text(const juce::String& id)
    {
        const auto count=id.getNumBytesAsUTF8();
        check(count<=ContinuousHrtfField::maximumDirectionIdBytes,"Native HRTF direction ID exceeds size limit.");
        integer((int)count);room(count);check(stream.write(id.toRawUTF8(),count),"Native HRTF state write failed.");
    }
};
struct StateReader
{
    juce::MemoryInputStream stream;
    const std::function<bool()>& cancel;
    StateReader(const void* data,size_t n,const std::function<bool()>& c):stream(data,n,false),cancel(c) {}
    void need(size_t n){check(stream.getNumBytesRemaining()>=(juce::int64)n,"Truncated native HRTF state.");}
    int integer(){need(4);return stream.readInt();}
    double real(){need(8);const auto v=stream.readDouble();check(std::isfinite(v),"Nonfinite native HRTF state.");return v;}
    std::vector<float> samples()
    {
        need(N*sizeof(float));std::vector<float> x(N);
        for(int n=0;n<N;++n){if(n%256==0)checkpoint(cancel);x[(size_t)n]=stream.readFloat();}
        stateDirect(x);return x;
    }
    Spectrum spectrum()
    {
        need(N*2*sizeof(float));Spectrum x(N);
        for(int k=0;k<N;++k){if(k%256==0)checkpoint(cancel);const float re=stream.readFloat(),im=stream.readFloat();x[(size_t)k]={re,im};}
        stateSpectrum(x);return x;
    }
    juce::String text()
    {
        const int count=integer();check(count>=0&&(size_t)count<=ContinuousHrtfField::maximumDirectionIdBytes,"Invalid native HRTF direction ID size.");need((size_t)count);
        std::vector<char> utf8((size_t)count+1);check(stream.read(utf8.data(),count)==count,"Truncated native HRTF direction ID.");
        check(std::memchr(utf8.data(),0,(size_t)count)==nullptr&&juce::CharPointer_UTF8::isValidString(utf8.data(),count),"Invalid native HRTF direction ID encoding.");
        const auto decoded=juce::String::fromUTF8(utf8.data(),count);
        check(decoded.getNumBytesAsUTF8()==(size_t)count&&std::memcmp(decoded.toRawUTF8(),utf8.data(),(size_t)count)==0,
            "Noncanonical native HRTF direction ID encoding.");
        return decoded;
    }
};
bool storageAdd(size_t& value,size_t amount) noexcept
{if(amount>std::numeric_limits<size_t>::max()-value)return false;value+=amount;return true;}
template<class T> void storageVector(ContinuousHrtfField::StorageOwner& out,const std::vector<T>& v) noexcept
{
    ++out.vectorCount;
    if(v.size()>std::numeric_limits<size_t>::max()/sizeof(T)||v.capacity()>std::numeric_limits<size_t>::max()/sizeof(T)) {out.overflow=true;return;}
    out.overflow|=!storageAdd(out.vectorSizeBytes,v.size()*sizeof(T));
    out.overflow|=!storageAdd(out.vectorCapacityBytes,v.capacity()*sizeof(T));
    out.overflow|=!storageAdd(out.vectorSizeElements,v.size());
    out.overflow|=!storageAdd(out.vectorCapacityElements,v.capacity());
}
}

ContinuousHrtfField::StateSnapshot ContinuousHrtfField::snapshot(const std::function<bool()>& cancel) const
{
    StateSnapshot result;
    try
    {
        checkpoint(cancel);stateSettings(config);
        check(sphere&&sphere->config==config&&nodes.size()>=2&&nodes.size()<=128,"Incomplete native HRTF state.");
        StateWriter out(cancel);check(out.stream.write(stateMagic,sizeof(stateMagic)),"Native HRTF state write failed.");
        for(int v:{stateFormatVersion,N,C,A})out.integer(v);out.real(rate);out.integer(priorNodes);out.integer((int)nodes.size());
        out.real(config.earSpacingCm);out.real(config.referenceDistanceMetres);out.real(config.directWindowMs);
        for(int j=0;j<priorNodes;++j)
        {
            checkpoint(cancel);const auto offset=sphere->earOffset[(size_t)j];
            check(std::isfinite(offset)&&offset>=-C&&offset<=N-1-C&&offset==std::round(offset),"Invalid native HRTF prior offset.");
            out.real(offset);out.spectrum(sphere->body[(size_t)j]);
        }
        for(const auto& node:nodes)
        {
            checkpoint(cancel);check(node!=nullptr,"Missing native HRTF anchor.");
            stateNode(node->direct,node->direction,node->itd,node->itdResidual,sphere->earOffset);
            const auto& d=node->direct.direction;out.text(d.id);out.real(d.azimuthDegrees);out.real(d.elevationDegrees);
            out.real(d.distanceMetres);out.real(node->direct.sampleRate);out.integer(0);
            for(double v:node->direction)out.real(v);out.real(node->itd);out.real(node->itdResidual);
            for(const auto& ear:node->direct.ears)out.samples(ear);
            for(const auto& aligned:node->aligned)out.spectrum(aligned);
            out.integer(0); // create() retains no omni impulse in its direct anchors.
        }
        checkpoint(cancel);const juce::SHA256 digest(out.stream.getData(),out.stream.getDataSize());
        const auto raw=digest.getRawData();check(out.stream.write(raw.getData(),raw.getSize()),"Native HRTF checksum write failed.");
        check(out.stream.getDataSize()<=maximumStateBytes,"Native HRTF state exceeds size limit.");
        checkpoint(cancel);result.bytes=out.stream.getMemoryBlock();result.stateSha256=digest.toHexString();checkpoint(cancel);
    }
    catch(const std::exception& e){result.bytes.reset();result.stateSha256.clear();result.error=e.what();}
    return result;
}

ContinuousHrtfField::Build ContinuousHrtfField::restoreSnapshot(const juce::MemoryBlock& bytes,const std::function<bool()>& cancel)
{
    Build result;
    try
    {
        checkpoint(cancel);check(bytes.getSize()>=64+digestBytes&&bytes.getSize()<=maximumStateBytes,"Invalid native HRTF state size.");
        const size_t bodySize=bytes.getSize()-digestBytes;const auto digest=juce::SHA256(bytes.getData(),bodySize).getRawData();
        check(std::memcmp(digest.getData(),(const char*)bytes.getData()+bodySize,digestBytes)==0,"Native HRTF checksum mismatch.");
        checkpoint(cancel);StateReader in(bytes.getData(),bodySize,cancel);char magic[sizeof(stateMagic)]{};in.need(sizeof(magic));
        check(in.stream.read(magic,(int)sizeof(magic))==(int)sizeof(magic)&&std::memcmp(magic,stateMagic,sizeof(magic))==0,"Invalid native HRTF state magic.");
        check(in.integer()==stateFormatVersion,"Unsupported native HRTF state version.");
        check(in.integer()==N&&in.integer()==C&&in.integer()==A&&in.real()==rate&&in.integer()==priorNodes,"Native HRTF state dimensions mismatch.");
        const int count=in.integer();check(count>=2&&count<=128,"Invalid native HRTF anchor count.");
        Settings settings;settings.earSpacingCm=in.real();settings.referenceDistanceMetres=in.real();settings.directWindowMs=in.real();stateSettings(settings);
        auto model=std::make_shared<ContinuousHrtfField>();model->config=settings;
        auto prior=std::make_shared<Prior>();prior->config=settings;
        for(int j=0;j<priorNodes;++j)
        {
            checkpoint(cancel);const double offset=in.real();
            check(offset>=-C&&offset<=N-1-C&&offset==std::round(offset),"Invalid native HRTF prior offset.");
            prior->earOffset[(size_t)j]=offset;prior->body[(size_t)j]=in.spectrum();
        }
        model->sphere=prior;model->nodes.reserve((size_t)count);
        for(int j=0;j<count;++j)
        {
            checkpoint(cancel);auto node=std::make_shared<Node>();auto& d=node->direct.direction;
            d.id=in.text();d.azimuthDegrees=in.real();d.elevationDegrees=in.real();d.distanceMetres=in.real();node->direct.sampleRate=in.real();
            check(in.integer()==0,"LFE anchor forbidden in native HRTF state.");
            for(auto& v:node->direction)v=in.real();node->itd=in.real();node->itdResidual=in.real();
            stateNode(node->direct,node->direction,node->itd,node->itdResidual,prior->earOffset);
            for(const auto& other:model->nodes)check(dot(node->direction,other->direction)<1-1.e-10,"Duplicate native HRTF anchor.");
            for(auto& ear:node->direct.ears)ear=in.samples();
            for(auto& aligned:node->aligned)aligned=in.spectrum();
            check(in.integer()==0,"Unexpected native HRTF omni payload.");
            model->nodes.push_back(std::move(node));
        }
        check(in.stream.getNumBytesRemaining()==0,"Trailing native HRTF state payload.");
        checkpoint(cancel);result.field=std::move(model);
    }
    catch(const std::exception& e){result.error=e.what();}
    return result;
}

bool ContinuousHrtfField::StorageOwner::accountedBytes(size_t& output) const noexcept
{
    size_t total=objectBytes;if(overflow||!storageAdd(total,vectorCapacityBytes))return false;
    output=total;return true;
}
bool ContinuousHrtfField::RetainedStorage::accountedBytes(size_t& output) const noexcept
{
    if(nodeCount>measuredNodes.size())return false;
    size_t total=0,part=0;
    if(!field.accountedBytes(part)||!storageAdd(total,part)||!sharedPrior.accountedBytes(part)||!storageAdd(total,part))return false;
    for(size_t j=0;j<nodeCount;++j)if(!measuredNodes[j].accountedBytes(part)||!storageAdd(total,part))return false;
    output=total;return true;
}
ContinuousHrtfField::RetainedStorage ContinuousHrtfField::retainedStorage() const noexcept
{
    RetainedStorage out;out.field.identity=this;out.field.objectBytes=sizeof(*this);
    out.field.unknown=allocatorMetadata|sharedPointerControlBlock;storageVector(out.field,nodes);
    if(sphere)
    {
        out.sharedPrior.identity=sphere.get();out.sharedPrior.objectBytes=sizeof(Prior);
        out.sharedPrior.unknown=allocatorMetadata|sharedPointerControlBlock;
        for(const auto& body:sphere->body)storageVector(out.sharedPrior,body);
    }
    out.nodeCount=std::min(nodes.size(),out.measuredNodes.size());
    if(nodes.size()>out.measuredNodes.size())out.field.overflow=true;
    for(size_t j=0;j<out.nodeCount;++j)if(const auto& node=nodes[j])
    {
        auto& owner=out.measuredNodes[j];owner.identity=node.get();owner.objectBytes=sizeof(Node);
        owner.unknown=allocatorMetadata|sharedPointerControlBlock|stringBackingCapacity;
        for(const auto& ear:node->direct.ears)storageVector(owner,ear);
        for(const auto& aligned:node->aligned)storageVector(owner,aligned);
        storageVector(owner,node->direct.omnidirectionalImpulse);
    }
    return out;
}
}
