#include "ItdGeometryEstimate.h"
#include "FftPlanCache.h"
#include "Xtc/SharedDummyHead/RigidSphereHrtf.h"
#include <complex>

namespace xtc::spatial
{
namespace
{
constexpr double pi=juce::MathConstants<double>::pi;
using Z=std::complex<double>;
std::array<double,13> frequencies()
{std::array<double,13> f{};for(int i=0;i<13;++i)f[(size_t)i]=std::lround((300+i*100)*8192./48000)*48000/8192.;return f;}
double delay(const std::array<Z,13>& cross)
{
    const auto f=frequencies();double previous=0,unwrapped=0,x=0,y=0,xx=0,xy=0;
    for(int i=0;i<13;++i)
    {
        if(!std::isfinite(cross[(size_t)i].real())||!std::isfinite(cross[(size_t)i].imag())||std::abs(cross[(size_t)i])<1.e-20)return std::numeric_limits<double>::quiet_NaN();
        const double phase=std::arg(cross[(size_t)i]);unwrapped=i?unwrapped+std::remainder(phase-previous,2*pi):phase;previous=phase;
        x+=f[(size_t)i];y+=unwrapped;xx+=f[(size_t)i]*f[(size_t)i];xy+=f[(size_t)i]*unwrapped;
    }
    return -(13*xy-x*y)/(13*xx-x*x)*48000/(2*pi);
}
double predicted(double cosine,double radius,double range)
{
    std::array<Z,13> cross{};const auto f=frequencies();
    for(int i=0;i<13;++i)
    {const auto l=shared_dummy_head::rigidSphereResponse(f[(size_t)i],radius,range,cosine),r=shared_dummy_head::rigidSphereResponse(f[(size_t)i],radius,range,-cosine);cross[(size_t)i]=r*std::conj(l);}
    return delay(cross);
}
}
ItdGeometryEstimate estimateItdGeometry(const std::vector<StereoBrir>& measured,double window,const std::function<bool()>& cancel)
{
    ItdGeometryEstimate result;
    try
    {
        struct Row{double cosine,range,itd;};std::vector<Row> rows;
        const auto cancelled=[&]{if(cancel&&cancel())throw std::runtime_error("ITD geometry estimate cancelled.");};
        if(!std::isfinite(window)||window<.5||window>10)throw std::runtime_error("Invalid ITD direct window.");
        const auto& fft=FftPlanCache::get(13);using F=std::complex<float>;std::vector<F> time(8192),left(8192),right(8192);
        const auto f=frequencies();double minCos=1,maxCos=-1;
        for(const auto& h:measured)
        {
            cancelled();if(h.direction.lowFrequencyEffects||h.sampleRate!=48000)continue;
            const auto l=detectBrirDirectArrival(h.ears[0],12,cancel),r=detectBrirDirectArrival(h.ears[1],12,cancel);if(!l||!r)continue;
            const int start=std::max(0,std::min(l.peakSample,r.peakSample)-128),end=std::max(l.peakSample,r.peakSample)+(int)std::ceil(window*48);
            if(end-start>=8192)continue;
            for(int ear=0;ear<2;++ear)
            {
                std::fill(time.begin(),time.end(),F{});
                for(int n=start;n<=end&&n<(int)h.ears[(size_t)ear].size();++n)
                {const float fade=n>end-16?(float)(.5+.5*std::cos(pi*(n-(end-16))/16.)):1.f;time[(size_t)(n-start)]=h.ears[(size_t)ear][(size_t)n]*fade;}
                fft.perform(time.data(),ear==0?left.data():right.data(),false);
            }
            std::array<Z,13> cross{};for(int i=0;i<13;++i){const int k=(int)std::lround(f[(size_t)i]*8192/48000);cross[(size_t)i]=(Z)right[(size_t)k]*std::conj((Z)left[(size_t)k]);}
            const double itd=delay(cross),cosine=std::sin(h.direction.azimuthDegrees*pi/180)*std::cos(h.direction.elevationDegrees*pi/180);
            if(!std::isfinite(itd)||std::abs(itd)>96||!std::isfinite(cosine)||h.direction.distanceMetres<.5)continue;
            rows.push_back({cosine,h.direction.distanceMetres,itd});minCos=std::min(minCos,cosine);maxCos=std::max(maxCos,cosine);
        }
        result.observations=(int)rows.size();
        if(rows.size()<6||minCos>-.3||maxCos<.3){result.detail="ITD size unavailable: need at least six diverse known left/right direct responses; manual acoustic size retained.";return result;}
        std::array<double,61> losses{},offsets{};
        for(int grid=0;grid<=60;++grid)
        {
            cancelled();std::vector<double> residuals;for(const auto& row:rows)residuals.push_back(row.itd-predicted(row.cosine,(10+grid*.25)*.005,row.range));
            auto sorted=residuals;std::sort(sorted.begin(),sorted.end());double offset=sorted[sorted.size()/2];
            for(int pass=0;pass<4;++pass){double sum=0,weights=0;for(double x:residuals){const double w=std::min(1.,.75/std::max(1.e-12,std::abs(x-offset)));sum+=w*x;weights+=w;}offset=sum/weights;}
            offsets[(size_t)grid]=offset;for(double x:residuals){const double e=std::abs(x-offset);losses[(size_t)grid]+=(e<=.75?e*e:1.5*e-.5625)/rows.size();}
        }
        const int best=(int)std::distance(losses.begin(),std::min_element(losses.begin(),losses.end()));
        result.diameterCm=10+best*.25;result.offsetSamples=offsets[(size_t)best];result.residualSamples=std::sqrt(losses[(size_t)best]);
        int low=best,high=best;while(low>0&&losses[(size_t)(low-1)]<=losses[(size_t)best]+.0625)--low;while(high<60&&losses[(size_t)(high+1)]<=losses[(size_t)best]+.0625)++high;
        result.minimumCm=10+low*.25;result.maximumCm=10+high*.25;
        result.reliable=best>0&&best<60&&result.residualSamples<1.5&&result.maximumCm-result.minimumCm<=3&&std::abs(result.offsetSamples)<24;
        result.detail=juce::String(result.reliable?"Estimated effective acoustic diameter ":"Low-confidence acoustic diameter ")+juce::String(result.diameterCm,2)+" cm, sensitivity interval "+juce::String(result.minimumCm,2)+".."+juce::String(result.maximumCm,2)+" cm; residual "+juce::String(result.residualSamples,3)+" samples. Describes the BRIR donor, not measured listener anatomy or camera scale.";
    }
    catch(const std::exception& e){result.reliable=false;result.detail=e.what();}
    return result;
}
}
