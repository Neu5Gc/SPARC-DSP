#include "TrackedBrirField.h"
#include "FftPlanCache.h"
#include "CausalTrackingHrtf.h"
#include <condition_variable>
#include <map>
#include <chrono>
#include <mutex>
#include <stdexcept>
#include <complex>

namespace xtc::spatial
{
namespace
{
constexpr double pi=juce::MathConstants<double>::pi;
thread_local TrackedBrirField::OfflineTiming* offlineTiming=nullptr;
using Cell=std::pair<int,int>;
using Matrix=std::map<Cell,std::vector<float>>;
void add(Matrix& m,int in,int out,int at,double value)
{auto& h=m[{in,out}];if(h.size()<=(size_t)at)h.resize((size_t)at+1);h[(size_t)at]+=(float)value;}
ScenePanner::Gains pan(const ScenePanner& p,double az,double el)
{ScenePanner::Gains g{};p.weights({az,el,1},0,g);double sum=0;for(float x:g)sum+=x;for(auto& x:g)x=(float)(x/sum);return g;}
}
namespace
{
bool validPhysicalCell(const RmsFirBank& cell,const RmsFirBank& seed)noexcept
{
    if(cell.monoProfile||!std::isfinite(cell.trim)||cell.trim<=0)return false;
    for(size_t p=0;p<4;++p)
    {
        if(cell.taps[p].empty()||cell.taps[p].size()!=seed.taps[p].size()
            ||cell.taps[p].size()>(size_t)RetargetableBrirConvolver::maximumTaps)return false;
        for(float x:cell.taps[p])if(!std::isfinite(x))return false;
    }
    return true;
}
// Preparation/worker only. C is output-major LL,LR,RL,RR. HRIR appears once;
// no virtual audition H is inserted. Fixed capacity retains the complete tail.
std::vector<RetargetableBrirConvolver::Response> physicalDecoder(
    const std::vector<RetargetableBrirConvolver::Response>& ears,const RmsFirBank* cell,int capacity)
{
    if(!cell)return ears;
    size_t longest=0;for(const auto& taps:cell->taps)longest=std::max(longest,taps.size());
    using Z=std::complex<float>;
    int order=0,n=1;while(n<capacity){n*=2;++order;}
    const FftPlanCache::Lease fftPlan(order);const auto& fft=fftPlan.fft();
    std::array<std::vector<Z>,4> c;
    std::vector<Z> time((size_t)n),spectrum((size_t)n);
    for(size_t path=0;path<4;++path)
    {
        c[path].resize((size_t)n);std::fill(time.begin(),time.end(),Z{});
        for(size_t k=0;k<cell->taps[path].size();++k)time[k]=cell->taps[path][k]*cell->trim;
        fft.perform(time.data(),c[path].data(),false);
    }
    auto result=std::vector<RetargetableBrirConvolver::Response>(ears.size());
    for(size_t input=0;input<ears.size();++input)
    {
        std::array<std::vector<Z>,2> h;
        for(size_t ear=0;ear<2;++ear)
        {
            if(ears[input].ears[ear].empty()||ears[input].ears[ear].size()+longest-1>(size_t)capacity)
                throw std::runtime_error("Physical tracking decoder exceeds prepared support.");
            h[ear].resize((size_t)n);std::fill(time.begin(),time.end(),Z{});
            for(size_t k=0;k<ears[input].ears[ear].size();++k)time[k]=ears[input].ears[ear][k];
            fft.perform(time.data(),h[ear].data(),false);
        }
        for(size_t out=0;out<2;++out)
        {
            for(int k=0;k<n;++k)spectrum[(size_t)k]=c[out*2][(size_t)k]*h[0][(size_t)k]+c[out*2+1][(size_t)k]*h[1][(size_t)k];
            fft.perform(spectrum.data(),time.data(),true);
            auto& taps=result[input].ears[out];taps.resize((size_t)capacity);
            for(int k=0;k<capacity;++k)
            {taps[(size_t)k]=time[(size_t)k].real();if(!std::isfinite(taps[(size_t)k]))throw std::runtime_error("Nonfinite physical tracking decoder.");}
        }
    }
    return result;
}
}
std::shared_ptr<const TrackedBrirFieldDesign> TrackedBrirFieldDesign::create(const std::vector<StereoBrir>& measured,
    ContinuousHrtfField::Settings settings,const PerceptualFieldSettings& field,juce::String& error,const std::function<bool()>& cancel,std::shared_ptr<const LearnedHrtfModel> model,
    const std::vector<StereoBrir>* retainedDirect,bool physicalStereoAnchors)
{
    auto d=std::make_shared<TrackedBrirFieldDesign>();
    try
    {
        const auto started=juce::Time::getMillisecondCounterHiRes();
        auto check=[&]{if(cancel&&cancel())throw std::runtime_error("Tracked BRIR generation superseded.");};
        if(!validPerceptualField(field)||field.mode==0)throw std::runtime_error("Modelled BRIR needs a Direct/Early/Late recipe, not measured-room mode.");
        if(physicalStereoAnchors&&(measured.size()!=2||measured[0].direction.lowFrequencyEffects||measured[1].direction.lowFrequencyEffects
            ||!((measured[0].direction.id=="FL"&&measured[1].direction.id=="FR")
                ||(measured[0].direction.id=="FR"&&measured[1].direction.id=="FL"))))
            throw std::runtime_error("Physical stereo modelling requires genuine measured FL and FR anchors.");
        juce::String modelReport;
        const bool fittedStereoAnchors=physicalStereoAnchors&&!model;
        if(model)
        {const auto bank=SphericalHrtfBank::create(std::move(model),cancel);if(!bank)throw std::runtime_error(bank.error.toStdString());d->hrtf=bank.bank;modelReport=d->hrtf->description();}
        else
        {
            const auto fit=ContinuousHrtfField::create(measured,settings,cancel,{},physicalStereoAnchors);if(!fit)throw std::runtime_error(fit.error.toStdString());
            modelReport=fit.field->summary();
            if(retainedDirect)
            {
                const auto full=SparseDirectHrtf::create(*retainedDirect,fit.field,cancel);if(!full)throw std::runtime_error(full.error.toStdString());d->measuredDirect=full.field;
                modelReport+="Sparse measured Direct v2: all original finite source coefficients retained for "+juce::String((int)full.field->anchorCount())
                    +" directions. Exact anchors use common integer delay; moving estimates use convex aligned interpolation and a finite 129-tap fractional-delay kernel. FFT padding is not installed as an audible tail. The unused dense short grid is not allocated. No inverse-notch gain correction or minimum-phase replacement. Common reference "
                    +juce::String(full.field->referenceSample())+" samples, full decoder support "+juce::String(full.field->support())+" samples.\n";
            }
            else{const auto bank=SphericalHrtfBank::create(*fit.field,cancel);if(!bank)throw std::runtime_error(bank.error.toStdString());d->hrtf=bank.bank;modelReport+=d->hrtf->description();}
        }
        d->hrtfBuildMs=juce::Time::getMillisecondCounterHiRes()-started;
        if(fittedStereoAnchors)modelReport+="Physical FL/FR-only model: two measured directional anchors; all other directions are model estimates, not additional measurements. Existing geometry, timing and fit validation remain active.\n";
        geometry(d->sources,d->arrivals,measured);
        SpatialLayout late{"late-arrivals-v1","Shared late arrivals",{}};
        for(int j=0;j<8;++j)late.channels.push_back(d->arrivals.channels[(size_t)24+j]);
        auto directional=d->sources;directional.channels.pop_back();
        ScenePanner panner,latePanner;juce::String why;
        if(!panner.prepare(directional,why)||!latePanner.prepare(late,why))throw std::runtime_error(why.toStdString());
        Matrix room;
        PerceptualEarlyCompiler earlyCompiler;
        // Early paths and Late sends use the same immutable source/receiver
        // geometry. Retain it only for this preparation, including late-only
        // recipes, rather than integrating every finite panel a second time.
        std::array<PerceptualRoomPaths,25> preparedPaths;
        const auto gain=[](double db){return std::pow(10.,db/20);};
        for(int input=0;input<25;++input)
        {
            check();const auto& source=d->sources.channels[(size_t)input];
            const auto direct=pan(panner,source.azimuthDegrees,source.elevationDegrees);
            for(int out=0;out<24;++out)if(direct[(size_t)out]!=0)add(room,input,out,0,direct[(size_t)out]*gain(field.directDb));
            if(!fieldHasEarly(field.mode))continue;
            if(field.room.profile)
            {
                const double az=source.azimuthDegrees*pi/180,el=source.elevationDegrees*pi/180;
                auto& paths=preparedPaths[(size_t)input];
                paths=compilePerceptualRoom({std::cos(az)*std::cos(el),std::sin(az)*std::cos(el),std::sin(el)},{0,0,0},field.room,field.seed,cancel);
                if(!paths)throw std::runtime_error(paths.error);
                for(const auto& path:paths.paths)
                {
                    if(field.room.algorithm==3&&std::all_of(path.bands.begin(),path.bands.end(),[](double g){return g==0;}))continue;
                    check();const auto& v=path.image;const auto weights=pan(panner,std::atan2(v[1],v[0])*180/pi,std::asin(v[2]/path.distance)*180/pi);
                    if(field.room.algorithm==3)
                    {
                        const auto kernel=earlyCompiler.prepare(path,field.earlyLowpassHz,field.earlyAllpass);
                        const double level=gain(field.directDb+field.earlyDb);
                        if((size_t)kernel.offset+kernel.taps.size()>(size_t)field.taps)throw std::runtime_error("Complete perceptual Early kernel exceeds selected support.");
                        for(int out=0;out<24;++out)if(weights[(size_t)out]!=0)
                        {auto& h=room[{input,out}];h.resize(std::max(h.size(),(size_t)kernel.offset+kernel.taps.size()));
                            for(size_t n=0;n<kernel.taps.size();++n)h[(size_t)kernel.offset+n]+=(float)(kernel.taps[n]*level*weights[(size_t)out]);}
                        continue;
                    }
                    const auto kernel=perceptualRoomKernel(path.bands,field.earlyLowpassHz,field.earlyAllpass);
                    const double delay=path.excessSeconds*48000;const int at=(int)std::floor(delay);const double fraction=delay-at;
                    if(at+kernel.size()+1>(size_t)field.taps)throw std::runtime_error("Perceptual room exceeds field support; no tail was cropped.");
                    for(int out=0;out<24;++out)if(weights[(size_t)out]!=0)for(size_t n=0;n<kernel.size();++n)
                    {const double value=kernel[n]*gain(field.earlyDb)*weights[(size_t)out];add(room,input,out,at+(int)n,value*(1-fraction));add(room,input,out,at+(int)n+1,value*fraction);}
                }
                continue;
            }
            // 26 distinct first/combined wall image paths, evaluated for EACH
            // source. A fixed perceptual 6x5x3m room, listener at (3,2.5,1.4).
            // Excess path delay preserves a common direct-time reference.
            const double az=source.azimuthDegrees*pi/180,el=source.elevationDegrees*pi/180;
            const std::array<double,3> listener{3,2.5,1.4},dimensions{6,5,3};
            const std::array<double,3> position{3+std::cos(az)*std::cos(el),2.5+std::sin(az)*std::cos(el),1.4+std::sin(el)};
            struct Event{int at;double fraction,level,alpha;ScenePanner::Gains gains;};std::vector<Event> events;double power=0;
            for(int x=-1;x<=1;++x)for(int y=-1;y<=1;++y)for(int z=-1;z<=1;++z)
            {
                const std::array<int,3> walls{x,y,z};const int order=std::abs(x)+std::abs(y)+std::abs(z);if(!order)continue;
                std::array<double,3> v{};double distance=0;
                for(int a=0;a<3;++a){const double image=walls[(size_t)a]<0?-position[(size_t)a]:walls[(size_t)a]>0?2*dimensions[(size_t)a]-position[(size_t)a]:position[(size_t)a];v[(size_t)a]=image-listener[(size_t)a];distance+=v[(size_t)a]*v[(size_t)a];}
                distance=std::sqrt(distance);const double delay=(distance-1)*48000/343.;const int at=(int)std::floor(delay);
                if(at+1025>field.taps)throw std::runtime_error("Early room response exceeds selected support; choose a longer bank.");
                const double level=std::pow(.55,order)/distance;power+=level*level;
                events.push_back({at,delay-at,level,1-std::exp(-2*pi*field.earlyLowpassHz/(48000*order)),pan(panner,std::atan2(v[1],v[0])*180/pi,std::asin(v[2]/distance)*180/pi)});
            }
            for(const auto& event:events)
            {
                double low=0,previousIn=0,previousOut=0;
                for(int n=0;n<1024;++n)
                {
                    low+=event.alpha*((n==0?1.:0.)-low);const double filtered=field.earlyAllpass*low+previousIn-field.earlyAllpass*previousOut;previousIn=low;previousOut=filtered;
                    const double value=filtered*event.level/std::sqrt(power)*gain(field.earlyDb);
                    for(int out=0;out<24;++out)if(event.gains[(size_t)out]!=0)
                    {add(room,input,out,event.at+n,value*event.gains[(size_t)out]*(1-event.fraction));add(room,input,out,event.at+n+1,value*event.gains[(size_t)out]*event.fraction);}
                }
            }
        }
        d->roomBuildMs=juce::Time::getMillisecondCounterHiRes()-started-d->hrtfBuildMs;
        const auto lateStarted=juce::Time::getMillisecondCounterHiRes();
        if(fieldHasLate(field.mode))
        {
            auto recipe=field;recipe.mode=4;auto network=prepareDirectionalField(late,recipe,cancel,field.room.profile!=0);if(!network)throw std::runtime_error(network.error.toStdString());
            d->late=std::move(network.components[2]);
            if(field.room.profile&&field.room.algorithm==3)d->lateColour.resize(25,{1,1,1});
            for(int input=0;input<25;++input)
            {
                check();const auto& direction=d->sources.channels[(size_t)input];const auto weights=pan(latePanner,direction.azimuthDegrees,direction.elevationDegrees);
                std::array<double,8> sends{};
                if(field.room.profile)
                {
                    auto& paths=preparedPaths[(size_t)input];
                    if(!paths)
                    {const double az=direction.azimuthDegrees*pi/180,el=direction.elevationDegrees*pi/180;paths=compilePerceptualRoom({std::cos(az)*std::cos(el),std::sin(az)*std::cos(el),std::sin(el)},{0,0,0},field.room,field.seed,cancel);}
                    if(!paths)throw std::runtime_error(paths.error);
                    sends=perceptualRoomLateSends(paths,{0,0,0});
                    if(!d->lateColour.empty())d->lateColour[(size_t)input]=perceptualRoomLateColour(paths);
                }
                for(int port=0;port<8;++port){const double value=field.room.profile?sends[(size_t)port]:weights[(size_t)port];if(value!=0)d->lateInjection.push_back({input,port,{(float)value}});}
            }
        }
        d->lateBuildMs=juce::Time::getMillisecondCounterHiRes()-lateStarted;
        d->lateRecipeFingerprint=perceptualLateRecipeFingerprint(field);
        size_t samples=0;
        for(auto& [key,h]:room)
        {samples+=h.size();if(samples>16u*1024u*1024u)throw std::runtime_error("Factorized room coefficient budget exceeds 64 MiB.");h.shrink_to_fit();d->support=std::max(d->support,(int)h.size());d->room.push_back({key.first,key.second,std::move(h)});}
        for(const auto& path:d->late)d->support=std::max(d->support,(int)path.taps.size());
        if(!d->lateColour.empty())d->support+=1023;
        d->report=modelReport+"Fixed world room responses shared across listener poses. 24 emission/early ports plus 8 late arrival ports. Continuous unit-sum source interpolation is a finite angular approximation.\n";
        if(field.room.profile)d->report+=juce::String(perceptualRoomDescription(field.room));
        else if(fieldHasEarly(field.mode))d->report+="26 source-dependent wall-image events per source; virtual room 6 x 5 x 3 m, wall amplitude .55 per bounce; these replace the four manual fixed events in this mode.\n";
        if(fieldHasLate(field.mode))d->report+=field.lateModel==1
            ?"Explicit directional shelves v1:8fixed world arrivals,8feedback groups,material-scaled three-band reference decay and finite FIR support. No output normalization, measured direction recovery or paper early tap-in claim.\n"
            :"Shared existing 8-port FDN FIR equivalent; not FDFDN. No measured room-reflection direction recovery claim.\n";
        check();error.clear();return d;
    }
    catch(const std::exception& e){error=e.what();return {};}
}
void TrackedBrirFieldDesign::geometry(SpatialLayout& sources,SpatialLayout& arrivals,const std::vector<StereoBrir>& measured)
{
    sources={"model-emission-v1","Modelled world emission directions",{}};
    for(const auto& response:measured)if(!response.direction.lowFrequencyEffects)
    {const auto& d=response.direction;sources.channels.push_back({d.id.toStdString(),d.id.toStdString(),d.azimuthDegrees,d.elevationDegrees,1,false});}
    if(sources.channels.size()>24)throw std::runtime_error("Modelled BRIR v1 retains up to 24 measured emission directions.");
    // Preserve every measured angular anchor. Fill remaining ports by greedy
    // sphere coverage; do not replace measured FL/FR/height with a coarse grid.
    while(sources.channels.size()<24)
    {
        double best=-1;SpeakerDirection selected;
        for(int el=-90;el<=90;el+=30)for(int az=-180;az<180;az+=30)
        {
            SpeakerDirection candidate{"","",(double)az,(double)el,1,false};const auto u=directionUnitVector(candidate);double distance=2;
            for(const auto& old:sources.channels){const auto v=directionUnitVector(old);distance=std::min(distance,1-u[0]*v[0]-u[1]*v[1]-u[2]*v[2]);}
            if(distance>best){best=distance;selected=candidate;}
        }
        selected.id="model-fill-"+std::to_string(sources.channels.size());selected.label="Estimated direction";sources.channels.push_back(std::move(selected));
    }
    sources.channels.push_back({"LFE","LFE",0,0,1,true});
    arrivalGeometry(sources,arrivals);
}
void TrackedBrirFieldDesign::arrivalGeometry(const SpatialLayout& sources,SpatialLayout& arrivals)
{
    if(sources.channels.size()!=25||!sources.channels.back().isLfe){arrivals={};return;}
    arrivals=sources;arrivals.id="model-arrivals-v1";arrivals.channels.pop_back();
    for(int j=0;j<8;++j)arrivals.channels.push_back({"R"+std::to_string(j),"Late arrival",-157.5+j*45,j%2?25.:-25.,1,false});
}
std::vector<RetargetableBrirConvolver::Response> TrackedBrirFieldDesign::decoder(const ListenerRotation& rotation)const
{
    std::vector<RetargetableBrirConvolver::Response> result;result.reserve(arrivals.channels.size());
    if(measuredDirect)
    {
        if(!rotation.valid())return {};
        for(const auto& direction:arrivals.channels)
        {
            const double az=direction.azimuthDegrees*pi/180,el=direction.elevationDegrees*pi/180;
            const auto local=rotation.inverse().apply({std::cos(az)*std::cos(el),std::sin(az)*std::cos(el),std::sin(el)});
            const auto q=measuredDirect->query(std::atan2(local[1],local[0])*180/pi,std::asin(std::clamp(local[2],-1.,1.))*180/pi);
            if(!q)return {};result.push_back({q.response.ears});
        }
        return result;
    }
    if(hrtf->interpolation()==SphericalHrtfBank::Interpolation::calibratedMinimumPhase)
    {
        // Cold/control rendering owns one serial context. A shared const design
        // never retains mutable scratch or starts runtime query workers.
        CausalTrackingHrtf context;
        for(const auto& direction:arrivals.channels)
        {auto q=hrtf->queryWorld(direction.azimuthDegrees,direction.elevationDegrees,rotation,context);if(!q)return {};result.push_back({std::move(q.response.ears)});}
        return result;
    }
    for(const auto& direction:arrivals.channels)
    {auto q=hrtf->queryWorld(direction.azimuthDegrees,direction.elevationDegrees,rotation);if(!q)return {};result.push_back({std::move(q.response.ears)});}return result;
}
struct TrackedBrirField::QueryPool
{
    using Filters=std::vector<RetargetableBrirConvolver::Response>;
    const TrackedBrirFieldDesign& design;
    const std::atomic<bool>& outerStop;
    const std::atomic<std::uint64_t>& requested;
    std::array<std::unique_ptr<CausalTrackingHrtf>,2> contexts;
    std::array<std::thread,2> children;
    Filters filters{32}; // Fixed order/capacities; children write disjoint halves.
    std::array<bool,2> succeeded{};
    std::mutex mutex;
    std::condition_variable ready,finished;
    ListenerRotation rotation;
    std::uint64_t epoch=0,generation=0;
    int done=2;
    bool stopping=false;
    std::atomic<std::uint64_t> batches{0},retries{0},publishedGeneration{0};
    std::size_t retained=0;

    QueryPool(const TrackedBrirFieldDesign& d,const std::atomic<bool>& s,
              const std::atomic<std::uint64_t>& g):design(d),outerStop(s),requested(g)
    {
        if(d.arrivals.channels.size()!=32||d.hrtf->support()!=CausalTrackingHrtf::support)
            throw std::runtime_error("Calibrated tracking needs 32 arrivals and full 8192 support.");
        for(auto& context:contexts)context=std::make_unique<CausalTrackingHrtf>();
        for(auto& response:filters)for(auto& ear:response.ears)ear.resize(CausalTrackingHrtf::support);
        retained=sizeof(*this)+filters.capacity()*sizeof(Filters::value_type);
        for(const auto& response:filters)for(const auto& ear:response.ears)retained+=ear.capacity()*sizeof(float);
        for(const auto& context:contexts)retained+=context->retainedBytes();
        try{for(int i=0;i<2;++i)children[(size_t)i]=std::thread([this,i]{work(i);});}
        catch(...){stopChildren();throw;}
    }
    ~QueryPool(){stopChildren();}
    bool cancelled(std::uint64_t g)const noexcept
    {return outerStop.load(std::memory_order_acquire)||requested.load(std::memory_order_acquire)!=g;}
    void work(int index)
    {
        std::uint64_t seen=0;
        for(;;)
        {
            ListenerRotation pose;std::uint64_t g;
            {std::unique_lock lock(mutex);ready.wait(lock,[&]{return stopping||epoch!=seen;});
                if(stopping)return;seen=epoch;pose=rotation;g=generation;}
            bool complete=true;
            try
            {
                for(int port=index*16;port<(index+1)*16;++port)
                {
                    if(cancelled(g)){complete=false;break;}
                    const auto& direction=design.arrivals.channels[(size_t)port];
                    auto q=design.hrtf->queryWorld(direction.azimuthDegrees,direction.elevationDegrees,pose,*contexts[(size_t)index]);
                    if(!q||cancelled(g)){complete=false;break;}
                    for(int ear=0;ear<2;++ear)
                    {
                        const auto& input=q.response.ears[(size_t)ear];
                        if(input.size()!=CausalTrackingHrtf::support){complete=false;break;}
                        std::copy(input.begin(),input.end(),filters[(size_t)port].ears[(size_t)ear].begin());
                    }
                    if(!complete)break;
                }
            }
            catch(...){complete=false;} // Every dispatched child still acknowledges.
            {std::lock_guard lock(mutex);succeeded[(size_t)index]=complete;++done;}
            finished.notify_one();
        }
    }
    const Filters* run(const ListenerRotation& pose,std::uint64_t g)
    {
        if(cancelled(g))return nullptr;
        {std::lock_guard lock(mutex);
            if(stopping||done!=2)throw std::logic_error("Calibrated query pool requires one coordinator.");
            rotation=pose;generation=g;succeeded={};done=0;++epoch;++batches;}
        ready.notify_all();
        // Deliberately drain BOTH children even after cancellation/failure. No
        // partial batch can escape or be overwritten by the next transaction.
        {std::unique_lock lock(mutex);finished.wait(lock,[&]{return done==2;});
            if(!succeeded[0]||!succeeded[1]||cancelled(g))return nullptr;}
        return &filters;
    }
    void stopChildren()
    {
        // Only after the sole outer coordinator drained/joined (or constructor
        // failure before any dispatch). Never invoked under the pool mutex.
        {std::lock_guard lock(mutex);stopping=true;}
        ready.notify_all();
        for(auto& child:children)if(child.joinable())child.join();
    }
};
TrackedBrirField::TrackedBrirField()=default;
TrackedBrirField::~TrackedBrirField()
{
    // Lifecycle owner has quiesced ingress/audio. Keep children available until
    // the outer coordinator's in-flight barrier has drained and it has joined.
    stop.store(true,std::memory_order_release);
    if(worker.joinable())worker.join();
    queryPool.reset();
}
void TrackedBrirField::prepareCalibratedQueryPool()
{
    if(!queryPool&&design&&design->hrtf&&design->hrtf->interpolation()==SphericalHrtfBank::Interpolation::calibratedMinimumPhase)
        queryPool=std::make_unique<QueryPool>(*design,stop,requested);
}
const std::vector<RetargetableBrirConvolver::Response>* TrackedBrirField::decodeCalibrated(
    const ListenerRotation& rotation,std::uint64_t generation)
{return queryPool?queryPool->run(rotation,generation):nullptr;}
std::array<std::uint64_t,3> TrackedBrirField::calibratedQueryStats()const noexcept
{return queryPool?std::array<std::uint64_t,3>{queryPool->batches.load(),queryPool->retries.load(),queryPool->publishedGeneration.load()}:std::array<std::uint64_t,3>{};}
void TrackedBrirField::recordTerminalFailure(std::uint64_t generation)noexcept
{failedGeneration.store(generation,std::memory_order_release);++failures;}
bool TrackedBrirField::prepare(std::shared_ptr<const TrackedBrirFieldDesign> next,int maximumBlock,juce::String& error,bool startWorker)
{
    if(design||!next||!(*next)){error="Invalid or already prepared tracked BRIR field.";return false;}
    if(next->physicalXtc)
    {
        if(!validPhysicalCell(*next->physicalXtc,*next->physicalXtc))
        {error="Physical tracking requires a finite complete linear C bank.";return false;}
        size_t longest=0;for(const auto& taps:next->physicalXtc->taps)longest=std::max(longest,taps.size());
        if(longest+(size_t)next->decoderSupport()-1>(size_t)RetargetableBrirConvolver::maximumTaps)
        {error="Physical tracking exceeds full decoder support; no FIR was truncated.";return false;}
        physicalSupportExtra=(int)longest-1;
    }
    std::vector<RetargetableBrirConvolver::Response> initial;
    try{initial=physicalDecoder(next->decoder({}),next->physicalXtc.get(),next->decoderSupport()+physicalSupportExtra);}
    catch(const std::exception& e){error=e.what();return false;}
    std::string why;if(!room.prepare((int)next->sources.channels.size(),24,maximumBlock,next->room,why,false,true,MimoConvolver::TailPolicy::medium)
        ||!late.prepare(8,8,maximumBlock,next->late,why,false,true,MimoConvolver::TailPolicy::medium)
        ||!head.prepareLive(maximumBlock,initial,why)){error=why;return false;}
    if(next->lfeFilter.empty()||next->lfeFilter.size()>8192){error="Invalid tracked LFE support.";return false;}
    for(float x:next->lfeFilter)if(!std::isfinite(x)){error="Nonfinite tracked LFE filter.";return false;}
    for(const auto& p:next->lateInjection)if(p.input<0||p.input>=25||p.output<0||p.output>=8||p.taps.size()!=1||!std::isfinite(p.taps[0])){error="Invalid late injection matrix.";return false;}
    if(!next->lateColour.empty()&&next->lateColour.size()!=25){error="Invalid late source colour count.";return false;}
    for(int i=0;i<25;++i)if(!lateColour[(size_t)i].prepare(next->lateColour.empty()?std::array<double,3>{1,1,1}:next->lateColour[(size_t)i])){error="Invalid passive late source colour.";return false;}
    arrivals.setSize(32,maximumBlock);arrivals.clear();filtered.setSize(25,maximumBlock);lateInput.setSize(8,maximumBlock);
    if(!next->lateColour.empty())lateColoured.setSize(25,maximumBlock);
    alignmentDelay.setSize(32,256);alignmentDelay.clear();
    // The direct head is zero-latency. Tail coefficient 256 is rendered by a
    // convolver whose own 256-sample delay supplies exactly that original delay.
    // Keep all taps; a degenerate zero/one-tap tail needs explicit alignment.
    constexpr int headSize=MimoConvolver::partitionSize;
    std::vector<MimoConvolver::Path> tailPaths;
    if(next->lfeFilter.size()>headSize)
        tailPaths.push_back({0,0,{next->lfeFilter.begin()+headSize,next->lfeFilter.end()}});
    if(!lfeTail.prepare(1,1,maximumBlock,tailPaths,why,false,true)){error=why;return false;}
    lfeTailDelaySamples=tailPaths.empty()?0:headSize-lfeTail.latencySamples();
    if(lfeTailDelaySamples<0||lfeTailDelaySamples>headSize){error="Invalid LFE tail alignment.";return false;}
    lfeTailOutput.setSize(1,maximumBlock);lfeTailOutput.clear();
    lfeHistory.resize(std::min(next->lfeFilter.size(),(size_t)headSize));design=std::move(next);
    head.setLiveGenerationSource(&requested);
    if(startWorker)try
    {
        prepareCalibratedQueryPool();
        worker=std::thread([this]
    {
        ListenerRotation desired;bool pending=false;std::uint64_t generation=0;
        std::shared_ptr<const RmsFirBank> desiredCell;
        std::vector<RetargetableBrirConvolver::Response> completeBatch;
        while(!stop.load(std::memory_order_acquire))
        {
            unsigned r=read.load(std::memory_order_relaxed),w=write.load(std::memory_order_acquire);
            while(r!=w){desired=poses[r];desiredCell=cells[r];generation=poseGenerations[r];r=(r+1)%64u;pending=true;completeBatch.clear();}read.store(r,std::memory_order_release);
            if(pending)
            {
                try
                {
                    if(completeBatch.empty())
                    {
                        if(queryPool)
                        {
                            const auto* decoded=decodeCalibrated(desired,generation);
                            if(decoded)completeBatch=physicalDecoder(*decoded,desiredCell.get(),design->decoderSupport()+physicalSupportExtra);
                        }
                        else completeBatch=physicalDecoder(design->decoder(desired),desiredCell.get(),design->decoderSupport()+physicalSupportExtra);
                    }
                    if(stop.load(std::memory_order_acquire)||generation!=requested.load(std::memory_order_acquire))pending=false;
                    else if(completeBatch.empty()){recordTerminalFailure(generation);pending=false;}
                    else if(head.publishLiveFilters(completeBatch,generation))
                    {pending=false;if(queryPool)queryPool->publishedGeneration.store(generation,std::memory_order_release);publishedGeneration.store(generation,std::memory_order_release);++prepared;}
                    else if(queryPool)++queryPool->retries; // Retain this complete C*HRIR batch on slot pressure.
                }
                catch(...){recordTerminalFailure(generation);pending=false;completeBatch.clear();}
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
    });
    }
    catch(const std::exception& e)
    {stop.store(true,std::memory_order_release);if(worker.joinable())worker.join();queryPool.reset();error=e.what();return false;}
    error.clear();return true;
}
bool TrackedBrirField::enqueueListener(const ListenerRotation& pose)noexcept
{return enqueueListener(pose,hasAcceptedPose?acceptedCell:design?design->physicalXtc:nullptr);}
bool TrackedBrirField::enqueueListener(const ListenerRotation& pose,std::shared_ptr<const RmsFirBank> cell)noexcept
{
    if(stop.load(std::memory_order_acquire)||!design||!pose.valid()||!worker.joinable()){++rejected;return false;}
    if(bool(cell)!=bool(design->physicalXtc)||(cell&&!validPhysicalCell(*cell,*design->physicalXtc)))
    {++rejected;return false;}
    const bool same=hasAcceptedPose&&((pose.w==acceptedPose.w&&pose.x==acceptedPose.x&&pose.y==acceptedPose.y&&pose.z==acceptedPose.z)
        ||(pose.w==-acceptedPose.w&&pose.x==-acceptedPose.x&&pose.y==-acceptedPose.y&&pose.z==-acceptedPose.z));
    if(same&&cell==acceptedCell&&acceptedGeneration==requested.load(std::memory_order_acquire)
        &&failedGeneration.load(std::memory_order_acquire)!=acceptedGeneration)return true;
    const unsigned w=write.load(std::memory_order_relaxed),next=(w+1)%64u;if(next==read.load(std::memory_order_acquire)){++rejected;return false;}
    const auto generation=requested.fetch_add(1,std::memory_order_acq_rel)+1;
    poses[w]=pose;cells[w]=cell;poseGenerations[w]=generation;write.store(next,std::memory_order_release);
    acceptedPose=pose;acceptedCell=std::move(cell);acceptedGeneration=generation;hasAcceptedPose=true;return true;
}
TrackedBrirField::OfflineTiming* TrackedBrirField::exchangeThreadTimingTarget(OfflineTiming* target)noexcept
{auto* previous=offlineTiming;offlineTiming=target;return previous;}
bool TrackedBrirField::process(const float*const* sources,float*const* ears,int samples)noexcept
{
    if(!design||samples<0||samples>arrivals.getNumSamples())return false;
    if(samples>0&&(!ears||!ears[0]||!ears[1]||ears[0]==ears[1]))return false;
    using Clock=std::chrono::steady_clock;auto* timing=offlineTiming;
    const auto started=timing?Clock::now():Clock::time_point{};auto checkpoint=started;
    auto stamp=[&](double OfflineTiming::*member)noexcept
    {if(timing){const auto now=Clock::now();timing->*member=std::chrono::duration<double,std::milli>(now-checkpoint).count();checkpoint=now;}};
    if(timing)
    {
        *timing={};timing->captured=true;timing->samples=samples;
        const auto capacity=head.resources();timing->decoderPartitions=capacity.partitions;timing->decoderSupport=capacity.longestImpulse;timing->decoderBytes=capacity.allocatedBytes;
        timing->roomBytes=room.resources().allocatedBytes;timing->lateBytes=late.resources().allocatedBytes;timing->lfeBytes=lfeTail.resources().allocatedBytes;
        const auto before=head.stats();timing->headPartitionsBefore=before.partitions;timing->transitionsBefore=before.listenerTransitions;
    }
    for(int input=0;input<25;++input)
    {if(sources&&sources[input])filtered.copyFrom(input,0,sources[input],samples);else filtered.clear(input,0,samples);}
    // Process the original LFE before overwriting it with head + delayed tail.
    auto* lfeSamples=filtered.getWritePointer(24);const auto& h=design->lfeFilter;const int length=(int)lfeHistory.size();
    const float* tailInput[]{lfeSamples};
    if(!lfeTail.process(tailInput,1,lfeTailOutput.getArrayOfWritePointers(),1,samples))return false;
    const auto* tail=lfeTailOutput.getReadPointer(0);
    for(int n=0;n<samples;++n)
    {
        lfeHistory[(size_t)lfePosition]=lfeSamples[n];double sum=0;int at=lfePosition;
        for(int k=0;k<length;++k){sum+=(double)h[(size_t)k]*lfeHistory[(size_t)at];if(--at<0)at=length-1;}
        float delayed=tail[n];
        if(lfeTailDelaySamples>0)
        {delayed=lfeTailDelay[(size_t)lfeTailDelayPosition];lfeTailDelay[(size_t)lfeTailDelayPosition]=tail[n];
            if(++lfeTailDelayPosition==lfeTailDelaySamples)lfeTailDelayPosition=0;}
        lfeSamples[n]=(float)(sum+delayed);if(++lfePosition==length)lfePosition=0;
    }
    stamp(&OfflineTiming::lfeMs);
    for(int out=0;out<8;++out)lateInput.clear(out,0,samples);
    if(!design->lateColour.empty())for(int in=0;in<25;++in)
    {const auto* source=filtered.getReadPointer(in);auto* output=lateColoured.getWritePointer(in);for(int n=0;n<samples;++n)output[n]=lateColour[(size_t)in].process(source[n]);}
    const auto& sendSource=design->lateColour.empty()?filtered:lateColoured;
    for(const auto& path:design->lateInjection)lateInput.addFrom(path.output,0,sendSource,path.input,0,samples,path.taps[0]);
    stamp(&OfflineTiming::sendMs);
    if(!room.process(filtered.getArrayOfReadPointers(),25,arrivals.getArrayOfWritePointers(),24,samples))return false;
    stamp(&OfflineTiming::roomMs);
    if(!late.process(lateInput.getArrayOfReadPointers(),8,arrivals.getArrayOfWritePointers()+24,8,samples))return false;
    stamp(&OfflineTiming::lateMs);
    const int roomDelay=room.latencySamples(),lateDelay=late.latencySamples(),common=std::max(roomDelay,lateDelay);
    if(roomDelay!=lateDelay)for(int n=0;n<samples;++n)
    {
        for(int c=0;c<32;++c)if((c<24?roomDelay:lateDelay)<common)
        {auto* lane=arrivals.getWritePointer(c);auto* ring=alignmentDelay.getWritePointer(c);const float value=lane[n];lane[n]=ring[alignmentPosition];ring[alignmentPosition]=value;}
        if(++alignmentPosition==256)alignmentPosition=0;
    }
    stamp(&OfflineTiming::alignmentMs);
    const bool ok=head.process(arrivals.getArrayOfReadPointers(),32,ears,samples);
    stamp(&OfflineTiming::decoderMs);
    if(timing)
    {
        timing->totalMs=std::chrono::duration<double,std::milli>(checkpoint-started).count();timing->completed=ok;
        const auto after=head.stats();timing->headPartitionsAfter=after.partitions;timing->transitionsAfter=after.listenerTransitions;
        // Additional diagnostic scans happen after all timed stage boundaries.
        // They never alter the original input/history or suppress small values.
        for(int input=0;input<25;++input)if(sources&&sources[input])
            for(int n=0;n<samples;++n)if(sources[input][n]!=0.f){timing->sourceNonzeroMask|=std::uint32_t{1}<<input;break;}
        for(int input=0;input<32;++input)
            for(int n=0;n<samples;++n)if(arrivals.getReadPointer(input)[n]!=0.f){timing->arrivalNonzeroMask|=std::uint32_t{1}<<input;break;}
    }
    applied.store(head.stats().listenerTransitions,std::memory_order_relaxed);return ok;
}
void TrackedBrirField::reset()noexcept{room.reset();late.reset();lfeTail.reset();head.reset();arrivals.clear();filtered.clear();lateInput.clear();lateColoured.clear();for(auto& colour:lateColour)colour.reset();lfeTailOutput.clear();alignmentDelay.clear();alignmentPosition=0;std::fill(lfeHistory.begin(),lfeHistory.end(),0.f);lfePosition=0;lfeTailDelay.fill(0);lfeTailDelayPosition=0;}
TrackedBrirField::RetainedMemoryReport TrackedBrirField::retainedMemoryReport()const noexcept
{
    RetainedMemoryReport report;
    auto& runtime=report.runtime;runtime.identity=this;
    runtime.basis=dspEstimate|logicalBufferPayload|fixedStoragePayload;
    runtime.unknown=allocatorStorage|jucePrivateStorage|runtimeObjectMetadata;
    runtime.add(room.resources().allocatedBytes);runtime.add(late.resources().allocatedBytes);
    runtime.add(lfeTail.resources().allocatedBytes);runtime.add(head.resources().allocatedBytes);
    runtime.addElements(66u*(size_t)arrivals.getNumSamples(),sizeof(float));
    // Preserve the legacy alignment/history accounting, even before prepare;
    // this is an existing estimate, not exact allocated AudioBuffer capacity.
    runtime.addElements(32u*256u,sizeof(float));
    runtime.addElements(lfeHistory.size(),sizeof(float));runtime.add(sizeof(lfeTailDelay));
    runtime.add(sizeof(lateColour));
    runtime.addElements((size_t)lateColoured.getNumChannels()*lateColoured.getNumSamples(),sizeof(float));
    if(queryPool)
    {
        report.poolPrepared=true;runtime.basis|=vectorCapacityPayload;
        runtime.add(sizeof(queryPool));runtime.add(queryPool->retained);
    }
    if(design)
    {
        auto& shared=report.sharedDesign;shared.identity=design.get();
        shared.basis=vectorCapacityPayload;shared.unknown=allocatorStorage|designObjectAndTextMetadata;
        shared.addElements(design->lateColour.capacity(),sizeof(std::array<double,3>));
        shared.addElements(design->lfeFilter.capacity(),sizeof(float));
        if(design->measuredDirect)shared.add(design->measuredDirect->bytes());
        if(design->lateRecipeFingerprint.isNotEmpty())
        {shared.add(128);shared.basis|=conservativeTextEstimate;}
        for(const auto* paths:{&design->room,&design->late,&design->lateInjection})
        {
            shared.addElements(paths->capacity(),sizeof(MimoConvolver::Path));
            for(const auto& path:*paths)shared.addElements(path.taps.capacity(),sizeof(float));
        }
        if(design->hrtf){auto& bank=report.sharedBank;bank.identity=design->hrtf.get();
            bank.basis=bankEstimate;bank.unknown=allocatorStorage|bankObjectAndTextMetadata;bank.add(design->hrtf->bytes());}
    }
    return report;
}
size_t TrackedBrirField::memoryBytes()const noexcept
{
    size_t bytes=room.resources().allocatedBytes+late.resources().allocatedBytes+lfeTail.resources().allocatedBytes+head.resources().allocatedBytes+(size_t)66*arrivals.getNumSamples()*sizeof(float)+32u*256u*sizeof(float)+lfeHistory.size()*sizeof(float)+sizeof(lfeTailDelay);
    bytes+=sizeof(lateColour)+(size_t)lateColoured.getNumChannels()*lateColoured.getNumSamples()*sizeof(float);
    // Fixed after prepare: object/job/lock/thread-handle metadata, two helpers,
    // fixed ordered output capacities. Excludes allocator/OS thread-stack costs,
    // per-child temporary Query outputs and 2*65552-byte LM query stacks.
    if(queryPool)bytes+=sizeof(queryPool)+queryPool->retained;
    if(design){bytes+=(design->hrtf?design->hrtf->bytes():0)+design->lateColour.capacity()*sizeof(std::array<double,3>)+design->lfeFilter.capacity()*sizeof(float);
        if(design->measuredDirect)bytes+=design->measuredDirect->bytes();
        // Conservative metadata storage for the new64hex recipe identity;
        // no change to old-policy accounting and no work in process().
        if(design->lateRecipeFingerprint.isNotEmpty())bytes+=128;
        for(const auto* paths:{&design->room,&design->late,&design->lateInjection}){bytes+=paths->capacity()*sizeof(MimoConvolver::Path);for(const auto& path:*paths)bytes+=path.taps.capacity()*sizeof(float);}}return bytes;
}
}
