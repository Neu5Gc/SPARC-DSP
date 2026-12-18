#include "EarlyTemporalTransport.h"
#include <algorithm>
#include <cmath>
#include <limits>
#include <numeric>
#include <stdexcept>

namespace xtc::spatial
{
namespace
{
RoomVector subtract(RoomVector a,const RoomVector& b){for(size_t k=0;k<3;++k)a[k]-=b[k];return a;}
double dot(const RoomVector& a,const RoomVector& b){return a[0]*b[0]+a[1]*b[1]+a[2]*b[2];}
double norm(const RoomVector& a){return std::sqrt(dot(a,a));}
RoomVector cross(const RoomVector& a,const RoomVector& b){return {a[1]*b[2]-a[2]*b[1],a[2]*b[0]-a[0]*b[2],a[0]*b[1]-a[1]*b[0]};}
struct Cell{double power=0,time=0;RoomVector point{},direction{};};
void require(bool ok,const char* message){if(!ok)throw std::runtime_error(message);}
void checkpoint(const std::function<bool()>& cancel)
{if(cancel&&cancel())throw std::runtime_error("Temporal diffusion preparation cancelled.");}
constexpr double residualLimit=1e-6,tailLimit=2.5e-7;
constexpr double unitRoundoff=std::numeric_limits<double>::epsilon()*.5;
double gamma(double operations)
{const double value=operations*unitRoundoff;require(value<1,"Temporal rounding-model overflow.");return value/(1-value);}
double allpassVariance(const std::array<int,4>& delays,double gain)
{
    double variance=0;
    for(int a:delays)for(int b:delays)if(a>0&&b>0)
    {
        const int exponent=(a+b)/std::gcd(a,b);
        const double ratio=std::pow(-gain,exponent);
        variance+=2.*a*b*ratio/(1-ratio);
    }
    require(std::isfinite(variance)&&variance>=0,"Invalid temporal diffusion variance.");return variance;
}
struct PrefixBounds{int echoes=0,samples=1;double tail=0,timeTail=0;};
PrefixBounds prefixBounds(const TemporalDiffusionPlan& plan,const std::function<bool()>& cancel)
{
    require(plan.version==1&&std::isfinite(plan.sampleRate)&&plan.sampleRate>=8000&&plan.sampleRate<=192000
        &&std::isfinite(plan.onsetExcessSamples)&&plan.onsetExcessSamples>=0&&plan.onsetExcessSamples<131072
        &&std::isfinite(plan.targetMeanSpreadSamples)&&plan.targetMeanSpreadSamples>=0&&plan.targetMeanSpreadSamples<131072
        &&std::isfinite(plan.targetVarianceSamples2)&&plan.targetVarianceSamples2>=0&&plan.targetVarianceSamples2<=131072.*131072.
        &&std::isfinite(plan.gain)&&plan.gain>=0&&plan.gain<=.9
        &&plan.maximumCompleteSupport>=1&&plan.maximumCompleteSupport<=131072
        &&plan.followingSupportSamples>=0&&plan.followingSupportSamples<131072,
        "Invalid temporal diffusion plan.");
    int sum=0,active=0;for(int d:plan.delaysSamples)
    {require(d>=0&&d<=131071,"Invalid temporal section delay.");sum+=d;active+=(d>0);}
    require(sum<=131071,"Temporal delay sum exceeds bounded support.");
    PrefixBounds bounds;
    if(active)
    {
        const double g=plan.gain,sectionL1=1+2*g;
        bool found=false;
        for(int k=1;k<=512;++k)
        {
            checkpoint(cancel);double retained=1,retainedTime=0,tail=0,timeTail=0;
            const double sectionTail=(1+g)*std::pow(g,k);
            for(int d:plan.delaysSamples)if(d>0)
            {
                const double sectionTime=d*(1+g)/(1-g);
                const double sectionTimeTail=sectionTail*d*(k+1/(1-g));
                timeTail=timeTail*sectionL1+tail*sectionTime+retainedTime*sectionTail+retained*sectionTimeTail;
                tail=tail*sectionL1+retained*sectionTail;
                retainedTime=retainedTime*(sectionL1-sectionTail)+retained*(sectionTime-sectionTimeTail);
                retained*=sectionL1-sectionTail;
            }
            require(std::isfinite(tail)&&std::isfinite(timeTail)&&tail>=0&&timeTail>=0,"Temporal tail bound overflow.");
            if(tail<=tailLimit)
            {
                // Check the product before narrowing it, even for edited plans.
                const auto samples=1LL+(long long)k*sum;
                require(samples<=131072,"Complete temporal kernel exceeds selected support.");
                bounds={k,(int)samples,tail,timeTail};found=true;break;
            }
        }
        require(found,"Temporal tail does not meet the fixed residual bound.");
    }
    require(std::ceil(plan.onsetExcessSamples)+bounds.samples+plan.followingSupportSamples<=plan.maximumCompleteSupport,
        "Complete temporal onset/kernel/following support exceeds selected support.");
    return bounds;
}
}
EarlyTemporalTransport integrateEarlyTemporalTransport(const RoomSurface& surface,
    const RoomVector& source,const RoomVector& receiver,const PerceptualRoomSettings& settings,
    double sampleRate,int maximumSamples,int grid,PerceptualBeamLawV1 law,const std::function<bool()>& cancel)
{
    auto check=[&]{if(cancel&&cancel())throw std::runtime_error("Temporal Early transport cancelled.");};
    require(std::isfinite(sampleRate)&&sampleRate>=8000&&sampleRate<=192000
        &&maximumSamples>=1&&maximumSamples<=131072&&grid>=4&&grid<=512&&grid%4==0,
        "Invalid bounded temporal transport grid/rate/support.");
    check();
    // Reuse the public geometry validation (including derived overflow and
    // degenerate/back-side cases) without altering the frozen transport API.
    // This16cell pass is not used to estimate mass or normalize our quadrature.
    const auto validation=perceptualBeamTransportV1(surface,source,receiver,settings,
        law,4,cancel);
    (void)validation;
    EarlyTemporalTransport result;result.surface=surface;result.source=source;result.receiver=receiver;
    result.sampleRate=sampleRate;result.maximumSamples=maximumSamples;result.quadratureGrid=grid;
    result.beamLaw=law;
    result.directDistance=norm(subtract(source,receiver));
    require(std::isfinite(result.directDistance)&&result.directDistance>=.5&&result.directDistance<=50,
        "Temporal transport requires .5..50 m direct distance.");
    if(surface.halfWidth==0||surface.halfHeight==0
        ||dot(subtract(source,surface.centre),surface.normal)<=0
        ||dot(subtract(receiver,surface.centre),surface.normal)<=0)return result;
    const auto vertical=cross(surface.normal,surface.horizontal);
    const double area=4*surface.halfWidth*surface.halfHeight/(grid*grid);
    std::array<std::vector<Cell>,8> cells;
    for(auto& patch:cells)patch.reserve((size_t)grid*grid/8);
    for(int y=0;y<grid;++y)
    {
        check();
        for(int x=0;x<grid;++x)
        {
            const double horizontal=(-1+(2.*x+1)/grid)*surface.halfWidth;
            const double height=(-1+(2.*y+1)/grid)*surface.halfHeight;
            Cell cell;for(size_t k=0;k<3;++k)cell.point[k]=surface.centre[k]+horizontal*surface.horizontal[k]+height*vertical[k];
            const double geometry=perceptualDiffusePower(surface,source,receiver,cell.point,area);
            const double beam=law==PerceptualBeamLawV1::legacy?perceptualSourceGain(source,cell.point,settings)
                :perceptualSourceGainV1(source,cell.point,settings);
            cell.power=geometry*beam*beam;
            require(std::isfinite(geometry)&&geometry>=0&&std::isfinite(cell.power)&&cell.power>=0&&beam>=0&&beam<=1,
                "Non-finite temporal transport power.");
            result.geometricPower+=geometry;
            if(cell.power==0)continue;
            cell.direction=subtract(cell.point,receiver);const double receiveDistance=norm(cell.direction);
            const double distance=norm(subtract(source,cell.point))+receiveDistance;
            cell.time=(distance-result.directDistance)*(sampleRate/343.);
            require(std::isfinite(cell.time)&&cell.time>=0&&std::ceil(cell.time)<maximumSamples
                &&std::isfinite(receiveDistance)&&receiveDistance>=.25,
                "Complete temporal arrival exceeds support or has invalid geometry.");
            for(auto& v:cell.direction)v/=receiveDistance;
            cells[(size_t)((y/(grid/2))*4+x/(grid/4))].push_back(cell);
        }
    }
    for(size_t j=0;j<8;++j)
    {
        check();auto& samples=cells[j];auto& patch=result.patches[j];if(samples.empty())continue;
        std::stable_sort(samples.begin(),samples.end(),[](const auto& a,const auto& b){return a.time<b.time;});
        check();patch.minimumExcessSamples=samples.front().time;patch.maximumExcessSamples=samples.back().time;
        patch.firstSample=(int)std::floor(patch.minimumExcessSamples);
        patch.bins.resize((size_t)((int)std::ceil(patch.maximumExcessSamples)-patch.firstSample+1));
        double moment=0;
        for(size_t i=0;i<samples.size();++i)
        {
            if(i%1024==0)check();const auto& cell=samples[i];
            patch.power+=cell.power;moment+=cell.power*cell.time;
            const int n=(int)std::floor(cell.time);const double fraction=cell.time-n;
            patch.gridVarianceAddedSamples2+=cell.power*fraction*(1-fraction);
            for(int side=0;side<2;++side)
            {
                const double mass=cell.power*(side?fraction:1-fraction);if(mass==0)continue;
                auto& bin=patch.bins[(size_t)(n+side-patch.firstSample)];bin.power+=mass;
                for(size_t k=0;k<3;++k)bin.directionMoment[k]+=mass*cell.direction[k];
            }
        }
        require(std::isfinite(patch.power)&&patch.power>0&&std::isfinite(moment),"Temporal moment overflow.");
        patch.meanExcessSamples=moment/patch.power;patch.gridVarianceAddedSamples2/=patch.power;
        for(const auto& cell:samples)patch.varianceSamples2+=cell.power*std::pow(cell.time-patch.meanExcessSamples,2)/patch.power;

        // Split original positive cells at eight quantile boundaries. Means and
        // within-stratum variance use ACTUAL flight times, not gridded bins.
        size_t index=0;double remainder=samples.front().power;
        for(size_t q=0;q<8;++q)
        {
            check();auto& stratum=patch.strata[q];
            const double target=patch.power/8;double remaining=target;
            while(index<samples.size()&&(remaining>0||q==7))
            {
                if(index%1024==0)check();
                const auto& cell=samples[index];const double mass=q==7?remainder:std::min(remaining,remainder);
                // Weighted online central moment avoids subtracting large times.
                const double combined=stratum.power+mass,delta=cell.time-stratum.excessSamples;
                if(combined>0)
                {
                    const double newMean=stratum.excessSamples+delta*mass/combined;
                    stratum.varianceSamples2+=mass*delta*(cell.time-newMean);
                    stratum.excessSamples=newMean;
                    for(size_t k=0;k<3;++k)
                    {stratum.surfaceCentroid[k]+=mass*cell.point[k];stratum.meanArrivalDirection[k]+=mass*cell.direction[k];}
                    stratum.power=combined;
                }
                remaining-=mass;remainder-=mass;
                if(remainder<=0){++index;if(index<samples.size())remainder=samples[index].power;}
                if(q!=7&&remaining<=0)break;
            }
            if(stratum.power>0)
            {
                stratum.varianceSamples2=std::max(0.,stratum.varianceSamples2/stratum.power);
                for(size_t k=0;k<3;++k){stratum.surfaceCentroid[k]/=stratum.power;stratum.meanArrivalDirection[k]/=stratum.power;}
            }
        }
        result.beamPower+=patch.power;
    }
    require(std::isfinite(result.geometricPower)&&std::isfinite(result.beamPower),"Temporal integral overflow.");
    check();return result;
}
TemporalDiffusionPlan fitTemporalDiffusionPlan(const EarlyTemporalPatch& patch,double rate,
    int maximumSupport,int followingSupport,const std::function<bool()>& cancel)
{
    checkpoint(cancel);
    require(std::isfinite(patch.power)&&patch.power>0
        &&std::isfinite(patch.minimumExcessSamples)&&patch.minimumExcessSamples>=0
        &&std::isfinite(patch.maximumExcessSamples)&&patch.maximumExcessSamples>=patch.minimumExcessSamples&&patch.maximumExcessSamples<131072
        &&std::isfinite(patch.meanExcessSamples)&&patch.meanExcessSamples>=patch.minimumExcessSamples&&patch.meanExcessSamples<=patch.maximumExcessSamples
        &&std::isfinite(patch.varianceSamples2)&&patch.varianceSamples2>=0,
        "Invalid positive temporal measure for diffusion fit.");
    const double width=patch.maximumExcessSamples-patch.minimumExcessSamples;
    const double maximumVariance=(patch.maximumExcessSamples-patch.meanExcessSamples)*(patch.meanExcessSamples-patch.minimumExcessSamples);
    require(patch.varianceSamples2<=maximumVariance+gamma(64)*std::max(1.,width*width),
        "Temporal variance exceeds its finite geometric support.");
    TemporalDiffusionPlan plan;plan.sampleRate=rate;plan.onsetExcessSamples=patch.minimumExcessSamples;
    plan.targetMeanSpreadSamples=patch.meanExcessSamples-patch.minimumExcessSamples;plan.targetVarianceSamples2=patch.varianceSamples2;
    plan.maximumCompleteSupport=maximumSupport;plan.followingSupportSamples=followingSupport;
    const int mean=(int)std::lround(plan.targetMeanSpreadSamples);
    constexpr double pi=3.14159265358979323846;
    std::array<double,4> weights{1,1/pi,1/(pi*pi),1/(pi*pi*pi)},fractions{};
    const double factor=mean/std::accumulate(weights.begin(),weights.end(),0.);int assigned=0;
    for(size_t i=0;i<4;++i)
    {const double desired=weights[i]*factor;plan.delaysSamples[i]=(int)std::floor(desired);assigned+=plan.delaysSamples[i];fractions[i]=desired-plan.delaysSamples[i];}
    std::array<size_t,4> order{0,1,2,3};
    std::stable_sort(order.begin(),order.end(),[&](size_t a,size_t b){return fractions[a]>fractions[b];});
    require(mean-assigned>=0&&mean-assigned<=4,"Temporal mean allocation failed.");
    for(int i=0;i<mean-assigned;++i)++plan.delaysSamples[order[(size_t)i]];
    if(mean>0&&patch.varianceSamples2>0)
    {
        double lo=0,hi=.9,lowVariance=0,highVariance=allpassVariance(plan.delaysSamples,hi);
        require(lowVariance<=patch.varianceSamples2&&highVariance>=patch.varianceSamples2,
            "Target temporal variance lies outside the fixed allpass gain bracket.");
        for(int step=0;step<24;++step)
        {
            checkpoint(cancel);const double mid=(lo+hi)*.5,variance=allpassVariance(plan.delaysSamples,mid);
            if(variance<patch.varianceSamples2){lo=mid;lowVariance=variance;}else{hi=mid;highVariance=variance;}
            require(lowVariance<=patch.varianceSamples2&&highVariance>=patch.varianceSamples2,
                "Temporal variance bisection lost its sign bracket.");
        }
        plan.gain=(lo+hi)*.5;
        // This checks this fitted result; it does not assume/prove global
        // monotonicity of every commensurate-delay variance function.
        require(std::abs(allpassVariance(plan.delaysSamples,plan.gain)-patch.varianceSamples2)
            <=highVariance-lowVariance+gamma(256)*std::max(1.,highVariance),
            "Temporal variance fit residual exceeds its final bracket.");
    }
    // A sub-sample mean rounds to zero delays and identity. Its target variance
    // is retained for explicit mismatch reporting, never silently certified fit.
    (void)prefixBounds(plan,cancel);checkpoint(cancel);return plan;
}
TemporalDiffusionKernel compileTemporalDiffusionKernel(const TemporalDiffusionPlan& plan,
    const std::function<bool()>& cancel)
{
    checkpoint(cancel);const auto bounds=prefixBounds(plan,cancel);
    TemporalDiffusionKernel result;result.plan=plan;result.echoLimit=bounds.echoes;
    result.analyticTailL1Bound=bounds.tail;result.analyticTailTimeL1Bound=bounds.timeTail;
    std::vector<double> input((size_t)bounds.samples),output(input.size());input[0]=1;
    const double g=plan.gain;
    for(int d:plan.delaysSamples)if(d>0)
    {
        checkpoint(cancel);double local=0;
        for(size_t n=0;n<input.size();++n)
        {
            if(n%1024==0)checkpoint(cancel);
            const double a=g*input[n],b=n>=(size_t)d?input[n-(size_t)d]:0,c=n>=(size_t)d?g*output[n-(size_t)d]:0;
            output[n]=(a+b)-c;local+=std::abs(a)+std::abs(b)+std::abs(c);
            require(std::isfinite(output[n])&&std::isfinite(local),"Temporal recurrence overflow.");
        }
        // IEEE round-to-nearest model only; native FMA/FTZ audit is separate.
        result.roundoffModelL1Allowance=(1+2*g)*result.roundoffModelL1Allowance
            +gamma(4)*local/(1-g);
        input.swap(output); // every output element is overwritten next stage
    }
    result.taps.resize(input.size());result.energyCdf.resize(input.size());
    double first=0,second=0;
    for(size_t n=0;n<input.size();++n)
    {
        if(n%1024==0)checkpoint(cancel);const float value=(float)input[n];
        require(std::isfinite(value),"Non-finite temporal F32 coefficient.");result.taps[n]=value;
        result.quantizationL1Error+=std::abs((double)value-input[n]);
        const double power=(double)value*value;result.energy+=power;first+=n*power;second+=(double)n*n*power;
        result.energyCdf[n]=result.energy;
    }
    result.totalL1Allowance=result.analyticTailL1Bound+result.quantizationL1Error+result.roundoffModelL1Allowance;
    require(std::isfinite(result.totalL1Allowance)&&result.totalL1Allowance<=residualLimit
        &&std::isfinite(result.energy)&&result.energy>0,"Temporal F32 residual exceeds the fixed allowance.");
    result.idealMeanSpreadSamples=(double)std::accumulate(plan.delaysSamples.begin(),plan.delaysSamples.end(),0);
    result.idealVarianceSamples2=allpassVariance(plan.delaysSamples,g);
    // Time-weighted tail bounds are separate from unweighted coefficient error.
    // Tail raw moments are <=D0^2,D0*D1,D1^2. Finite-prefix coefficient error
    // contributes <=N^k*(2*delta+delta^2), with summation/formula rounding model.
    const double delta=result.quantizationL1Error+result.roundoffModelL1Allowance;
    const double coefficientEnergyError=2*delta+delta*delta;
    const double last=(double)bounds.samples-1;
    const double momentRoundoff=gamma(8.*bounds.samples+512)*(1+coefficientEnergyError);
    const double idealSecond=result.idealVarianceSamples2+result.idealMeanSpreadSamples*result.idealMeanSpreadSamples;
    result.rawEnergyMomentErrorAllowances={
        bounds.tail*bounds.tail+coefficientEnergyError+momentRoundoff,
        bounds.tail*bounds.timeTail+last*coefficientEnergyError+std::max(last,result.idealMeanSpreadSamples)*momentRoundoff,
        bounds.timeTail*bounds.timeTail+last*last*coefficientEnergyError+std::max(last*last,idealSecond)*momentRoundoff};
    require(std::abs(result.energy-1)<=result.rawEnergyMomentErrorAllowances[0]
        &&std::abs(first-result.idealMeanSpreadSamples)<=result.rawEnergyMomentErrorAllowances[1]
        &&std::abs(second-idealSecond)<=result.rawEnergyMomentErrorAllowances[2],
        "Temporal realized energy/moments exceed the analytic model allowances.");
    result.meanSpreadSamples=first/result.energy;
    for(size_t n=0;n<result.taps.size();++n)
    {
        if(n%1024==0)checkpoint(cancel);const double distance=n-result.meanSpreadSamples;
        result.varianceSamples2+=distance*distance*result.taps[n]*result.taps[n]/result.energy;
        result.energyCdf[n]/=result.energy;
    }
    const auto quantile=[&](double q)
    {
        const auto i=std::lower_bound(result.energyCdf.begin(),result.energyCdf.end(),q);
        // This is a discrete sample-energy measure. Interpolating backward
        // across a jump would invent pre-arrival spread even for a pure delay.
        require(i!=result.energyCdf.end(),"Temporal CDF lacks complete energy support.");
        return (double)(i-result.energyCdf.begin());
    };
    result.p05Samples=quantile(.05);result.p95Samples=quantile(.95);
    result.meanMismatchSamples=result.meanSpreadSamples-plan.targetMeanSpreadSamples;
    result.varianceMismatchSamples2=result.varianceSamples2-plan.targetVarianceSamples2;
    require(std::isfinite(result.varianceSamples2)&&std::isfinite(result.meanMismatchSamples)
        &&std::isfinite(result.varianceMismatchSamples2),"Temporal final moment overflow.");
    checkpoint(cancel);return result;
}
}
