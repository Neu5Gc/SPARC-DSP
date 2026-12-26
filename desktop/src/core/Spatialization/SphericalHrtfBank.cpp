#include "SphericalHrtfBank.h"
#include "FftPlanCache.h"
#include "CausalTrackingHrtf.h"
#include <juce_cryptography/juce_cryptography.h>
#include <cmath>
#include <mutex>
#include <cstring>
#include <stdexcept>

namespace xtc::spatial
{
namespace
{
constexpr double pi=juce::MathConstants<double>::pi;
std::mutex learnedCacheMutex;
struct CachedBank{std::weak_ptr<const SphericalHrtfBank> bank;std::weak_ptr<const LearnedHrtfModel> model;std::uint64_t used=0;};
std::array<CachedBank,8> learnedCache;std::uint64_t cacheClock=0;
// A temporary archive verification must not evict the only weak index for an
// otherwise-live bank. These bounded weak entries retain NO extra HRIR data.
std::shared_ptr<const SphericalHrtfBank> cachedBank(const juce::String& hash,SphericalHrtfBank::Interpolation wanted=SphericalHrtfBank::Interpolation::learnedNative)
{
    const std::lock_guard<std::mutex> lock(learnedCacheMutex);std::shared_ptr<const SphericalHrtfBank> result;CachedBank* selected=nullptr;
    for(auto& entry:learnedCache)if(auto bank=entry.bank.lock();bank&&bank->learnedFingerprint()==hash&&bank->interpolation()==wanted&&(!selected||entry.used>selected->used))
    {result=std::move(bank);selected=&entry;}
    if(selected)selected->used=++cacheClock;return result;
}
std::shared_ptr<const SphericalHrtfBank> cachedBank(const std::shared_ptr<const LearnedHrtfModel>& model,SphericalHrtfBank::Interpolation wanted=SphericalHrtfBank::Interpolation::learnedNative)
{
    const std::lock_guard<std::mutex> lock(learnedCacheMutex);std::shared_ptr<const SphericalHrtfBank> result;CachedBank* selected=nullptr;
    // Loaded models are immutable. A live weak identity cannot be confused with
    // a recycled address and avoids rehashing the complete raw/model payload.
    for(auto& entry:learnedCache)if(entry.model.lock()==model)
        if(auto bank=entry.bank.lock();bank&&bank->interpolation()==wanted&&(!selected||entry.used>selected->used)){result=std::move(bank);selected=&entry;}
    if(selected)selected->used=++cacheClock;return result;
}
void rememberBank(const std::shared_ptr<const SphericalHrtfBank>& bank,const std::shared_ptr<const LearnedHrtfModel>& model={})
{
    const std::lock_guard<std::mutex> lock(learnedCacheMutex);CachedBank* selected=&learnedCache.front();
    for(auto& entry:learnedCache)
    {if(auto previous=entry.bank.lock();previous==bank){if(model)entry.model=model;entry.used=++cacheClock;return;}
        if(entry.bank.expired()){selected=&entry;break;}if(entry.used<selected->used)selected=&entry;}
    selected->bank=bank;selected->model=model;selected->used=++cacheClock;
}
}
ListenerRotation ListenerRotation::operator*(const ListenerRotation& b)const noexcept
{return {w*b.w-x*b.x-y*b.y-z*b.z,w*b.x+x*b.w+y*b.z-z*b.y,w*b.y-x*b.z+y*b.w+z*b.x,w*b.z+x*b.y-y*b.x+z*b.w};}
ListenerRotation ListenerRotation::fromDegrees(double yaw,double pitch,double roll)noexcept
{
    const double a=yaw*pi/360,b=-pitch*pi/360,c=roll*pi/360;
    return ListenerRotation{std::cos(a),0,0,std::sin(a)}*ListenerRotation{std::cos(b),0,std::sin(b),0}*ListenerRotation{std::cos(c),std::sin(c),0,0};
}
bool ListenerRotation::valid()const noexcept
{const double n=w*w+x*x+y*y+z*z;return std::isfinite(n)&&std::abs(n-1)<1.e-6;}
std::array<double,3> ListenerRotation::apply(std::array<double,3> v)const noexcept
{
    const auto q=(*this)*ListenerRotation{0,v[0],v[1],v[2]}*inverse();return {q.x,q.y,q.z};
}
SphericalHrtfBank::Build SphericalHrtfBank::create(const ContinuousHrtfField& field,const std::function<bool()>& cancel)
{
    Build result;auto bank=std::make_shared<SphericalHrtfBank>();bank->nodes.reserve(2522);
    for(int r=0;r<37;++r)
    {
        bank->row[(size_t)r]=(int)bank->nodes.size();
        for(int a=0;a<(r==0||r==36?1:72);++a)
        {
            if(cancel&&cancel()){result.error="HRTF bank generation superseded.";return result;}
            auto q=field.query(-180+a*5,-90+r*5);if(!q){result.error=q.error;return result;}
            bank->nodes.push_back(std::move(q));
        }
    }
    if(!bank->prepareAligned(cancel)){result.error="HRTF bank generation superseded.";return result;}
    result.bank=std::move(bank);return result;
}
SphericalHrtfBank::Build SphericalHrtfBank::create(std::shared_ptr<const LearnedHrtfModel> model,const std::function<bool()>& cancel)
{return createForInterpolation(std::move(model),Interpolation::learnedNative,cancel);}
SphericalHrtfBank::Build SphericalHrtfBank::createForInterpolation(std::shared_ptr<const LearnedHrtfModel> model,Interpolation interpolation,const std::function<bool()>& cancel)
{
    Build result;
    if(interpolation!=Interpolation::learnedNative&&interpolation!=Interpolation::calibratedMinimumPhase)
    {result.error="Unsupported learned HRTF interpolation policy.";return result;}
    if(interpolation==Interpolation::calibratedMinimumPhase&&(!model||model->support()!=8192))
    {result.error="Calibrated minimum-phase tracking requires qualified 8192-sample input.";return result;}
    if(interpolation==Interpolation::calibratedMinimumPhase&&cancel&&cancel())
    {result.error="Minimum-phase HRTF preparation superseded.";return result;}
    if(!model||model->sampleRate()!=48000||model->metadata().referenceSample!=512
        ||model->support()<2048||model->support()>16384||model->anchorCount()<3)
    {result.error="Learned HRTF model has unsupported rate/reference/support or too few anchors.";return result;}
    // Reserve 24 MiB of the existing 192 MiB Scene budget for the live decoder
    // and room paths. No response is shortened to make an oversized model fit.
    const int step=model->support()<=4096?5:10,columns=360/step,rows=180/step+1;
    const size_t directions=(size_t)(rows-2)*columns+2;
    const size_t estimate=directions*(2u*(size_t)model->support()*sizeof(float)+2u*((size_t)model->support()/2+1)*sizeof(std::complex<float>));
    if(estimate>168u*1024u*1024u){result.error="Full-support learned HRTF grid exceeds the existing Scene memory budget; model is not truncated.";return result;}
    if(auto previous=cachedBank(model,interpolation)){result.bank=std::move(previous);return result;}
    const auto& raw=model->encodedBytes();const auto hash=juce::SHA256(raw.data(),raw.size()).toHexString();
    if(auto previous=cachedBank(hash,interpolation)){rememberBank(previous,model);result.bank=std::move(previous);return result;}
    auto bank=std::make_shared<SphericalHrtfBank>();bank->policy=interpolation;bank->fftCount=model->support();bank->gridStep=step;bank->learnedHash=hash;bank->nodes.reserve(directions);
    const auto convert=[](LearnedHrtfModel::Response response,double az,double el)
    {
        ContinuousHrtfField::Query q;q.response.direction={"learned",az,el,1,false};q.response.ears=std::move(response.ears);
        q.itdSamples=response.renderedItdSamples;q.measuredAnchor=response.measuredAnchor;q.nearestMeasuredDegrees=response.nearestMeasuredDegrees;q.error=response.error;return q;
    };
    // Private non-audible recipe, selected for EVERY explicit policy3 source.
    // prepareMinimumPhase remains the sole FFT/fidelity/final-filter admission.
    const auto convertSource=[](LearnedHrtfModel::PhaseReplacementSource source,double az,double el)
    {
        ContinuousHrtfField::Query q;q.response.direction={"learned",az,el,1,false};q.response.ears=std::move(source.timeBacking);
        q.itdSamples=source.sourceItdSamples;q.measuredAnchor=source.measuredAnchor;q.nearestMeasuredDegrees=source.nearestMeasuredDegrees;q.error=source.error;return q;
    };
    for(size_t i=0;i<model->anchorCount();++i)
    {
        const auto v=model->anchorDirection(i);
        if(interpolation==Interpolation::calibratedMinimumPhase)
        {
            const double az=std::atan2(v[1],v[0])*180/pi,el=std::asin(std::clamp(v[2],-1.,1.))*180/pi;
            auto q=convertSource(model->sourceDirectionForPhaseReplacement(v),az,el);
            if(!q){result.error="Invalid minimum-phase anchor source: "+q.error;return result;}
            bank->anchors.push_back(std::move(q));
        }
        else bank->anchors.push_back(convert(model->anchor(i),std::atan2(v[1],v[0])*180/pi,std::asin(std::clamp(v[2],-1.,1.))*180/pi));
    }
    for(int r=0;r<rows;++r)
    {
        bank->row[(size_t)r]=(int)bank->nodes.size();
        for(int a=0;a<(r==0||r==rows-1?1:columns);++a)
        {
            if(cancel&&cancel()){result.error="Learned HRTF grid generation superseded.";return result;}
            auto q=interpolation==Interpolation::calibratedMinimumPhase
                ?convertSource(model->sourceForPhaseReplacement(-180+a*step,-90+r*step),-180+a*step,-90+r*step)
                :convert(model->query(-180+a*step,-90+r*step),-180+a*step,-90+r*step);
            if(!q){result.error="Learned HRTF grid failed at "+juce::String(-180+a*step)+", "+juce::String(-90+r*step)+": "+q.error;return result;}
            bank->nodes.push_back(std::move(q));
        }
    }
    if(interpolation==Interpolation::calibratedMinimumPhase)
    {if(!bank->prepareMinimumPhase(cancel,result.error))return result;}
    else if(!bank->prepareAligned(cancel)){result.error="Learned HRTF grid generation superseded.";return result;}
    rememberBank(bank,model);
    // Only prepared float coefficients remain in the runtime; expensive model,
    // raw recordings and GCC iterations are not retained on the pose worker.
    result.bank=std::move(bank);return result;
}
juce::String SphericalHrtfBank::description()const
{
    if(policy==Interpolation::calibratedMinimumPhase)return "Modelled minimum-phase tracking: "+juce::String((int)nodes.size())+" full 8192-sample directions, calibrated low-band ITD; original measured excess phase intentionally changes. Original waveform backing is retained for storage. Requires a prepared control-worker context.\n";
    if(isLearned())return "Learned HRTF: "+juce::String((int)anchors.size())+" exact measured anchors; baked "+juce::String((int)nodes.size())+"-direction "+juce::String(gridStep)+"-degree grid, full "+juce::String(support())+"-sample direct filters; reference512. Phase-aligned grid interpolation is an angular approximation; neural/GCC evaluation runs only at preparation.\n";
    return "Baked 5-degree HRTF bank: 2522 directions, 2048-sample direct filters.\n";
}
size_t SphericalHrtfBank::bytes()const noexcept
{
    size_t total=nodes.capacity()*sizeof(ContinuousHrtfField::Query)+aligned.capacity()*sizeof(AlignedPair);
    if(policy==Interpolation::calibratedMinimumPhase)total+=sizeof(*this);
    total+=logMagnitude.capacity()*sizeof(MagnitudePair)+anchorMagnitudeDelta.capacity()*sizeof(MagnitudePair);
    for(const auto& pair:logMagnitude)for(const auto& x:pair)total+=x.capacity()*sizeof(double);
    for(const auto& pair:anchorMagnitudeDelta)for(const auto& x:pair)total+=x.capacity()*sizeof(double);
    total+=(minimumNodeUnits.capacity()+minimumAnchorUnits.capacity())*sizeof(std::array<double,3>);
    for(const auto& node:nodes)for(const auto& h:node.response.ears)total+=h.capacity()*sizeof(float);
    total+=anchors.capacity()*sizeof(ContinuousHrtfField::Query);for(const auto& node:anchors)for(const auto& h:node.response.ears)total+=h.capacity()*sizeof(float);
    for(const auto& pair:aligned)for(const auto& h:pair)total+=h.capacity()*sizeof(std::complex<float>);
    total+=anchorDelta.capacity()*sizeof(AlignedPair)+anchorItdDelta.capacity()*sizeof(double);
    for(const auto& pair:anchorDelta)for(const auto& h:pair)total+=h.capacity()*sizeof(std::complex<float>);
    total+=packedNodes.capacity()*sizeof(juce::MemoryBlock);for(const auto& block:packedNodes)total+=block.getSize();
    return total;
}
namespace
{
std::array<std::vector<float>,2> unpackTime(const juce::MemoryBlock& packed,int samples)
{
    const size_t count=2u*(size_t)samples,bytes=count*sizeof(float);std::vector<unsigned char> shuffled(bytes);
    juce::MemoryInputStream input(packed,false);juce::GZIPDecompressorInputStream unzip(input);
    unsigned char extra=0;
    if(unzip.read(shuffled.data(),(int)bytes)!=(int)bytes||unzip.read(&extra,1)!=0)
        throw std::runtime_error("Invalid lossless HRTF time backing.");
    std::array<std::vector<float>,2> ears;
    for(int ear=0;ear<2;++ear)
    {ears[(size_t)ear].resize((size_t)samples);auto* raw=reinterpret_cast<unsigned char*>(ears[(size_t)ear].data());
        for(size_t n=0;n<(size_t)samples;++n)for(size_t b=0;b<sizeof(float);++b)raw[n*sizeof(float)+b]=shuffled[b*count+(size_t)ear*samples+n];}
    return ears;
}
}
SphericalHrtfBank::Ears SphericalHrtfBank::nodeEars(size_t index)const
{
    if(index<packedNodes.size()&&packedNodes[index].getSize())return unpackTime(packedNodes[index],fftCount);
    return nodes[index].response.ears;
}
bool SphericalHrtfBank::packNodes(const std::function<bool()>& cancel)
{
    const size_t count=2u*(size_t)fftCount,bytes=count*sizeof(float);std::vector<unsigned char> shuffled(bytes);
    packedNodes.resize(nodes.size());
    for(size_t index=0;index<nodes.size();++index)
    {
        if(cancel&&cancel())return false;
        const auto& ears=nodes[index].response.ears;
        for(int ear=0;ear<2;++ear)
        {const auto* raw=reinterpret_cast<const unsigned char*>(ears[(size_t)ear].data());
            for(size_t n=0;n<(size_t)fftCount;++n)for(size_t b=0;b<sizeof(float);++b)shuffled[b*count+(size_t)ear*fftCount+n]=raw[n*sizeof(float)+b];}
        juce::MemoryOutputStream output;
        {juce::GZIPCompressorOutputStream zip(output,1);if(!zip.write(shuffled.data(),bytes))throw std::runtime_error("Cannot pack HRTF time backing.");zip.flush();}
        if(output.getDataSize()>=bytes)continue; // incompressible nodes keep original floats
        juce::MemoryBlock packed(output.getData(),output.getDataSize());const auto decoded=unpackTime(packed,fftCount);
        for(int ear=0;ear<2;++ear)if(std::memcmp(decoded[(size_t)ear].data(),ears[(size_t)ear].data(),(size_t)fftCount*sizeof(float))!=0)
            throw std::runtime_error("Lossless HRTF packing changed coefficient bits.");
        packedNodes[index]=std::move(packed);
        for(auto& response:nodes[index].response.ears)std::vector<float>().swap(response);
    }
    return true;
}
namespace
{
constexpr int trackingSamples=8192,trackingBins=4097;
using TrackingUnit=std::array<double,3>;
TrackingUnit trackingUnit(double az,double el)
{az=std::remainder(az,360.)*pi/180;el*=pi/180;return {std::cos(az)*std::cos(el),std::sin(az)*std::cos(el),std::sin(el)};}
double trackingWeight(const TrackingUnit& a,const TrackingUnit& b)
{
    double minus=0,plus=0;for(int k=0;k<3;++k){minus+=(a[k]-b[k])*(a[k]-b[k]);plus+=(a[k]+b[k])*(a[k]+b[k]);}
    const double angle=2*std::atan2(std::sqrt(minus),std::sqrt(plus))*180/pi,d2=angle*angle;
    return 100./std::max(1e-20,d2)*std::exp(-d2/100.);
}
// Preparation-only double FFT. Source coefficients remain their original floats.
// float FFT null roundoff must not define the new minimum-phase log spectrum.
struct TrackingPreparationFft
{
    using Z=std::complex<double>;
    std::array<Z,trackingSamples> data{};
    std::array<Z,trackingSamples/2> phase{};
    std::array<unsigned,trackingSamples> reverse{};
    TrackingPreparationFft()
    {
        for(int k=0;k<trackingSamples/2;++k)phase[k]=std::polar(1.,-2*pi*k/trackingSamples);
        for(unsigned k=0;k<trackingSamples;++k){unsigned a=k,r=0;for(int b=0;b<13;++b){r=2*r+(a&1);a>>=1;}reverse[k]=r;}
    }
    bool logarithm(const std::vector<float>& input,std::vector<double>& output)
    {
        if(input.size()!=trackingSamples)return false;double energy=0;
        for(int k=0;k<trackingSamples;++k){const double x=input[k];if(!std::isfinite(x))return false;energy+=x*x;data[k]=x;}
        if(!std::isfinite(energy)||energy<=1e-25)return false;
        for(int k=0;k<trackingSamples;++k)if((unsigned)k<reverse[k])std::swap(data[k],data[reverse[k]]);
        for(int width=2;width<=trackingSamples;width*=2)for(int first=0;first<trackingSamples;first+=width)for(int k=0;k<width/2;++k)
        {const auto a=data[first+k],b=data[first+k+width/2]*phase[k*(trackingSamples/width)];data[first+k]=a+b;data[first+k+width/2]=a-b;}
        output.resize(trackingBins);
        for(int k=0;k<trackingBins;++k){const double x=std::log(std::max(1e-20,std::abs(data[k])));if(!std::isfinite(x)||x< -800||x>80)return false;output[k]=x;}
        return true;
    }
};
}
bool SphericalHrtfBank::minimumPhaseControls(double az,double el,std::span<double> left,std::span<double> right,double& target,bool corrected)const
{
    if(policy!=Interpolation::calibratedMinimumPhase||fftCount!=trackingSamples||gridStep!=10
        ||nodes.size()!=614||logMagnitude.size()!=nodes.size()||left.size()!=trackingBins||right.size()!=trackingBins
        ||!std::isfinite(az)||!std::isfinite(el)||std::abs(el)>90)return false;
    if(corrected&&(anchorMagnitudeDelta.size()!=anchors.size()||anchorItdDelta.size()!=anchors.size()
        ||minimumNodeUnits.size()!=nodes.size()||minimumAnchorUnits.size()!=anchors.size()))return false;
    const double a=(std::remainder(az,360.)+180)/10,r=(el+90)/10;
    const int a0=((int)std::floor(a)+36)%36,a1=(a0+1)%36,r0=std::min(18,(int)std::floor(r)),r1=std::min(18,r0+1);
    const double af=a-std::floor(a),rf=r-r0;
    const auto index=[&](int rr,int aa){return row[(size_t)rr]+(rr==0||rr==18?0:aa);};
    const std::array<int,4> indices{index(r0,a0),index(r0,a1),index(r1,a0),index(r1,a1)};
    const std::array<double,4> weights{(1-af)*(1-rf),af*(1-rf),(1-af)*rf,af*rf};
    std::array<double,32> aw{};target=0;
    for(int j=0;j<4;++j)target+=weights[j]*nodes[(size_t)indices[j]].itdSamples;
    if(corrected)
    {
        const auto u=trackingUnit(az,el);double denominator=1;
        for(const auto& v:minimumNodeUnits)denominator+=trackingWeight(u,v);
        for(size_t j=0;j<anchors.size();++j){aw[j]=trackingWeight(u,minimumAnchorUnits[j]);denominator+=aw[j];}
        for(size_t j=0;j<anchors.size();++j){aw[j]/=denominator;target+=aw[j]*anchorItdDelta[j];}
    }
    const std::array<std::span<double>,2> output{left,right};
    // One expression for every point: no finite anchor-radius or grid dispatch.
    for(int ear=0;ear<2;++ear)for(int k=0;k<trackingBins;++k)
    {
        double value=0;for(int j=0;j<4;++j)value+=weights[j]*logMagnitude[(size_t)indices[j]][ear][k];
        if(corrected)for(size_t j=0;j<anchors.size();++j)value+=aw[j]*anchorMagnitudeDelta[j][ear][k];
        if(!std::isfinite(value)||value< -800||value>80)return false;output[ear][k]=value;
    }
    return std::isfinite(target)&&std::abs(target)<=96;
}
bool SphericalHrtfBank::prepareMinimumPhase(const std::function<bool()>& cancel,juce::String& error)
{
    const auto stop=[&]{if(cancel&&cancel()){error="Minimum-phase HRTF preparation superseded.";return true;}return false;};
    if(fftCount!=trackingSamples||gridStep!=10||nodes.size()!=614||anchors.size()<3||anchors.size()>32)
    {error="Calibrated minimum-phase tracking requires a qualified 8192-sample learned bank.";return false;}
    auto fft=std::make_unique<TrackingPreparationFft>();std::vector<MagnitudePair> anchorMagnitude(anchors.size());
    logMagnitude.resize(nodes.size());minimumNodeUnits.resize(nodes.size());minimumAnchorUnits.resize(anchors.size());
    for(size_t j=0;j<nodes.size();++j)
    {
        if(stop())return false;const auto& q=nodes[j];
        if(!std::isfinite(q.itdSamples)||std::abs(q.itdSamples)>96){error="Minimum-phase source ITD exceeds the qualified +/-96-sample range.";return false;}
        minimumNodeUnits[j]=trackingUnit(q.response.direction.azimuthDegrees,q.response.direction.elevationDegrees);
        const auto ears=nodeEars(j);for(int e=0;e<2;++e)if(!fft->logarithm(ears[e],logMagnitude[j][e]))
        {error="Invalid minimum-phase source energy or magnitude.";return false;}
    }
    for(size_t j=0;j<anchors.size();++j)
    {
        if(stop())return false;const auto& q=anchors[j];
        if(!std::isfinite(q.itdSamples)||std::abs(q.itdSamples)>96){error="Minimum-phase anchor ITD exceeds the qualified +/-96-sample range.";return false;}
        minimumAnchorUnits[j]=trackingUnit(q.response.direction.azimuthDegrees,q.response.direction.elevationDegrees);
        for(int e=0;e<2;++e)if(!fft->logarithm(q.response.ears[e],anchorMagnitude[j][e]))
        {error="Invalid minimum-phase anchor energy or magnitude.";return false;}
    }
    anchorMagnitudeDelta.resize(anchors.size());anchorItdDelta.resize(anchors.size());
    std::array<std::array<double,trackingBins>,2> lm{};
    for(size_t j=0;j<anchors.size();++j)
    {
        if(stop())return false;double t=0;const auto& q=anchors[j];
        if(!minimumPhaseControls(q.response.direction.azimuthDegrees,q.response.direction.elevationDegrees,lm[0],lm[1],t,false))
        {error="Invalid minimum-phase base controls.";return false;}
        anchorItdDelta[j]=q.itdSamples-t;
        for(int e=0;e<2;++e){auto& d=anchorMagnitudeDelta[j][e];d.resize(trackingBins);for(int k=0;k<trackingBins;++k)d[k]=anchorMagnitude[j][e][k]-lm[e][k];}
    }
    const auto fidelity=[&](const auto& q,const MagnitudePair& source)
    {
        if(stop())return false;double t=0;
        if(!minimumPhaseControls(q.response.direction.azimuthDegrees,q.response.direction.elevationDegrees,lm[0],lm[1],t)||std::abs(t-q.itdSamples)>=.125)
        {error="Source timing is incompatible with the continuous minimum-phase field.";return false;}
        for(int e=0;e<2;++e)for(int k=0;k<trackingBins;++k)if(std::abs(lm[e][k]-source[e][k])*20/std::log(10.)>=1e-5)
        {error="Source grid and anchors conflict with the continuous minimum-phase field; input rejected without canonicalisation.";return false;}
        return true;
    };
    // Qualify the ENTIRE source before generating any output filter.
    for(size_t j=0;j<nodes.size();++j)if(!fidelity(nodes[j],logMagnitude[j]))return false;
    for(size_t j=0;j<anchors.size();++j)if(!fidelity(anchors[j],anchorMagnitude[j]))return false;
    auto worker=std::make_unique<CausalTrackingHrtf>();auto output=std::make_unique<std::array<std::array<double,trackingSamples>,2>>();
    const auto render=[&](double az,double el)
    {
        if(stop())return false;double t=0;
        if(!minimumPhaseControls(az,el,lm[0],lm[1],t)||worker->render<double>(lm[0],lm[1],t,(*output)[0],(*output)[1])!=CausalTrackingHrtf::Error::none)
        {error="Minimum-phase source synthesis failed the qualified timing/support contract.";return false;}return true;
    };
    for(const auto* group:{&nodes,&anchors})for(const auto& q:*group)if(!render(q.response.direction.azimuthDegrees,q.response.direction.elevationDegrees))return false;
    auto reference=std::make_unique<std::array<std::array<double,trackingSamples>,2>>();
    for(double e:{-90.,90.})
    {
        if(!render(0,e))return false;*reference=*output;
        for(double a:{-179.9,-45.3,111.7})
        {
            if(!render(a,e))return false;
            for(int ear=0;ear<2;++ear)for(int k=0;k<trackingSamples;++k)if(std::abs((*reference)[ear][k]-(*output)[ear][k])>=1e-6)
            {error="Minimum-phase input has incompatible physical-pole responses.";return false;}
        }
    }
    // aligned/anchorDelta stay empty for policy3. Retain original lossless waves.
    if(!packNodes(cancel)){error="Minimum-phase HRTF preparation superseded.";return false;}return true;
}
ContinuousHrtfField::Query SphericalHrtfBank::query(double az,double el,CausalTrackingHrtf& worker)const
{
    if(policy!=Interpolation::calibratedMinimumPhase)return query(az,el);
    ContinuousHrtfField::Query result;std::array<std::array<double,trackingBins>,2> lm{};
    if(!minimumPhaseControls(az,el,lm[0],lm[1],result.itdSamples))
    {result.error="Invalid minimum-phase direction, magnitude or qualified timing.";return result;}
    result.response.direction={"modelled minimum-phase",std::remainder(az,360.),el,1,false};
    for(auto& ear:result.response.ears)ear.resize(trackingSamples);
    const auto status=worker.render<float>(lm[0],lm[1],result.itdSamples,result.response.ears[0],result.response.ears[1]);
    if(status!=CausalTrackingHrtf::Error::none)
    {result.response.ears={};result.error="Minimum-phase synthesis rejected this direction by its support/timing contract; no fallback.";return result;}
    result.measuredAnchor=false; // Original waveform excess phase intentionally changes.
    const auto u=trackingUnit(az,el);double angle=180;
    for(const auto& v:minimumAnchorUnits){double m=0,p=0;for(int k=0;k<3;++k){m+=(u[k]-v[k])*(u[k]-v[k]);p+=(u[k]+v[k])*(u[k]+v[k]);}angle=std::min(angle,2*std::atan2(std::sqrt(m),std::sqrt(p))*180/pi);}
    result.nearestMeasuredDegrees=angle;return result;
}
ContinuousHrtfField::Query SphericalHrtfBank::queryWorld(double az,double el,const ListenerRotation& head,CausalTrackingHrtf& worker)const
{
    if(policy!=Interpolation::calibratedMinimumPhase)return queryWorld(az,el,head);
    if(!head.valid()){ContinuousHrtfField::Query bad;bad.error="Invalid listener quaternion.";return bad;}
    const double a=az*pi/180,e=el*pi/180;const auto v=head.inverse().apply({std::cos(a)*std::cos(e),std::sin(a)*std::cos(e),std::sin(e)});
    return query(std::atan2(v[1],v[0])*180/pi,std::asin(std::clamp(v[2],-1.,1.))*180/pi,worker);
}
bool SphericalHrtfBank::prepareAligned(const std::function<bool()>& cancel)
{
    if(policy==Interpolation::legacyLinear)return true;
    const int nfft=fftCount;using Z=std::complex<float>;
    const FftPlanCache::Lease fftPlan((int)std::log2(nfft));const auto& fft=fftPlan.fft();std::vector<Z> time(nfft),spectrum(nfft);
    aligned.resize(nodes.size());
    for(size_t j=0;j<nodes.size();++j)
    {
        if(cancel&&cancel())return false;
        for(int ear=0;ear<2;++ear)
        {
            for(int n=0;n<nfft;++n)time[(size_t)n]=nodes[j].response.ears[(size_t)ear][(size_t)n];
            fft.perform(time.data(),spectrum.data(),false);
            const double offset=(ear==0?-.5:.5)*nodes[j].itdSamples;
            const auto step=std::polar(1.,2*pi*offset/nfft);std::complex<double> phase{1,0};
            auto& body=aligned[j][(size_t)ear];body.resize(nfft/2+1);
            for(int k=0;k<=nfft/2;++k,phase*=step)body[(size_t)k]=spectrum[(size_t)k]*(Z)phase;
        }
    }
    anchorDelta.resize(anchors.size());anchorItdDelta.resize(anchors.size());
    for(size_t j=0;j<anchors.size();++j)
    {
        if(cancel&&cancel())return false;
        const auto& anchor=anchors[j];const auto base=queryImpl(anchor.response.direction.azimuthDegrees,anchor.response.direction.elevationDegrees,false);
        if(!base)return false;anchorItdDelta[j]=anchor.itdSamples-base.itdSamples;
        for(int ear=0;ear<2;++ear)
        {
            auto& delta=anchorDelta[j][(size_t)ear];delta.assign((size_t)nfft/2+1,{});
            for(int which=0;which<2;++which)
            {
                const auto& q=which==0?anchor:base;for(int n=0;n<nfft;++n)time[(size_t)n]=q.response.ears[(size_t)ear][(size_t)n];
                fft.perform(time.data(),spectrum.data(),false);
                const auto step=std::polar(1.,2*pi*(ear==0?-.5:.5)*q.itdSamples/nfft);std::complex<double> phase{1,0};
                for(int k=0;k<=nfft/2;++k,phase*=step)delta[(size_t)k]+=(which==0?1.f:-1.f)*spectrum[(size_t)k]*(std::complex<float>)phase;
            }
        }
    }
    return packNodes(cancel);
}
ContinuousHrtfField::Query SphericalHrtfBank::query(double az,double el)const
{return queryImpl(az,el,true);}
ContinuousHrtfField::Query SphericalHrtfBank::queryImpl(double az,double el,bool correctAnchors)const
{
    ContinuousHrtfField::Query result;
    if(policy==Interpolation::calibratedMinimumPhase){result.error="Minimum-phase tracking requires a caller-owned prepared worker context.";return result;}
    if(!std::isfinite(az)||!std::isfinite(el)||el<-90||el>90||nodes.empty()){result.error="Invalid spherical HRTF bank query.";return result;}
    if(correctAnchors)for(const auto& anchor:anchors)
        if(std::abs(std::remainder(az-anchor.response.direction.azimuthDegrees,360.))<1e-7
            &&std::abs(el-anchor.response.direction.elevationDegrees)<1e-7)return anchor;
    const int columns=360/gridStep,lastRow=180/gridStep;
    const double a=(std::remainder(az,360.)+180)/gridStep;
    const int a0=((int)std::floor(a)+columns)%columns,a1=(a0+1)%columns;
    const double af=a-std::floor(a),r=(el+90)/gridStep;
    const int r0=std::min(lastRow,(int)std::floor(r)),r1=std::min(lastRow,r0+1);const double rf=r-r0;
    const auto index=[&](int rr,int aa){return row[(size_t)rr]+(rr==0||rr==lastRow?0:aa);};
    const std::array<int,4> indices{index(r0,a0),index(r0,a1),index(r1,a0),index(r1,a1)};
    const std::array<double,4> weights{(1-rf)*(1-af),(1-rf)*af,rf*(1-af),rf*af};
    for(int j=0;j<4;++j)result.itdSamples+=weights[(size_t)j]*nodes[(size_t)indices[(size_t)j]].itdSamples;
    std::array<double,32> anchorWeights{};
    const bool exactGrid=std::any_of(weights.begin(),weights.end(),[](double w){return w==1;});
    if(correctAnchors&&!anchors.empty()&&!exactGrid)
    {
        const auto unit=[](double a,double e){a*=pi/180;e*=pi/180;return std::array<double,3>{std::cos(a)*std::cos(e),std::sin(a)*std::cos(e),std::sin(e)};};
        const auto u=unit(az,el);
        const auto weight=[&](const auto& q)
        {
            const auto v=unit(q.response.direction.azimuthDegrees,q.response.direction.elevationDegrees);
            const double angle=std::acos(std::clamp(u[0]*v[0]+u[1]*v[1]+u[2]*v[2],-1.,1.))*180/pi;
            const double d2=angle*angle,scale=(double)gridStep*gridStep;
            return scale/std::max(1e-20,d2)*std::exp(-d2/scale);
        };
        double denominator=1;
        for(int j=0;j<4;++j)denominator+=weight(nodes[(size_t)indices[(size_t)j]]);
        for(size_t j=0;j<anchors.size();++j){anchorWeights[j]=weight(anchors[j]);denominator+=anchorWeights[j];}
        for(size_t j=0;j<anchors.size();++j){anchorWeights[j]/=denominator;result.itdSamples+=anchorWeights[j]*anchorItdDelta[j];}
    }
    result.response.direction={"bank",std::remainder(az,360.),el,1,false};
    if(policy!=Interpolation::legacyLinear)
    {
        if(exactGrid)for(int j=0;j<4;++j)if(weights[(size_t)j]==1)
        {result.response.ears=nodeEars((size_t)indices[(size_t)j]);return result;}
        // Control worker only. Immutable aligned spectra avoid repeating eight
        // forward transforms per arrival. Only query-local inverse FFT scratch
        // is mutable; concurrent pose workers cannot race on FFT state.
        // A unit phase delay has no fraction-dependent magnitude attenuation.
        const int nfft=fftCount;
        using Z=std::complex<float>;
        const FftPlanCache::Lease fftPlan((int)std::log2(nfft));const auto& fft=fftPlan.fft();
        std::vector<Z> sum(nfft),output(nfft);
        for(int ear=0;ear<2;++ear)
        {
            std::fill(sum.begin(),sum.end(),Z{});
            for(int j=0;j<4;++j)if(weights[(size_t)j]>0)
            {
                const auto& node=nodes[(size_t)indices[(size_t)j]];
                // Preserve the exact stored grid, including archive coefficients.
                if(weights[(size_t)j]==1){result.response.ears[(size_t)ear]=node.response.ears[(size_t)ear];break;}
                const auto& body=aligned[(size_t)indices[(size_t)j]][(size_t)ear];
                for(int k=0;k<=nfft/2;++k)sum[(size_t)k]+=(float)weights[(size_t)j]*body[(size_t)k];
            }
            if(!result.response.ears[(size_t)ear].empty())continue;
            // Smooth residuals approach each measured anchor, including anchors
            // between coarse grid rows. Zero residual at grid nodes preserves
            // the baked coefficients and prevents a one-point dispatch jump.
            for(size_t j=0;j<anchors.size();++j)if(anchorWeights[j]>1e-12)
                for(int k=0;k<=nfft/2;++k)sum[(size_t)k]+=(float)anchorWeights[j]*anchorDelta[j][(size_t)ear][(size_t)k];
            const auto step=std::polar(1.,-2*pi*(ear==0?-.5:.5)*result.itdSamples/nfft);std::complex<double> phase{1,0};
            for(int k=0;k<=nfft/2;++k,phase*=step)sum[(size_t)k]*=(Z)phase;
            sum[0].imag(0);sum[nfft/2].imag(0);
            for(int k=1;k<nfft/2;++k)sum[(size_t)(nfft-k)]=std::conj(sum[(size_t)k]);
            fft.perform(sum.data(),output.data(),true);
            auto& h=result.response.ears[(size_t)ear];h.resize(nfft);
            for(int n=0;n<nfft;++n)h[(size_t)n]=output[(size_t)n].real();
        }
        return result;
    }
    for(int ear=0;ear<2;++ear)
    {
        auto& output=result.response.ears[(size_t)ear];output.resize(ContinuousHrtfField::fftSize);
        for(int j=0;j<4;++j)if(weights[(size_t)j]>0)
        {
            const auto& node=nodes[(size_t)indices[(size_t)j]];
            const double shift=(ear==0?-.5:.5)*(result.itdSamples-node.itdSamples);
            for(int n=0;n<(int)output.size();++n)
            {
                const double at=n-shift;const int lo=(int)std::floor(at);const double f=at-lo;
                double value=0;const auto& input=node.response.ears[(size_t)ear];
                if(lo>=0&&lo<(int)input.size())value+=(1-f)*input[(size_t)lo];
                if(lo+1>=0&&lo+1<(int)input.size())value+=f*input[(size_t)(lo+1)];
                output[(size_t)n]+=(float)(weights[(size_t)j]*value);
            }
        }
    }
    return result;
}
ContinuousHrtfField::Query SphericalHrtfBank::queryWorld(double az,double el,const ListenerRotation& head)const
{
    if(!head.valid()){ContinuousHrtfField::Query bad;bad.error="Invalid listener quaternion.";return bad;}
    const double a=az*pi/180,e=el*pi/180;
    const auto v=head.inverse().apply({std::cos(a)*std::cos(e),std::sin(a)*std::cos(e),std::sin(e)});
    return query(std::atan2(v[1],v[0])*180/pi,std::asin(std::clamp(v[2],-1.,1.))*180/pi);
}
bool SphericalHrtfBank::write(juce::OutputStream& out)const
{
    if(isLearned())
    {
        if(nodes.size()!=(size_t)((180/gridStep-1)*(360/gridStep)+2)||anchors.size()<3||anchors.size()>32||learnedHash.length()!=64
            ||!out.writeInt(policy==Interpolation::calibratedMinimumPhase?-3:-2)||!out.writeInt(fftCount)||!out.writeInt(gridStep)||!out.writeInt((int)nodes.size())
            ||!out.write(learnedHash.toRawUTF8(),64)||!out.writeInt((int)anchors.size()))return false;
        const auto writeResponse=[&](const auto& q,const auto& ears)
        {
            if(!out.writeDouble(q.itdSamples))return false;
            for(const auto& ear:ears){if(ear.size()!=(size_t)fftCount)return false;for(float x:ear)if(!std::isfinite(x)||!out.writeFloat(x))return false;}return true;
        };
        for(size_t j=0;j<nodes.size();++j)if(!writeResponse(nodes[j],nodeEars(j)))return false;
        for(const auto& q:anchors)if(!out.writeDouble(q.response.direction.azimuthDegrees)||!out.writeDouble(q.response.direction.elevationDegrees)||!writeResponse(q,q.response.ears))return false;
        return true;
    }
    if(nodes.size()!=2522||!out.writeInt(2522))return false;
    for(size_t j=0;j<nodes.size();++j)
    {
        const auto& node=nodes[j];
        if(!out.writeDouble(node.itdSamples))return false;
        for(const auto& ear:nodeEars(j)){if(ear.size()!=ContinuousHrtfField::fftSize)return false;for(float x:ear)if(!out.writeFloat(x))return false;}
    }
    return true;
}
SphericalHrtfBank::Build SphericalHrtfBank::read(juce::InputStream& in,Interpolation policy)
{
    Build result;
    if(policy==Interpolation::learnedNative||policy==Interpolation::calibratedMinimumPhase)
    {
        if(in.getTotalLength()-in.getPosition()<84||in.readInt()!=(policy==Interpolation::calibratedMinimumPhase?-3:-2)){result.error="Invalid learned HRTF grid tag.";return result;}
        const int support=in.readInt(),step=in.readInt(),count=in.readInt();char hash[65]{};
        if((policy==Interpolation::calibratedMinimumPhase&&support!=8192)||(support!=2048&&support!=4096&&support!=8192&&support!=16384)||step!=(support<=4096?5:10)
            ||count!=(180/step-1)*(360/step)+2||in.read(hash,64)!=64){result.error="Invalid learned HRTF grid dimensions.";return result;}
        const int anchors=in.readInt();const juce::String fingerprint(hash);
        const juce::int64 remaining=(juce::int64)count*(8+2ll*support*4)+(juce::int64)anchors*(24+2ll*support*4);
        if(anchors<3||anchors>32||fingerprint.length()!=64||!fingerprint.containsOnly("0123456789abcdef")||remaining>in.getTotalLength()-in.getPosition())
        {result.error="Invalid learned HRTF grid fingerprint/size.";return result;}
        auto bank=std::make_shared<SphericalHrtfBank>();bank->policy=policy;bank->fftCount=support;bank->gridStep=step;bank->learnedHash=fingerprint;bank->nodes.reserve((size_t)count);bank->anchors.reserve((size_t)anchors);
        const auto readResponse=[&](ContinuousHrtfField::Query& q)
        {
            q.itdSamples=in.readDouble();if(!std::isfinite(q.itdSamples)||std::abs(q.itdSamples)>(policy==Interpolation::calibratedMinimumPhase?96:192))return false;
            for(auto& ear:q.response.ears){ear.resize((size_t)support);for(float& x:ear){x=in.readFloat();if(!std::isfinite(x))return false;}}return true;
        };
        for(int r=0;r<180/step+1;++r)
        {
            bank->row[(size_t)r]=(int)bank->nodes.size();
            for(int a=0;a<(r==0||r==180/step?1:360/step);++a)
            {ContinuousHrtfField::Query q;q.response.direction={"learned-grid",-180.+a*step,-90.+r*step,1,false};if(!readResponse(q)){result.error="Invalid learned HRIR coefficient/ITD.";return result;}bank->nodes.push_back(std::move(q));}
        }
        for(int a=0;a<anchors;++a)
        {
            ContinuousHrtfField::Query q;q.response.direction={"measured",in.readDouble(),in.readDouble(),1,false};q.measuredAnchor=true;
            if(!std::isfinite(q.response.direction.azimuthDegrees)||!std::isfinite(q.response.direction.elevationDegrees)||std::abs(q.response.direction.elevationDegrees)>90||!readResponse(q))
            {result.error="Invalid measured HRIR anchor.";return result;}bank->anchors.push_back(std::move(q));
        }
        if(policy==Interpolation::calibratedMinimumPhase)
        {if(!bank->prepareMinimumPhase({},result.error))return result;}
        else if(!bank->prepareAligned()){result.error="Learned HRTF grid preparation failed.";return result;}
        rememberBank(bank);
        result.bank=std::move(bank);return result;
    }
    if(policy!=Interpolation::legacyLinear&&policy!=Interpolation::phaseAligned){result.error="Unknown HRTF interpolation policy.";return result;}
    if(in.getTotalLength()-in.getPosition()<serializedBytes||in.readInt()!=2522){result.error="Truncated or invalid HRTF grid bank.";return result;}
    auto bank=std::make_shared<SphericalHrtfBank>();bank->policy=policy;bank->nodes.reserve(2522);
    for(int r=0;r<37;++r)
    {
        bank->row[(size_t)r]=(int)bank->nodes.size();
        for(int a=0;a<(r==0||r==36?1:72);++a)
        {
            ContinuousHrtfField::Query q;q.itdSamples=in.readDouble();q.response.direction={"bank",-180.+a*5,-90.+r*5,1,false};
            if(!std::isfinite(q.itdSamples)||std::abs(q.itdSamples)>192){result.error="Invalid HRTF grid ITD.";return result;}
            for(auto& ear:q.response.ears)
            {
                ear.resize(ContinuousHrtfField::fftSize);
                for(float& x:ear){x=in.readFloat();if(!std::isfinite(x)){result.error="Nonfinite HRTF grid coefficient.";return result;}}
            }
            bank->nodes.push_back(std::move(q));
        }
    }
    bank->prepareAligned();result.bank=std::move(bank);return result;
}
}
