#include "TemporalEarlyAdapter.h"
#include "FftPlanCache.h"
#include <juce_dsp/juce_dsp.h>
#include <algorithm>
#include <cfenv>
#include <cmath>
#include <complex>
#include <cstdint>
#include <cstring>
#include <limits>
#include <map>
#include <set>
#include <stdexcept>

#if defined(__FAST_MATH__) || defined(_M_FP_FAST)
#error TemporalEarlyAdapter requires precise IEEE arithmetic
#endif

namespace xtc::spatial
{
namespace
{
constexpr std::size_t maximumCoefficients=16u*1024u*1024u;
constexpr int maximumSamples=131072,sigmaSamples=48,tailSamples=384,gridStep=24;
void require(bool ok,const char* why){if(!ok)throw std::runtime_error(why);}
void check(const std::function<bool()>& cancel)
{if(cancel&&cancel())throw std::runtime_error("Temporal Early adapter cancelled.");}
bool finite(const RoomVector& v)
{return std::all_of(v.begin(),v.end(),[](double x){return std::isfinite(x);});}
void environment()
{
    static_assert(std::numeric_limits<double>::is_iec559&&std::numeric_limits<float>::is_iec559);
    static_assert(sizeof(float)==4&&sizeof(double)==8);
    require(std::fegetround()==FE_TONEAREST,"Temporal envelope requires round-to-nearest arithmetic.");
}
double up(double x)
{
    require(std::isfinite(x)&&x>=0,"Temporal envelope arithmetic overflow.");
    if(x==0)return 0;
    const double y=std::nextafter(x,std::numeric_limits<double>::infinity());
    require(std::isfinite(y),"Temporal envelope outward overflow.");return y;
}
double down(double x){return x>0?std::nextafter(x,0.):0.;}
double addUpper(double a,double b){return a==0?b:b==0?a:up(a+b);}
double multiplyUpper(double a,double b){return a==0||b==0?0:up(a*b);}
// Decode the immutable Float32 magnitude without a DAZ-sensitive float cast.
// Even the least positive Float32 subnormal is a normal Float64 value.
double magnitude(float sample)
{
    std::uint32_t bits=0;std::memcpy(&bits,&sample,sizeof(bits));bits&=0x7fffffffu;
    const unsigned exponent=bits>>23,mantissa=bits&0x7fffffu;
    require(exponent!=255,"Non-finite temporal Early coefficient.");
    return exponent?std::ldexp((double)(mantissa|0x800000u),(int)exponent-150)
                   :std::ldexp((double)mantissa,-149);
}
// e^x >= sum(k=0..128) x^k/k!. Every operation in that positive partial
// sum is rounded DOWN, so its upward reciprocal bounds e^-x without exp().
// x is also rounded down from the exact integer squared-distance ratio.
double gaussianUpper(int distance)
{
    if(distance==0)return 1;
    const double x=down((double)(distance*distance)/(2*sigmaSamples*sigmaSamples));
    double term=1,sum=1;
    for(int k=1;k<=128;++k)
    {
        term=down(down(term*x)/k);
        if(term<1e-200)break; // Omitting positive terms preserves the lower bound.
        sum=down(sum+term);
    }
    return up(1/sum);
}
double betweenGridUpper(int gap)
{
    if(gap==0)return 1;
    const double x=up((double)(gap*gap)/(8*sigmaSamples*sigmaSamples));
    double term=1,sum=1;
    for(int k=1;k<=16;++k){term=up(multiplyUpper(term,x)/k);sum=addUpper(sum,term);}
    const double next=up(multiplyUpper(term,x)/17);
    const double ratio=up(x/18),denominator=down(1-ratio);
    require(denominator>0,"Invalid Gaussian remainder bound.");
    return addUpper(sum,up(next/denominator));
}
void validatePath(const RoomPath& p)
{
    require(finite(p.image)&&finite(p.surfacePoint)&&std::isfinite(p.distance)&&p.distance>0
        &&std::isfinite(p.excessSeconds)&&p.excessSeconds>=0&&p.excessSeconds<=1,
        "Invalid inherited temporal path geometry.");
    for(double x:p.bands)require(std::isfinite(x)&&x>=0&&x<=8,"Invalid inherited Early band.");
    for(double x:p.lateBands)require(std::isfinite(x)&&x>=0&&x<=8,"Invalid reserved Late band.");
}
TemporalEarlyPathDiagnostic diagnostic(const RoomPath& p)
{
    TemporalEarlyPathDiagnostic d;d.surface=p.surface;d.patchIndex=p.diffusionMode;
    d.temporal=p.diffuse;d.legacyDelaySamples=p.excessSeconds*48000;
    d.geometricOnsetSamples=d.legacyDelaySamples;d.rawBands=p.lateBands;d.inheritedBands=p.bands;return d;
}
std::vector<float> convolveComplete(const std::vector<float>& a,const std::vector<float>& b,
    std::size_t budget,const std::function<bool()>& cancel)
{
    require(!a.empty()&&!b.empty(),"Empty temporal convolution input.");
    const auto length=a.size()+b.size()-1;
    require(length<=maximumSamples&&length<=budget,"Temporal coefficient capacity exceeded.");
    check(cancel);
    if(b.size()==1&&b[0]==1)return a; // Exact zero-spread material/guard identity.
    int order=0,n=1;while((std::size_t)n<length){n*=2;++order;}
    using Z=std::complex<float>;const FftPlanCache::Lease fftPlan(order);const auto& fft=fftPlan.fft();
    std::vector<Z> x((std::size_t)n),y((std::size_t)n),z((std::size_t)n);
    std::size_t firstA=a.size(),firstB=b.size();
    for(std::size_t i=0;i<a.size();++i){if(i%1024==0)check(cancel);if(magnitude(a[i])>0)firstA=std::min(firstA,i);x[i]=a[i];}
    for(std::size_t i=0;i<b.size();++i){if(i%1024==0)check(cancel);if(magnitude(b[i])>0)firstB=std::min(firstB,i);y[i]=b[i];}
    check(cancel);fft.perform(x.data(),z.data(),false);check(cancel);fft.perform(y.data(),x.data(),false);
    for(int i=0;i<n;++i){if(i%1024==0)check(cancel);z[(std::size_t)i]*=x[(std::size_t)i];}
    check(cancel);fft.perform(z.data(),y.data(),true);check(cancel);
    std::vector<float> result(length);
    if(firstA==a.size()||firstB==b.size())return result;
    for(std::size_t i=firstA+firstB;i<length;++i)
    {if(i%1024==0)check(cancel);result[i]=y[i].real();(void)magnitude(result[i]);}
    return result;
}
void accumulate(std::vector<double>& envelope,const PreparedRoomPath& p,const std::function<bool()>& cancel)
{
    require(p.offset>=0&&!p.taps.empty()&&(std::size_t)p.offset+p.taps.size()<=maximumSamples,
        "Invalid complete temporal envelope support.");
    envelope.resize(std::max(envelope.size(),(std::size_t)p.offset+p.taps.size()));
    for(std::size_t n=0;n<p.taps.size();++n)
    {if(n%1024==0)check(cancel);auto& value=envelope[(std::size_t)p.offset+n];value=addUpper(value,magnitude(p.taps[n]));}
}
}

TemporalEarlyEnvelopeBound boundTemporalEarlyEnvelope(const std::vector<double>& envelope,const std::function<bool()>& cancel)
{
    environment();require(envelope.size()<=maximumSamples,"Temporal envelope support exceeds capacity.");
    TemporalEarlyEnvelopeBound result;result.supportSamples=(int)envelope.size();
    check(cancel);std::size_t first=envelope.size(),last=0;
    for(std::size_t n=0;n<envelope.size();++n)
    {
        if(n%1024==0)check(cancel);const double x=envelope[n];
        std::uint64_t bits=0;std::memcpy(&bits,&x,sizeof(bits));
        require((bits>>63)==0&&((bits>>52)&0x7ff)!=0x7ff
            &&(bits==0||(x>=std::ldexp(1.,-149)&&((bits>>52)&0x7ff)!=0)),
            "Envelope masses must be zero or finite nonnegative Float32-sized masses.");
        result.massUpper=addUpper(result.massUpper,x);if(x>0){first=std::min(first,n);last=n;}
    }
    if(result.massUpper==0)return result;
    std::array<double,tailSamples+1> weights{};
    for(int d=0;d<=tailSamples;++d){if(d%32==0)check(cancel);weights[(std::size_t)d]=gaussianUpper(d);}
    result.omittedTailUpper=multiplyUpper(result.massUpper,weights.back());
    const auto evaluate=[&](std::size_t at)
    {
        check(cancel);double sum=0;
        const auto begin=at>tailSamples?std::max(first,at-tailSamples):first;
        const auto end=std::min(last,at+tailSamples);
        for(auto n=begin;n<=end;++n)
        {const auto d=n>at?n-at:at-n;sum=addUpper(sum,multiplyUpper(envelope[n],weights[d]));}
        ++result.gridEvaluations;result.maximum=std::max(result.maximum,addUpper(sum,result.omittedTailUpper));
    };
    for(auto at=first;at<=last;at+=gridStep)evaluate(at);
    if((last-first)%gridStep!=0)evaluate(last);
    result.betweenGridFactor=betweenGridUpper((int)std::min<std::size_t>(gridStep,last-first));
    result.maximum=multiplyUpper(result.maximum,result.betweenGridFactor);return result;
}

CompiledTemporalEarlyPath prepareTemporalEarlyPath(const RoomPath& p,const EarlyTemporalPatch& patch,
    PerceptualEarlyCompiler& material,double cutoff,double allpass,int cap,std::size_t budget,const std::function<bool()>& cancel)
{
    environment();validatePath(p);require(p.diffuse&&p.diffusionMode>=0&&p.diffusionMode<8,
        "Temporal path requires one existing diffuse patch.");
    require(cap>=1&&cap<=maximumSamples&&budget>=1&&budget<=maximumCoefficients,"Invalid temporal path capacity.");
    require(std::isfinite(cutoff)&&cutoff>=500&&cutoff<=20000&&std::isfinite(allpass)&&std::abs(allpass)<=.8,
        "Invalid temporal path material settings.");
    check(cancel);CompiledTemporalEarlyPath out;out.image=p.image;out.diagnostic=diagnostic(p);
    out.diagnostic.geometricOnsetSamples=patch.minimumExcessSamples;out.diagnostic.conditionalPower=patch.power;
    out.diagnostic.hasTemporalMeasure=std::isfinite(patch.power)&&patch.power>0;
    require(std::isfinite(patch.minimumExcessSamples)&&patch.minimumExcessSamples>=0
        &&patch.minimumExcessSamples<maximumSamples&&std::isfinite(patch.power)&&patch.power>=0,
        "Invalid temporal onset or conditional mass.");
    if(std::all_of(p.bands.begin(),p.bands.end(),[](double x){return x==0;}))
    {out.kernel.taps={0};out.diagnostic.exactZero=true;return out;}
    require(std::isfinite(patch.power)&&patch.power>0,"Positive inherited gain has no conditional temporal mass.");
    auto local=p;local.diffusionMode=-1;local.excessSeconds=patch.minimumExcessSamples/48000;
    // Existing compiler owns near-integer snapping and the exact129tap guard.
    auto base=material.prepare(local,cutoff,allpass);check(cancel);
    const auto plan=fitTemporalDiffusionPlan(patch,48000,cap,(int)base.taps.size()-1,cancel);
    out.diagnostic.plan=plan;
    const auto apc=compileTemporalDiffusionKernel(plan,cancel);
    const auto length=base.taps.size()+apc.taps.size()-1;
    require(base.offset>=0&&(std::size_t)base.offset+length<=(std::size_t)cap&&length<=budget,
        "Complete material/APC/guard exceeds support or coefficient budget.");
    out.kernel.offset=base.offset;out.kernel.taps=convolveComplete(base.taps,apc.taps,budget,cancel);
    auto& d=out.diagnostic;d.meanSpreadSamples=apc.meanSpreadSamples;d.varianceSamples2=apc.varianceSamples2;
    d.p05Samples=apc.p05Samples;d.p95Samples=apc.p95Samples;d.meanMismatchSamples=apc.meanMismatchSamples;
    d.varianceMismatchSamples2=apc.varianceMismatchSamples2;d.apcL1Allowance=apc.totalL1Allowance;
    check(cancel);return out;
}

CompiledTemporalEarly compileTemporalEarlyAdapter(const PerceptualRoomPaths& legacy,
    const RoomVector& source,const RoomVector& receiver,const PerceptualRoomSettings& settings,
    double cutoff,double allpass,int cap,const std::function<bool()>& cancel)
{
    CompiledTemporalEarly result;result.stage="input";
    try
    {
        environment();check(cancel);
        require((bool)legacy&&legacy.algorithm==3&&validPerceptualRoom(settings)&&finite(source)&&finite(receiver)
            &&!legacy.paths.empty()&&legacy.paths.size()<=256&&cap>=1&&cap<=maximumSamples,
            "Invalid temporal adapter input/legacy path count/support.");
        require(std::isfinite(cutoff)&&cutoff>=500&&cutoff<=20000&&std::isfinite(allpass)&&std::abs(allpass)<=.8,
            "Invalid temporal material settings.");
        double distance2=0;for(std::size_t k=0;k<3;++k)distance2+=(source[k]-receiver[k])*(source[k]-receiver[k]);
        const double distance=std::sqrt(distance2);
        require(distance>=.5&&distance<=50&&std::abs(distance-legacy.directDistance)<=1e-12*distance,
            "Legacy room and temporal source geometry differ.");
        require(std::isfinite(legacy.earlyAttenuationDb)&&legacy.earlyAttenuationDb<=0,"Invalid inherited cluster attenuation.");
        result.oldClusterAttenuationDb=legacy.earlyAttenuationDb;result.ceiling=std::pow(10.,settings.earlyCeilingDb/20.);
        const auto surfaces=perceptualRoomSurfaces(settings);std::map<int,std::size_t> surfaceIndex;
        for(std::size_t i=0;i<surfaces.size();++i)require(surfaceIndex.emplace(surfaces[i].identity,i).second,"Duplicate surface identity.");
        std::set<std::pair<int,int>> keys;
        for(const auto& p:legacy.paths)
        {
            validatePath(p);require(surfaceIndex.count(p.surface)!=0,"Inherited path surface missing.");
            require(p.diffuse?(p.diffusionMode>=0&&p.diffusionMode<8):p.diffusionMode==-1,"Invalid inherited diffusion mode.");
            require(keys.emplace(p.surface,p.diffuse?p.diffusionMode:-1).second,"Duplicate inherited surface/patch path.");
        }
        std::vector<CompiledTemporalEarlyPath> pending(legacy.paths.size());
        result.diagnostics.resize(legacy.paths.size());
        for(std::size_t i=0;i<legacy.paths.size();++i){result.diagnostics[i]=diagnostic(legacy.paths[i]);result.diagnostics[i].originalPathIndex=(int)i;}
        PerceptualEarlyCompiler material;std::size_t coefficients=0;
        std::vector<double> specular,diffuse;
        // Surface-at-a-time transport bounds raw scratch; original entry order
        // and final envelope accumulation order are nevertheless retained.
        for(const auto& surface:surfaces)
        {
            result.failedSurface=surface.identity;result.failedPathIndex=-1;check(cancel);bool needed=false;
            for(const auto& p:legacy.paths)if(p.surface==surface.identity&&p.diffuse)
                needed=needed||std::any_of(p.bands.begin(),p.bands.end(),[](double x){return x!=0;});
            EarlyTemporalTransport transport;
            if(needed){result.stage="transport";transport=integrateEarlyTemporalTransport(surface,source,receiver,settings,48000,cap,256,PerceptualBeamLawV1::legacy,cancel);}
            for(std::size_t i=0;i<legacy.paths.size();++i)
            {
                const auto& p=legacy.paths[i];if(p.surface!=surface.identity)continue;
                result.failedPathIndex=(int)i;check(cancel);result.stage="path";
                auto& entry=pending[i];auto& info=result.diagnostics[i];
                if(p.diffuse)
                {
                    const auto& patch=transport.patches[(std::size_t)p.diffusionMode];
                    info.geometricOnsetSamples=patch.minimumExcessSamples;info.conditionalPower=patch.power;
                    info.hasTemporalMeasure=patch.power>0;
                    entry=prepareTemporalEarlyPath(p,patch,material,cutoff,allpass,cap,maximumCoefficients-coefficients,cancel);
                }
                else
                {
                    // Specular uses the original compiler and original path EXACTLY.
                    require(maximumCoefficients-coefficients>=1152,"Specular coefficient capacity unavailable.");
                    entry.image=p.image;entry.diagnostic=info;entry.kernel=material.prepare(p,cutoff,allpass);
                    require(entry.kernel.offset>=0&&(std::size_t)entry.kernel.offset+entry.kernel.taps.size()<=(std::size_t)cap,
                        "Complete specular support exceeds selected support.");
                }
                entry.diagnostic.originalPathIndex=(int)i;info=entry.diagnostic;
                coefficients+=entry.kernel.taps.size();require(coefficients<=maximumCoefficients,"Temporal retained coefficient capacity exceeded.");
                result.roomEndExclusive=std::max(result.roomEndExclusive,entry.kernel.offset+(int)entry.kernel.taps.size());
            }
        }
        result.failedSurface=-1;result.failedPathIndex=-1;result.stage="envelope";
        for(const auto& entry:pending)accumulate(entry.diagnostic.temporal?diffuse:specular,entry.kernel,cancel);
        result.specularBound=boundTemporalEarlyEnvelope(specular,cancel);
        result.diffuseBound=boundTemporalEarlyEnvelope(diffuse,cancel);
        result.finalBound=addUpper(result.specularBound.maximum,result.diffuseBound.maximum);
        result.stage="ceiling";
        require(result.specularBound.maximum<=result.ceiling,"Fixed specular complete-FIR envelope exceeds Early ceiling; no gain change permitted.");
        require(result.finalBound<=result.ceiling,"Complete-FIR temporal envelope exceeds Early ceiling; reject-only policy, no attenuation permitted.");
        check(cancel);result.retainedCoefficientBytes=coefficients*sizeof(float);result.entries=std::move(pending);result.stage="accepted";
    }
    catch(const std::exception& e){result.error=e.what();result.entries.clear();result.retainedCoefficientBytes=0;}
    return result;
}
}
