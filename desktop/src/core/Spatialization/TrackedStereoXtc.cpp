#include "TrackedStereoXtc.h"
#include "DirectionalField.h"
#include "FftPlanCache.h"
#include "Math/PreparedWorkerFft.h"
#include <chrono>
#include <cmath>
#include <map>
#include <optional>
#include <utility>

namespace xtc::spatial
{
namespace
{
constexpr double rate=48000, pi=juce::MathConstants<double>::pi;
void check(bool condition,const char* message){if(!condition)throw std::runtime_error(message);}
std::array<double,3> vectorFor(double az,double el,double distance)
{az*=pi/180;el*=pi/180;return {distance*std::cos(az)*std::cos(el),distance*std::sin(az)*std::cos(el),distance*std::sin(el)};}
double length(const std::array<double,3>& v){return std::sqrt(v[0]*v[0]+v[1]*v[1]+v[2]*v[2]);}
// One pose worker owns these buffers. The two ears share the path spectrum; no
// buffer survives the job or occupies realtime callback storage. JUCE plans come
// from the worker thread's own FftPlanCache.
class PoseConvolution
{
    using Z=std::complex<float>;
    struct Workspace
    {
        Workspace(int order,bool fast):input((size_t)1<<order),kernel(input.size()),spectrum(input.size()),output(input.size())
        {if(fast)prepared=std::make_unique<detail::PreparedWorkerFft>(order);else original.emplace(order);}
        void perform(const Z* in,Z* out,bool inverse,int support)
        {if(prepared)prepared->perform(in,out,inverse,support);else original->perform(in,out,inverse);}
        std::unique_ptr<detail::PreparedWorkerFft> prepared;
        std::optional<FftPlanCache::Lease> original;
        std::vector<Z> input,kernel,spectrum,output;
    };
    std::map<int,std::unique_ptr<Workspace>> plans;
    bool fast=false;
public:
    explicit PoseConvolution(bool prepared):fast(prepared){}
    std::array<std::vector<float>,2> stereo(const std::vector<float>& kernel,const std::array<std::vector<float>,2>& ears)
    {
        if(kernel.size()==1){auto result=ears;for(auto& ear:result)for(auto& x:ear)x*=kernel[0];return result;}
        const auto full=kernel.size()+std::max(ears[0].size(),ears[1].size())-1;
        int order=0;size_t count=1;while(count<full){count*=2;++order;}
        auto& plan=plans[order];if(!plan)plan=std::make_unique<Workspace>(order,fast);auto& w=*plan;
        std::fill(w.input.begin(),w.input.end(),Z{});for(size_t n=0;n<kernel.size();++n)w.input[n]=kernel[n];
        w.perform(w.input.data(),w.kernel.data(),false,(int)kernel.size());
        std::array<std::vector<float>,2> result;
        for(int ear=0;ear<2;++ear)
        {
            std::fill(w.input.begin(),w.input.end(),Z{});for(size_t n=0;n<ears[(size_t)ear].size();++n)w.input[n]=ears[(size_t)ear][n];
            w.perform(w.input.data(),w.spectrum.data(),false,(int)ears[(size_t)ear].size());
            for(size_t n=0;n<count;++n)w.spectrum[n]*=w.kernel[n];
            auto& out=result[(size_t)ear];out.resize(kernel.size()+ears[(size_t)ear].size()-1);
            w.perform(w.spectrum.data(),w.output.data(),true,(int)out.size());
            for(size_t n=0;n<out.size();++n)out[n]=w.output[n].real();
        }
        return result;
    }
};
std::vector<float> fractionalKernel(double fraction)
{
    std::vector<float> delay(129);double sum=0;
    for(int n=0;n<129;++n)
    {const double x=n-64-fraction;const double window=.42-.5*std::cos(2*pi*n/128)+.08*std::cos(4*pi*n/128);
        const double value=(std::abs(x)<1.e-12?1.:std::sin(pi*x)/(pi*x))*window;delay[(size_t)n]=(float)value;sum+=value;}
    for(auto& x:delay)x=(float)(x/sum);return delay;
}
std::vector<float> convolution(const std::vector<float>& a,const std::vector<float>& b)
{
    if(a.size()==1){auto r=b;for(auto& x:r)x*=a[0];return r;}
    int n=1,order=0;const auto full=a.size()+b.size()-1;
    while((size_t)n<full){n*=2;++order;}
    using Z=std::complex<float>;const FftPlanCache::Lease fftPlan(order);const auto& fft=fftPlan.fft();
    std::vector<Z> x((size_t)n),y((size_t)n),z((size_t)n);
    for(size_t i=0;i<a.size();++i)x[i]=a[i];for(size_t i=0;i<b.size();++i)y[i]=b[i];
    fft.perform(x.data(),z.data(),false);fft.perform(y.data(),x.data(),false);
    for(int k=0;k<n;++k)z[(size_t)k]*=x[(size_t)k];fft.perform(z.data(),y.data(),true);
    std::vector<float> r(full);for(size_t i=0;i<full;++i)r[i]=y[i].real();return r;
}
void addResponse(std::vector<float>& out,const std::vector<float>& h,double offset,double gain)
{
    check(std::isfinite(offset)&&offset>=0&&std::isfinite(gain),"Invalid positional path delay or gain.");
    if(std::abs(offset-std::round(offset))<1.e-9)offset=std::round(offset);
    const auto integer=(size_t)std::floor(offset);const double fraction=offset-integer;
    if(fraction<1.e-9)
    {if(out.size()<integer+h.size())out.resize(integer+h.size());for(size_t n=0;n<h.size();++n)out[integer+n]+=(float)(gain*h[n]);return;}
    // Explicit 129-tap Blackman-windowed sinc. Linear two-tap interpolation
    // would modulate high-frequency magnitude as the listener moves.
    check(integer>=64,"Fractional propagation lacks its prepared causal guard.");
    const auto shifted=convolution(h,fractionalKernel(fraction));const size_t start=integer-64;
    if(out.size()<start+shifted.size())out.resize(start+shifted.size());
    for(size_t n=0;n<shifted.size();++n)out[start+n]+=(float)(gain*shifted[n]);
}
juce::String transferError(const std::vector<RetargetableBrirConvolver::Response>& transfer,size_t support)
{
    if(transfer.size()!=2)
        return juce::String::fromUTF8("추적 필터의 좌우 입력을 확인하세요.");
    for(const auto& input:transfer)
        for(const auto& ear:input.ears)
        {
            if(ear.empty()||ear.size()>support)
                return juce::String::fromUTF8("추적 필터 길이가 맞지 않습니다. 응답을 다시 준비하세요.");
            for(float tap:ear)
                if(!std::isfinite(tap))
                    return juce::String::fromUTF8("추적 필터에 잘못된 값이 있습니다. 측정 응답을 확인하세요.");
        }
    return {};
}
bool samePose(const ListenerPose& a,const ListenerPose& b)
{
    const auto& x=a.rotation;const auto& y=b.rotation;
    return a.position==b.position
        && ((x.w==y.w&&x.x==y.x&&x.y==y.y&&x.z==y.z)
            ||(x.w==-y.w&&x.x==-y.x&&x.y==-y.y&&x.z==-y.z));
}
}

struct TrackedStereoXtcDesign::LateCache
{
    using Z=std::complex<float>;
    int count=0,order=0;
    std::array<std::vector<std::vector<Z>>,2> tails;
    size_t bytes=0;
};
void TrackedStereoXtcDesign::prepareLateCache()const
{
    std::call_once(lateCacheOnce,[this]
    {
        auto cache=std::make_shared<LateCache>();size_t support=0;
        for(const auto& speaker:late)for(const auto& tail:speaker)
            if(!tail.empty())support=std::max(support,tail.size()+(size_t)hrtf->support()-1);
        if(support)
        {
            cache->count=1;while((size_t)cache->count<support){cache->count*=2;++cache->order;}
            const FftPlanCache::Lease fftPlan(cache->order);const auto& fft=fftPlan.fft();std::vector<LateCache::Z> scratch((size_t)cache->count);
            for(int speaker=0;speaker<2;++speaker)
            {
                cache->tails[(size_t)speaker].resize(late[(size_t)speaker].size());
                for(size_t port=0;port<late[(size_t)speaker].size();++port)
                {
                    const auto& tail=late[(size_t)speaker][port];if(tail.empty())continue;
                    std::fill(scratch.begin(),scratch.end(),LateCache::Z{});
                    for(size_t n=0;n<tail.size();++n)scratch[n]=tail[n];
                    auto& spectrum=cache->tails[(size_t)speaker][port];spectrum.resize((size_t)cache->count);
                    fft.perform(scratch.data(),spectrum.data(),false);cache->bytes+=spectrum.capacity()*sizeof(LateCache::Z);
                }
            }
        }
        lateCache=std::move(cache);
    });
}
size_t TrackedStereoXtcDesign::lateCacheBytes()const noexcept{return lateCache?lateCache->bytes:0;}

std::shared_ptr<const TrackedStereoXtcDesign> TrackedStereoXtcDesign::create(const std::vector<StereoBrir>& measured,
    ContinuousHrtfField::Settings hrtfSettings,const PerceptualFieldSettings& recipe,const HeadphoneRoomSettings& room,
    const acoustic::EtcSettings& etc,double distance,juce::String& error,const std::function<bool()>& cancel,std::shared_ptr<const LearnedHrtfModel> model)
{
    try
    {
        check(std::isfinite(distance)&&distance>=1.5&&distance<=3,"Tracked Stereo XTC source range must be 1.5..3 m.");
        check(validPerceptualField(recipe)&&recipe.taps<=131072,"Tracked Stereo XTC needs a valid room recipe of at most 131072 samples.");
        check(room.mode==1&&room.useSpeakerGenerator&&generation::publicStereoSupported(room.generator)&&validHeadphoneRoomSettings(room),"Tracked Stereo XTC requires the selected public speaker generator.");
        check(!room.decayEnabled&&!room.matchReferenceLevel,"Apply source decay before tracked Stereo XTC; per-pose level matching is not supported.");
        auto result=std::make_shared<TrackedStereoXtcDesign>();
        result->field=recipe;result->distanceMetres=distance;result->xtcSettings=room;result->envelope=etc;
        check(result->maximumSupport()<=MimoConvolver::maxTapsPerPath,"Tracked Stereo XTC full transfer exceeds capacity; choose 65536 samples or shorter. No response is truncated.");
        for(int speaker=0;speaker<2;++speaker)
        {
            const auto it=std::find_if(measured.begin(),measured.end(),[&](const auto& h){return h.direction.id==(speaker==0?"FL":"FR");});
            check(it!=measured.end(),"Tracked Stereo XTC needs prepared FL and FR measurements.");result->speakers[(size_t)speaker]=it->direction;
        }
        hrtfSettings.referenceDistanceMetres=distance;
        result->geometryEstimate=estimateItdGeometry(measured,hrtfSettings.directWindowMs,cancel);
        if(result->geometryEstimate.reliable)hrtfSettings.earSpacingCm=result->geometryEstimate.diameterCm;
        result->effectiveEarSpacingCm=hrtfSettings.earSpacingCm;
        juce::String modelReport;
        if(model)
        {const auto bank=SphericalHrtfBank::create(std::move(model),cancel);check(bool(bank),bank.error.toRawUTF8());result->hrtf=bank.bank;modelReport=bank.bank->description();}
        else
        {const auto fit=ContinuousHrtfField::create(measured,hrtfSettings,cancel,{},true);check(bool(fit),fit.error.toRawUTF8());const auto bank=SphericalHrtfBank::create(*fit.field,cancel);check(bool(bank),bank.error.toRawUTF8());result->hrtf=bank.bank;modelReport=fit.field->summary()+bank.bank->description();}
        check(result->maximumSupport()<=MimoConvolver::maxTapsPerPath,"Full learned HRTF plus Stereo XTC exceeds the prepared support budget.");
        if(fieldHasLate(recipe.mode))
        {
            SpatialLayout ports{"stereo-late","Stationary diffuse world arrivals",{}};
            for(int i=0;i<8;++i)ports.channels.push_back({"R"+std::to_string(i),"Late",-157.5+i*45,i%2?25.:-25.,1,false});
            auto lateRecipe=recipe;lateRecipe.mode=4;auto network=prepareDirectionalField(ports,lateRecipe,cancel,recipe.room.profile!=0);
            check(bool(network),network.error.toRawUTF8());ScenePanner panner;juce::String why;check(panner.prepare(ports,why),why.toRawUTF8());
            for(int speaker=0;speaker<2;++speaker)
            {
                result->late[(size_t)speaker].resize(8);ScenePanner::Gains weights{};const auto& d=result->speakers[(size_t)speaker];
                panner.weights({d.azimuthDegrees,d.elevationDegrees,1},0,weights);double sum=0;for(auto w:weights)sum+=w;
                std::array<double,8> sends{};
                if(recipe.room.profile)
                {const auto source=vectorFor(d.azimuthDegrees,d.elevationDegrees,distance);const auto paths=compilePerceptualRoom(source,{0,0,0},recipe.room,recipe.seed,cancel);check(bool(paths),paths.error.c_str());sends=perceptualRoomLateSends(paths,{0,0,0});}
                for(const auto& path:network.components[2])addResponse(result->late[(size_t)speaker][(size_t)path.output],path.taps,0,recipe.room.profile?sends[(size_t)path.input]:weights[(size_t)path.input]/sum);
                if(recipe.room.profile&&recipe.room.algorithm==3)
                {const auto paths=compilePerceptualRoom(vectorFor(d.azimuthDegrees,d.elevationDegrees,distance),{0,0,0},recipe.room,recipe.seed,cancel);check(bool(paths),paths.error.c_str());
                    const auto colour=perceptualRoomLateColour(paths);for(auto& tail:result->late[(size_t)speaker])tail=perceptualRoomColourResponse(tail,colour);}
            }
        }
        result->report=modelReport+"Tracked Stereo XTC: current-pose modelled FL/FR H -> selected current-pose C -> atomic full-support H*C; fixed 4096-sample reference. Synthetic 6x5x3 m early paths, locally stationary diffuse late field. Translation range +/-15 cm per axis.\n";
        if(recipe.room.profile)result->report=modelReport+juce::String(perceptualRoomDescription(recipe.room))+"Current-pose FL/FR room plant -> selected current-pose XTC -> complete H*C. Same source/surface compiler as Spatial. Late field is locally stationary under translation; +/-15 cm per axis, fixed4096-sample reference.\n";
        result->report+=result->geometryEstimate.detail+"\n";
        if(measured.size()<3)result->report+="Only a stereo pair is measured: unmeasured angles use the sphere prior and interpolated residual, not measured full-sphere coverage.\n";
        auto neutral=result->design({},cancel);check(bool(neutral),neutral.error.toRawUTF8());result->neutralTransfer=std::move(neutral.transfer);
        error.clear();return result;
    }
    catch(const std::exception& e){error=e.what();return {};}
}

TrackedStereoXtcDesign::Snapshot TrackedStereoXtcDesign::design(const ListenerPose& pose,const std::function<bool()>& cancel)const
{
    Snapshot result;result.pose=pose;
    try
    {
        check(pose.valid()&&hrtf,"Invalid tracked stereo listener pose/model.");
        check(!field.archivedRecipe.isObject(),"Legacy pose synthesis was removed; select a current room profile. Exact neutral coefficients are retained.");
        const auto synthStarted=juce::Time::getMillisecondCounterHiRes();
        const auto checkpoint=[&]{if(cancel&&cancel())throw std::runtime_error("Tracked Stereo XTC cancelled.");};
        const auto gain=[](double db){return std::pow(10.,db/20);};
        prepareLateCache();
        // Saved recipes retain their original FFT arithmetic. The new v4
        // generation contract uses the already-validated prepared worker FFT.
        PoseConvolution propagation(field.room.profile&&field.room.algorithm==3);
        // Both speakers share world arrival directions. Query/transform each
        // HRIR once per pose; prepare the invariant long-tail spectra once.
        using Z=std::complex<float>;
        std::optional<FftPlanCache::Lease> lateFft;
        std::vector<std::array<std::vector<Z>,2>> lateHrtf;
        std::vector<Z> lateProduct,lateOutput;
        if(lateCache->count)
        {
            lateFft.emplace(lateCache->order);
            const auto ports=std::max(late[0].size(),late[1].size());lateHrtf.resize(ports);
            lateProduct.resize((size_t)lateCache->count);lateOutput.resize((size_t)lateCache->count);
            for(size_t port=0;port<ports;++port)
            {
                checkpoint();const auto queryStart=juce::Time::getMillisecondCounterHiRes();auto q=hrtf->queryWorld(-157.5+port*45,port%2?25.:-25.,pose.rotation);result.hrtfMs+=juce::Time::getMillisecondCounterHiRes()-queryStart;++result.hrtfQueries;check(bool(q),q.error.toRawUTF8());
                const auto decodeStart=juce::Time::getMillisecondCounterHiRes();
                for(int ear=0;ear<2;++ear)
                {
                    std::fill(lateProduct.begin(),lateProduct.end(),Z{});
                    const auto& h=q.response.ears[(size_t)ear];for(size_t n=0;n<h.size();++n)lateProduct[n]=h[n];
                    auto& spectrum=lateHrtf[port][(size_t)ear];spectrum.resize((size_t)lateCache->count);
                    lateFft->perform(lateProduct.data(),spectrum.data(),false);
                }
                result.lateMs+=juce::Time::getMillisecondCounterHiRes()-decodeStart;
            }
        }
        for(int speaker=0;speaker<2;++speaker)
        {
            checkpoint();StereoBrir h;h.direction=speakers[(size_t)speaker];h.sampleRate=rate;
            const auto source=vectorFor(h.direction.azimuthDegrees,h.direction.elevationDegrees,distanceMetres);
            const auto path=[&](const std::array<double,3>& world,double kernelLevel,const std::vector<float>& kernel)
            {
                checkpoint();auto v=world;for(int a=0;a<3;++a)v[(size_t)a]-=pose.position[(size_t)a];const double r=length(v);
                check(r>.5,"Positional speaker/image source is too close.");const auto head=pose.rotation.inverse().apply(v);
                const auto queryStart=juce::Time::getMillisecondCounterHiRes();auto q=hrtf->query(std::atan2(head[1],head[0])*180/pi,std::asin(std::clamp(head[2]/r,-1.,1.))*180/pi);result.hrtfMs+=juce::Time::getMillisecondCounterHiRes()-queryStart;++result.hrtfQueries;
                check(bool(q),q.error.toRawUTF8());
                double delay=propagationGuard+(r-distanceMetres)*rate/343.;
                const auto propagationStart=juce::Time::getMillisecondCounterHiRes();
                if(!field.room.profile)
                {
                    // Preserve the original saved v2 arithmetic as well as its
                    // recipe. Reassociation is opt-in with the new room family.
                    for(int ear=0;ear<2;++ear)addResponse(h.ears[(size_t)ear],convolution(kernel,q.response.ears[(size_t)ear]),delay,kernelLevel*distanceMetres/r);
                    result.propagationMs+=juce::Time::getMillisecondCounterHiRes()-propagationStart;return;
                }
                if(std::abs(delay-std::round(delay))<1.e-9)delay=std::round(delay);
                const auto integer=(size_t)std::floor(delay);const double fraction=delay-integer;
                auto pathKernel=kernel;size_t start=integer;
                if(fraction>=1.e-9)
                {
                    check(integer>=64,"Fractional propagation lacks its prepared causal guard.");
                    // Associate the two short filters first. This retains the
                    // entire 129-tap positional kernel and complete FIR support.
                    pathKernel=convolution(kernel,fractionalKernel(fraction));start-=64;
                }
                const auto response=propagation.stereo(pathKernel,q.response.ears);
                for(int ear=0;ear<2;++ear)addResponse(h.ears[(size_t)ear],response[(size_t)ear],(double)start,kernelLevel*distanceMetres/r);
                result.propagationMs+=juce::Time::getMillisecondCounterHiRes()-propagationStart;
            };
            path(source,gain(field.directDb)*perceptualSourceGain(source,pose.position,field.room),{1});
            if(fieldHasEarly(field.mode)&&field.room.profile)
            {
                const auto roomStart=juce::Time::getMillisecondCounterHiRes();const auto reflections=compilePerceptualRoom(source,pose.position,field.room,field.seed,cancel);result.roomMs+=juce::Time::getMillisecondCounterHiRes()-roomStart;
                check(bool(reflections),reflections.error.c_str());
                for(const auto& reflection:reflections.paths)
                {
                    if(field.room.algorithm==3&&std::all_of(reflection.bands.begin(),reflection.bands.end(),[](double g){return g==0;}))continue;
                    // path() already applies referenceDistance/currentDistance.
                    // The common compiler includes that ratio; remove it once.
                    auto bands=reflection.bands;
                    for(auto& b:bands)b*=reflection.distance/reflections.directDistance;
                    auto corrected=reflection;corrected.bands=bands;
                    const auto kernelStart=juce::Time::getMillisecondCounterHiRes();const auto kernel=perceptualRoomPathKernel(corrected,field.earlyLowpassHz,field.earlyAllpass);result.roomMs+=juce::Time::getMillisecondCounterHiRes()-kernelStart;
                    path(reflection.image,gain(field.directDb+field.earlyDb),kernel);
                }
            }
            if(fieldHasEarly(field.mode)&&!field.room.profile)
            {
                // Fixed world image positions; only receiver coordinates vary.
                const std::array<double,3> origin{3,2.5,1.4},size{6,5,3};double referencePower=0;
                struct Image{std::array<double,3> v;int order;double level;};std::vector<Image> images;
                for(int x=-1;x<=1;++x)for(int y=-1;y<=1;++y)for(int z=-1;z<=1;++z)
                {
                    const std::array<int,3> walls{x,y,z};const int order=std::abs(x)+std::abs(y)+std::abs(z);if(!order)continue;
                    std::array<double,3> v{};for(int a=0;a<3;++a){const double p=origin[(size_t)a]+source[(size_t)a];v[(size_t)a]=(walls[(size_t)a]<0?-p:walls[(size_t)a]>0?2*size[(size_t)a]-p:p)-origin[(size_t)a];}
                    const double level=std::pow(.55,order)/length(v);referencePower+=level*level;images.push_back({v,order,level});
                }
                for(const auto& image:images)
                {
                    std::vector<float> kernel(1024);double low=0,previousIn=0,previousOut=0;
                    const double alpha=1-std::exp(-2*pi*field.earlyLowpassHz/(rate*image.order));
                    for(int n=0;n<1024;++n){low+=alpha*((n==0?1.:0.)-low);const auto value=field.earlyAllpass*low+previousIn-field.earlyAllpass*previousOut;previousIn=low;previousOut=value;kernel[(size_t)n]=(float)value;}
                    // Reference normalization is fixed across poses, never AGC.
                    path(image.v,gain(field.earlyDb)*std::pow(.55,image.order)/(distanceMetres*std::sqrt(referencePower)),kernel);
                }
            }
            if(lateCache->count&&!field.room.profile)for(size_t port=0;port<late[(size_t)speaker].size();++port)
            {
                const auto start=juce::Time::getMillisecondCounterHiRes();checkpoint();const auto& tail=late[(size_t)speaker][port];if(tail.empty())continue;
                const auto& kernel=lateCache->tails[(size_t)speaker][port];
                for(int ear=0;ear<2;++ear)
                {
                    const auto& decoder=lateHrtf[port][(size_t)ear];for(size_t k=0;k<kernel.size();++k)lateProduct[k]=kernel[k]*decoder[k];
                    lateFft->perform(lateProduct.data(),lateOutput.data(),true);std::vector<float> response(tail.size()+(size_t)hrtf->support()-1);
                    for(size_t n=0;n<response.size();++n)response[n]=lateOutput[n].real();addResponse(h.ears[(size_t)ear],response,propagationGuard,1);
                }
                result.lateMs+=juce::Time::getMillisecondCounterHiRes()-start;
            }
            if(lateCache->count&&field.room.profile)for(int ear=0;ear<2;++ear)
            {
                const auto decodeStart=juce::Time::getMillisecondCounterHiRes();
                std::fill(lateProduct.begin(),lateProduct.end(),Z{});size_t support=0;
                for(size_t port=0;port<late[(size_t)speaker].size();++port)
                {
                    checkpoint();const auto& tail=late[(size_t)speaker][port];if(tail.empty())continue;
                    support=std::max(support,tail.size()+(size_t)hrtf->support()-1);
                    const auto& kernel=lateCache->tails[(size_t)speaker][port];
                    const auto& decoder=lateHrtf[(size_t)port][(size_t)ear];
                    for(size_t k=0;k<kernel.size();++k)lateProduct[k]+=kernel[k]*decoder[k];
                }
                // Linearity: sum all world-port products before one inverse,
                // rather than one inverse per port. No tail is shortened.
                lateFft->perform(lateProduct.data(),lateOutput.data(),true);
                std::vector<float> response(support);for(size_t n=0;n<support;++n)response[n]=lateOutput[n].real();
                addResponse(h.ears[(size_t)ear],response,propagationGuard,1);
                result.lateMs+=juce::Time::getMillisecondCounterHiRes()-decodeStart;
            }
            for(auto& ear:h.ears){check(ear.size()<=(size_t)field.taps+(size_t)hrtf->support()+512+(field.room.profile&&field.room.algorithm==3?1023u:0u),"Tracked plant exceeds configured full support.");for(float x:ear)check(std::isfinite(x),"Nonfinite tracked plant.");}
            result.plant.push_back(std::move(h));
        }
        // Physical delays make path lengths differ. The four-path design
        // context requires a common support; zero extension changes no signal.
        size_t support=0;for(const auto& h:result.plant)for(const auto& ear:h.ears)support=std::max(support,ear.size());
        for(auto& h:result.plant)for(auto& ear:h.ears)ear.resize(support,0);
        const auto solveStarted=juce::Time::getMillisecondCounterHiRes();result.synthesisMs=solveStarted-synthStarted;
        const auto room=prepareHeadphoneRoom(result.plant,xtcSettings,envelope,cancel);result.solverMs=juce::Time::getMillisecondCounterHiRes()-solveStarted;check(bool(room),room.error.toRawUTF8());
        check(room.delaySamples<=commonDelay,"Pose XTC exceeds the fixed reference delay; previous state retained.");
        result.xtc=room.xtc;result.modellingDelay=room.delaySamples;result.transfer.resize(2);
        for(auto& input:result.transfer)for(auto& ear:input.ears)ear.assign((size_t)maximumSupport(),0);
        for(const auto& p:room.transfer)
        {check(p.input>=0&&p.input<2&&p.output>=0&&p.output<2,"Invalid pose H*C mapping.");auto& ear=result.transfer[(size_t)p.input].ears[(size_t)p.output];
            const size_t offset=(size_t)(commonDelay-room.delaySamples);check(offset+p.taps.size()<=ear.size(),"Pose H*C exceeds prepared support; no truncation.");for(size_t n=0;n<p.taps.size();++n)ear[offset+n]+=p.taps[n];}
        checkpoint();
    }
    catch(const std::exception& e){result.error=e.what();result.transfer.clear();}
    return result;
}

TrackedStereoXtc::~TrackedStereoXtc(){stop.store(true);if(worker.joinable())worker.join();}
bool TrackedStereoXtc::prepare(std::shared_ptr<const TrackedStereoXtcDesign> next,int block,juce::String& error)
{
    return prepareWithWorker(std::move(next),block,error,{});
}
bool TrackedStereoXtc::prepareWithWorker(std::shared_ptr<const TrackedStereoXtcDesign> next,int block,juce::String& error,PoseWork work)
{
    if(design||!next){error="Invalid/already prepared tracked Stereo XTC.";return false;}
    if(next->neutralTransfer.size()!=2){error="Missing exact neutral Stereo XTC transfer.";return false;}
    try{next->prepareLateCache();}catch(const std::exception& e){error=e.what();return false;}
    std::string why;if(!convolver.prepareLive(block,next->neutralTransfer,why)){error=why;return false;}
    design=std::move(next);
    worker=std::thread([this,work=std::move(work)]
    {
        const auto support=static_cast<size_t>(convolver.resources().longestImpulse);
        unsigned consumer=2;
        Request published;
        const auto cancelled=[this]{return stop.load(std::memory_order_acquire);};
        while(!cancelled())
        {
            // Keep a published slot eligible through audio adoption, including long tails.
            if(appliedGeneration.load(std::memory_order_acquire)==published.generation
                && (middle.load(std::memory_order_acquire)&pendingBit))
            {
                consumer=middle.exchange(consumer,std::memory_order_acq_rel)&~pendingBit;
                const auto desired=poses[consumer];
                if(published.generation && samePose(desired.pose,published.pose))continue;
                const auto started=juce::Time::getMillisecondCounterHiRes();
                try
                {
                    auto snapshot=work ? work(desired.pose,cancelled) : design->design(desired.pose,cancelled);
                    workerMs.store(juce::Time::getMillisecondCounterHiRes()-started);
                    if(cancelled())break;
                    // Invalid snapshots cannot become publishable when a slot is released.
                    if(snapshot.error.isEmpty())snapshot.error=transferError(snapshot.transfer,support);
                    // This is the only publisher and the previous generation has
                    // already released its old slot. A failed FFT (e.g. overflow
                    // from finite taps) cannot recover by retrying the same batch.
                    if(snapshot&&!convolver.publishLiveFilters(snapshot.transfer,desired.generation))
                        snapshot.error=juce::String::fromUTF8("추적 필터를 적용할 수 없습니다. 측정 응답의 크기를 확인하세요.");
                    if(!snapshot)
                    {
                        failedGeneration.store(desired.generation);
                        std::lock_guard<std::mutex> lock(detailMutex);
                        lastError=snapshot.error;
                        ++failures;
                    }
                    else
                    {
                        published=desired;
                        std::lock_guard<std::mutex> lock(detailMutex);
                        lastError.clear();
                        ++prepared;
                    }
                }
                catch(...){failedGeneration.store(desired.generation);++failures;}
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
    });error.clear();return true;
}
bool TrackedStereoXtc::enqueue(const ListenerPose& pose)noexcept
{
    if(!design||!pose.valid()||!worker.joinable()){++rejected;return false;}
    const auto previous=requested.load(std::memory_order_relaxed);
    if(previous && failedGeneration.load()!=previous && samePose(lastRequested,pose))return true;
    lastRequested=pose;
    poses[producer]={pose,++requested};
    producer=middle.exchange(producer|pendingBit,std::memory_order_acq_rel)&~pendingBit;
    return true;
}
bool TrackedStereoXtc::process(const float*const* input,float*const* output,int samples)noexcept
{
    const bool ok=convolver.process(input,2,output,samples);
    const auto stats=convolver.stats();
    applied.store(stats.listenerTransitions,std::memory_order_relaxed);
    appliedGeneration.store(stats.appliedGeneration,std::memory_order_release);
    return ok;
}
TrackedStereoXtc::Stats TrackedStereoXtc::stats()const noexcept
{return {requested.load(),prepared.load(),applied.load(),rejected.load(),failures.load(),workerMs.load()};}
juce::String TrackedStereoXtc::detail()const
{std::lock_guard<std::mutex> lock(detailMutex);return "last worker "+juce::String(workerMs.load(),2)+" ms"+(lastError.isEmpty()?juce::String{}:juce::String("; holding previous filters: ")+lastError);}
size_t TrackedStereoXtc::memoryBytes()const noexcept
{
    size_t bytes=sizeof(*this)+convolver.resources().allocatedBytes;
    if(design)
    {
        bytes+=sizeof(*design)+design->hrtf->bytes()+design->lateCacheBytes();
        for(const auto& response:design->neutralTransfer)for(const auto& ear:response.ears)bytes+=ear.capacity()*sizeof(float);
        for(const auto& speaker:design->late)for(const auto& path:speaker)bytes+=path.capacity()*sizeof(float);
    }
    return bytes;
}
}
