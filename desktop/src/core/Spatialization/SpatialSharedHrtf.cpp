#include "SpatialSharedHrtf.h"
#include "FftPlanCache.h"
#include "Xtc/SharedDummyHead/GeometrySharedHrtf.h"
#include "Xtc/SharedDummyHead/SharedDummyHeadSofaSource.h"

#include <algorithm>
#include <cmath>
#include <complex>
#include <map>
#include <set>
#include <stdexcept>
#include <tuple>

namespace xtc::spatial
{
namespace
{
using namespace shared_dummy_head;
using Z = std::complex<double>;
constexpr int fftSize = geometrySharedFftSize;
constexpr double sampleRate = geometrySharedSampleRate, guard = geometrySharedCommonDelaySamples;
constexpr double pi = juce::MathConstants<double>::pi;

void require(bool ok,const juce::String& message)
{if(!ok)throw std::runtime_error(message.toStdString());}
void cancel(const std::function<bool()>& callback)
{if(callback&&callback())throw std::runtime_error("Shared multichannel HRTF generation cancelled.");}
double wrap(double angle)
{angle=std::remainder(angle,360.0);return angle<=-180?angle+360:angle;}
int wrapNode(int angle)
{if(angle<=-180)angle+=360;if(angle>180)angle-=360;return angle;}

SofaSource interpolationSource(const SofaSource& full,int elevation,double azimuth)
{
    // The public evaluator validates every supplied sample for every bin. Keep
    // exactly the two needed reviewed nodes after validating the full ring once,
    // avoiding repeated scans of 72 unrelated directions without duplicating DSP.
    SofaSource source;
    source.sampleRate=full.sampleRate;source.irLength=full.irLength;
    source.measurementDistanceMetres=full.measurementDistanceMetres;
    source.auditedPeakAligned=full.auditedPeakAligned;
    const auto& ring=full.responsesByElevationAndAzimuthDeg.at(elevation);
    const int lower=wrapNode((int)std::floor(azimuth/5.0)*5),upper=wrapNode(lower+5);
    for(int angle:{lower,upper})
    {
        const auto found=ring.find(angle);
        require(found!=ring.end(),"Shared HRTF is missing a required 5-degree interpolation node.");
        source.responsesByElevationAndAzimuthDeg[elevation].emplace(angle,found->second);
    }
    return source;
}
}

PreparedSpatialBrir buildSpatialSharedHrtfs(const SpatialLayout& layout,const SpatialSharedHrtfSettings& settings,
                                            const std::function<bool()>& shouldCancel)
{
    if(shouldCancel&&shouldCancel())
    {PreparedSpatialBrir r;r.error="Shared multichannel HRTF generation cancelled.";return r;}
    const auto loaded=shared_dummy_head::loadBuiltInSofaSource();
    if(!loaded){PreparedSpatialBrir r;r.error=loaded.error;return r;}
    return buildSpatialSharedHrtfs(loaded.source,layout,settings,shouldCancel);
}

PreparedSpatialBrir buildSpatialSharedHrtfs(std::shared_ptr<const shared_dummy_head::SofaSource> source,
                                            const SpatialLayout& layout,const SpatialSharedHrtfSettings& settings,
                                            const std::function<bool()>& shouldCancel)
{
    PreparedSpatialBrir result;
    try
    {
        require(source!=nullptr,"Shared HRTF 5128 source is unavailable.");
        const auto layoutError=validateLayout(layout);
        require(layoutError.empty(),juce::String(layoutError));
        require(std::isfinite(settings.earSpacingCm)&&settings.earSpacingCm>=10&&settings.earSpacingCm<=25,
                "Shared HRTF ear spacing must be 10–25 cm.");
        require(settings.earReference==1||settings.earReference==2,"Shared HRTF ear reference must be left or right.");
        require(settings.templateTiming==0||settings.templateTiming==1,"Shared HRTF template timing policy is invalid.");
        if(settings.commonDistanceMetres)
            require(std::isfinite(*settings.commonDistanceMetres)&&*settings.commonDistanceMetres>settings.earSpacingCm*.005,
                    "Shared HRTF source distance must be finite and outside the head radius.");
        std::set<int> elevations;
        for(const auto& direction:layout.channels)
        {
            cancel(shouldCancel);
            if(direction.isLfe)continue;
            const int elevation=(int)std::lround(direction.elevationDegrees);
            require(std::abs(direction.elevationDegrees-elevation)<1e-9&&(elevation==-30||elevation==0||elevation==30),
                "Shared 5128 HRTF does not cover "+juce::String(direction.id)+" at elevation "+juce::String(direction.elevationDegrees,1)
                +" deg. Only -30/0/+30 deg are reviewed. Choose a supported listening layout or measured BRIRs.");
            require(source->responsesByElevationAndAzimuthDeg.count(elevation)!=0,
                    "Shared HRTF source lacks the requested reviewed elevation ring.");
            require(source->responsesByElevationAndAzimuthDeg.at(elevation).size()==72,
                    "Shared HRTF requires all 72 reviewed 5-degree azimuth nodes.");
            elevations.insert(elevation);
        }
        shared_dummy_head::TrackingSettings geometry;
        geometry.acousticModel=2;geometry.earSpacingCm=settings.earSpacingCm;
        geometry.hrtfEarReference=settings.earReference;geometry.templateTiming=settings.templateTiming;
        for(int elevation:elevations)
        {
            geometry.hrtfElevationDegrees=elevation;
            const auto checked=evaluateGeometrySharedDirectionSpectrum(*source,geometry,0.0,0.0,
                source->measurementDistanceMetres,0.0,settings.earReference-1);
            require((bool)checked,checked.error);
        }
        using Key=std::tuple<int,double,double>;
        std::map<Key,std::vector<float>> rendered;
        const auto& fft=FftPlanCache::get(12);
        std::vector<std::complex<float>> bins((std::size_t)fftSize),time((std::size_t)fftSize);
        result.commonHeadCentreSample=guard;
        for(const auto& point:layout.channels)
        {
            cancel(shouldCancel);
            const double distance=settings.commonDistanceMetres.value_or(point.distanceMetres);
            require(std::isfinite(distance)&&distance>settings.earSpacingCm*.005,
                    "Shared HRTF direction distance is invalid or inside the head.");
            StereoBrir response;
            response.direction={juce::String(point.id),point.azimuthDegrees,point.elevationDegrees,distance,point.isLfe};
            BrirTimingReport timing;timing.directionId=juce::String(point.id);
            timing.estimatedHeadCentreSample=guard;
            timing.warning="Generated 5128 model; the 512-sample value is a common computational guard, not measured absolute timing.";
            if(point.isLfe)
            {
                for(auto& ear:response.ears){ear.assign(fftSize,0.0f);ear[(std::size_t)guard]=1.0f;}
                timing.warning="LFE is a non-positional unity delta at the common guard; no HRTF or implicit LFE gain.";
            }
            else for(int ear=0;ear<2;++ear)
            {
                const int elevation=(int)std::lround(point.elevationDegrees);
                geometry.hrtfElevationDegrees=elevation;
                const int selectedEar=settings.earReference-1;
                // Existing one-ear mirroring equivalence permits symmetric
                // directions to share an exact FIR, rather than recomputing it.
                const double azimuth=wrap(ear==selectedEar?point.azimuthDegrees:-point.azimuthDegrees);
                const Key key{elevation,azimuth,distance};
                if(const auto found=rendered.find(key);found!=rendered.end())
                {response.ears[(std::size_t)ear]=found->second;continue;}
                const auto thin=interpolationSource(*source,elevation,azimuth);
                const double cosine=(selectedEar==0?1.0:-1.0)*std::sin(azimuth*pi/180.0)*std::cos(elevation*pi/180.0);
                const double propagation=(distance-source->measurementDistanceMetres)/343.0;
                for(const auto&[angle,node]:thin.responsesByElevationAndAzimuthDeg.at(elevation))
                {
                    const double delay=(selectedEar==0?node.leftDelaySeconds:node.rightDelaySeconds)
                        +(settings.templateTiming==1?geometrySharedTemplateTimingSeconds(angle,elevation,source->measurementDistanceMetres):0.0);
                    const double shift=guard+(delay+propagation)*sampleRate;
                    const double margin=2.0*(settings.earSpacingCm*.005+geometrySharedReferenceRadiusMetres)*sampleRate/343.0;
                    require(std::isfinite(shift)&&shift-margin>=64&&shift+margin+source->irLength<=fftSize-512,
                            "Shared HRTF propagation/template delay exceeds its fixed causal support.");
                }
                for(int k=0;k<=fftSize/2;++k)
                {
                    if(k%64==0)cancel(shouldCancel);
                    const double hz=(double)k*sampleRate/fftSize;
                    const auto evaluated=evaluateGeometrySharedDirectionSpectrum(thin,geometry,hz,azimuth,distance,cosine,selectedEar);
                    require((bool)evaluated,evaluated.error);
                    const double taper=hz<=20000?1.0:.5+.5*std::cos(pi*(hz-20000.0)/4000.0);
                    const auto value=evaluated.response*std::polar(taper,-2.0*pi*hz*guard/sampleRate);
                    require(std::isfinite(value.real())&&std::isfinite(value.imag()),"Shared HRTF spectrum is nonfinite.");
                    bins[(std::size_t)k]={(float)value.real(),k==0||k==fftSize/2?0.0f:(float)value.imag()};
                    if(k>0&&k<fftSize/2)bins[(std::size_t)(fftSize-k)]=std::conj(bins[(std::size_t)k]);
                }
                fft.perform(bins.data(),time.data(),true);
                std::vector<float> impulse((std::size_t)fftSize);double energy=0,edge=0;
                for(int k=0;k<fftSize;++k)
                {
                    const float v=time[(std::size_t)k].real();require(std::isfinite(v),"Shared HRTF impulse is nonfinite.");
                    impulse[(std::size_t)k]=v;energy+=(double)v*v;
                    if(k<64||k>=fftSize-512)edge+=(double)v*v;
                }
                require(std::isfinite(energy)&&energy>0&&edge/energy<=1e-6,
                        "Shared HRTF FIR edge energy exceeds -60 dB; fixed causal support is insufficient.");
                rendered.emplace(key,impulse);response.ears[(std::size_t)ear]=std::move(impulse);
            }
            result.responses.push_back(std::move(response));result.timing.push_back(std::move(timing));
        }
        return result;
    }
    catch(const std::exception& e)
    {result.responses.clear();result.timing.clear();result.error=juce::String(e.what());return result;}
}
} // namespace xtc::spatial
