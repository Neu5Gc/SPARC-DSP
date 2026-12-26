#include "PerceptualRoom.h"
#include "FftPlanCache.h"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <stdexcept>
#include <juce_dsp/juce_dsp.h>

namespace xtc::spatial
{
namespace
{
constexpr double pi=3.14159265358979323846,c=343.;
RoomVector minus(RoomVector a,const RoomVector& b){for(int i=0;i<3;++i)a[i]-=b[i];return a;}
RoomVector plus(RoomVector a,const RoomVector& b){for(int i=0;i<3;++i)a[i]+=b[i];return a;}
RoomVector scale(RoomVector a,double s){for(auto& x:a)x*=s;return a;}
double dot(const RoomVector& a,const RoomVector& b){return a[0]*b[0]+a[1]*b[1]+a[2]*b[2];}
double norm(const RoomVector& a){return std::sqrt(dot(a,a));}
RoomVector cross(const RoomVector& a,const RoomVector& b){return {a[1]*b[2]-a[2]*b[1],a[2]*b[0]-a[0]*b[2],a[0]*b[1]-a[1]*b[0]};}
double smooth(double x){x=std::clamp(x,0.,1.);return x*x*(3-2*x);}
bool finite(const RoomVector& a){for(double x:a)if(!std::isfinite(x))return false;return true;}
double hash(std::uint32_t& s){s^=s<<13;s^=s>>17;s^=s<<5;return double(s)/4294967295.;}
}
PerceptualRoomSettings perceptualRoomPreset(int profile)
{
    PerceptualRoomSettings s;s.profile=profile;
    if(profile==2){s.absorption={{{.12,.20,.32},{.10,.16,.25},{.15,.25,.35}}};s.earlyBuildMs=34;s.earlyCeilingDb=-18;}
    if(profile==3){s.absorption={{{.20,.32,.45},{.40,.75,.85},{.20,.55,.75}}};s.earlyBuildMs=18;s.earlyCeilingDb=-21;}
    return s;
}
bool validPerceptualRoom(const PerceptualRoomSettings& s) noexcept
{
    const auto range=[](double x,double l,double h){return std::isfinite(x)&&x>=l&&x<=h;};
    if(s.algorithm!=3||s.profile<1||s.profile>3||!range(s.size,.9,2)
        ||!range(s.scattering,0,1)||!range(s.audience,0,1)||!range(s.earlyBuildMs,5,100)
        ||!range(s.wallSplayDegrees,0,60)||!range(s.horizontalBeamDegrees,20,180)
        ||!range(s.verticalBeamDegrees,20,180)||!range(s.earlyCeilingDb,-36,0))return false;
    for(const auto& surface:s.absorption)for(double a:surface)if(!range(a,0,1))return false;
    return true;
}
double perceptualSourceGain(const RoomVector& source,const RoomVector& target,const PerceptualRoomSettings& s) noexcept
{
    const double distance=norm(source),path=norm(minus(target,source));
    if(distance<1e-12||path<1e-12)return 0;
    const auto axis=scale(source,-1/distance),ray=scale(minus(target,source),1/path);
    auto right=cross(axis,{0,0,1});if(norm(right)<1e-9)right={0,1,0};else right=scale(right,1/norm(right));
    const auto up=cross(right,axis);
    const double broad=std::max(s.horizontalBeamDegrees,s.verticalBeamDegrees)*pi/360;
    const double k=std::log(2.)/(1-std::cos(broad));
    const auto extra=[&](double width){const double a=width*pi/360;return std::max(0.,(std::log(2.)-k*(1-std::cos(a)))/(std::sin(a)*std::sin(a)));};
    const double h=dot(ray,right),v=dot(ray,up);
    return std::exp(-k*(1-std::clamp(dot(axis,ray),-1.,1.))
        -extra(s.horizontalBeamDegrees)*h*h-extra(s.verticalBeamDegrees)*v*v);
}
double perceptualEarlyClusterBound(const std::vector<RoomPath>& paths,const std::function<bool()>& cancel)
{
    if(paths.empty())return 0;
    if(paths.size()>256)throw std::runtime_error("Too many early cluster paths.");
    double first=paths.front().excessSeconds,last=first,peak=0;
    for(const auto& p:paths)
    {
        if(!std::isfinite(p.excessSeconds)||p.excessSeconds<0||p.excessSeconds>1)throw std::runtime_error("Invalid early cluster time.");
        for(double x:p.bands)if(!std::isfinite(x)||x<0||x>8)throw std::runtime_error("Invalid early cluster pressure.");
        first=std::min(first,p.excessSeconds);last=std::max(last,p.excessSeconds);
    }
    // log(sum of equal-width Gaussians)'' >= -1/sigma^2. The correction
    // bounds every between-sample maximum, not just the path arrival centres.
    constexpr double sigma=.001,step=sigma*.5;
    const int intervals=std::max(1,(int)std::ceil((last-first)/step));
    for(int sample=0;sample<=intervals;++sample)
    {
        if(cancel&&cancel())throw std::runtime_error("Perceptual room compilation cancelled.");
        const double time=first+(last-first)*sample/intervals;double cluster=0;
        for(const auto& q:paths)
        {const double delta=(time-q.excessSeconds)/sigma;cluster+=*std::max_element(q.bands.begin(),q.bands.end())*(q.diffuse?std::sqrt(8.):1.)*std::exp(-.5*delta*delta);}
        peak=std::max(peak,cluster);
    }
    const double h=(last-first)/intervals;return peak*std::exp(h*h/(8*sigma*sigma));
}
std::vector<RoomSurface> perceptualRoomSurfaces(const PerceptualRoomSettings& s)
{
    if(!validPerceptualRoom(s))return {};
    std::vector<RoomSurface> result;
    auto add=[&](RoomVector centre,RoomVector normal,RoomVector horizontal,double w,double h,double scatter)
    {
        const int group=normal[2]<-.5?1:normal[2]>.5?2:0;
        auto absorption=s.absorption[(size_t)group];
        // Occupied-area coverage is an authored incremental floor loss, not a
        // measured audience material or a post-absorption makeup gain.
        if(s.profile==2&&group==2)
        {constexpr double audienceLoss[]{.25,.45,.50};for(int b=0;b<3;++b)absorption[b]=1-(1-absorption[b])*(1-s.audience*audienceLoss[b]);}
        result.push_back({scale(centre,s.size),normal,horizontal,w*s.size,h*s.size,absorption,scatter*s.scattering,(int)result.size()});
    };
    if(s.profile==2)
    {
        for(int side:{-1,1})for(int j=0;j<3;++j)
        {
            const double a=side*(55.+j*48.)*pi/180;
            add({9*std::cos(a),9*std::sin(a),1.5},{-std::cos(a),-std::sin(a),0},{-std::sin(a),std::cos(a),0},5,5,.65);
        }
        add({0,0,7},{0,0,-1},{1,0,0},18,14,.45);
        add({0,0,-1.4},{0,0,1},{1,0,0},20,16,.8);
        add({-15,0,1},{1,0,0},{0,1,0},10,6,.8);
    }
    else if(s.profile==1)
    {
        const double a=s.wallSplayDegrees*pi/180;
        for(int side:{-1,1})
        {
            // Finite reflectors steer the frontal specular footprints outside
            // the listening region. Infinite tilted walls alone do not do so.
            add({.5,side*3.,0},{-std::sin(a),-side*std::cos(a),0},{std::cos(a),-side*std::sin(a),0},1.5,3,.25);
            add({4,side*1.8,0},{-std::cos(a),-side*std::sin(a),0},{std::sin(a),-side*std::cos(a),0},1.5,3,.25);
            add({-4,side*2.,.5},{1,0,0},{0,1,0},2.8,3,.85);
        }
        const double tilt=20*pi/180;
        add({0,0,2.8},{-std::sin(tilt),0,-std::cos(tilt)},{0,1,0},4,1.5,.4);
        add({0,0,-1.4},{0,0,1},{1,0,0},6,5,.6);
    }
    else
    {
        add({4,0,0},{-1,0,0},{0,1,0},4,3,.25);
        for(int side:{-1,1})
        {
            add({.5,side*3.,0},{-.3,-side*std::sqrt(.91),0},{std::sqrt(.91),-side*.3,0},4,3,.45);
            add({-4,side*2.,.5},{1,0,0},{0,1,0},2.8,3,.85);
        }
        add({0,0,2.8},{0,0,-1},{1,0,0},5,4,.4);
        add({0,0,-1.4},{0,0,1},{1,0,0},6,5,.6);
    }
    return result;
}
PerceptualRoomPaths compilePerceptualRoom(const RoomVector& source,const RoomVector& receiver,
    const PerceptualRoomSettings& s,int seed,const std::function<bool()>& cancel)
{
    PerceptualRoomPaths result;
    try
    {
        if(!validPerceptualRoom(s)||!finite(source)||!finite(receiver)||seed<0||seed>1000000)
            throw std::runtime_error("Invalid perceptual room recipe/coordinates/seed.");
        result.algorithm=s.algorithm;result.directDistance=norm(minus(source,receiver));
        if(result.directDistance<.5||result.directDistance>50)throw std::runtime_error("Perceptual source distance must be .5..50 m.");
        const auto surfaces=perceptualRoomSurfaces(s);
        for(const auto& surface:surfaces)
        {
            if(cancel&&cancel())throw std::runtime_error("Perceptual room compilation cancelled.");
            const double sourceSide=dot(minus(source,surface.centre),surface.normal);
            const double receiverSide=dot(minus(receiver,surface.centre),surface.normal);
            if(sourceSide<=0||receiverSide<=0)continue;
            const auto clearance=[&](const RoomVector& point,double side)
            {const auto local=minus(point,surface.centre),vertical=cross(surface.normal,surface.horizontal);
                const double h=std::max(0.,std::abs(dot(local,surface.horizontal))-surface.halfWidth),v=std::max(0.,std::abs(dot(local,vertical))-surface.halfHeight);
                return std::sqrt(side*side+h*h+v*v);};
            if(clearance(source,sourceSide)<.25||clearance(receiver,receiverSide)<.25)
                throw std::runtime_error("Finite surface model requires .25 m front-side source/listener clearance.");
            const auto image=minus(source,scale(surface.normal,2*sourceSide));
            const auto ray=minus(image,receiver);const double denominator=dot(ray,surface.normal);
            if(std::abs(denominator)<1e-12)continue;
            const double t=dot(minus(surface.centre,receiver),surface.normal)/denominator;
            if(t<=0||t>=1)continue;
            const auto hit=plus(receiver,scale(ray,t));const auto vertical=cross(surface.normal,surface.horizontal);
            const auto local=minus(hit,surface.centre);
            // Fade panel edges to keep moving sources continuous when visibility
            // changes. This is deliberate perceptual treatment, not ray gain.
            const double edge=smooth((1-std::abs(dot(local,surface.horizontal))/surface.halfWidth)*5)
                *smooth((1-std::abs(dot(local,vertical))/surface.halfHeight)*5);
            auto emit=[&](RoomVector point,RoomVector reflectionPoint,double distance,double split,bool diffuse,int mode=-1)
            {
                const double delay=(distance-result.directDistance)/c;
                if(delay<0||!std::isfinite(delay))return;
                const double release=s.earlyBuildMs*.001*s.size;
                const double guard=smooth((delay*48000-64)/64);
                const double protection=guard*smooth((delay-.006)/release);
                // Reduce same-direction short reflections which otherwise only
                // add coloration. No global 'all lateral is good' assumption.
                const double similarity=dot(scale(minus(source,receiver),1/result.directDistance),scale(minus(point,receiver),1/norm(minus(point,receiver))));
                const double separation=1-.65*smooth((similarity-.75)/.25)*(1-smooth((delay-.045)/.035));
                RoomPath path;path.image=point;path.surfacePoint=reflectionPoint;path.distance=distance;path.excessSeconds=delay;path.surface=surface.identity;path.diffuse=diffuse;path.diffusionMode=mode;
                for(int b=0;b<3;++b)
                {const double raw=std::sqrt(1-surface.absorption[b])*split*result.directDistance/distance*(diffuse?1:edge);
                    path.lateBands[b]=raw;path.bands[b]=raw*protection*separation;result.earlyEnergy[b]+=path.bands[b]*path.bands[b];}
                result.paths.push_back(path);
            };
            // A zero-gain specular path is retained at a panel boundary so the
            // path identity does not jump as an object crosses that boundary.
            emit(image,hit,norm(ray),std::sqrt(1-surface.scattering)*perceptualSourceGain(source,hit,s),false);
            // Deterministic panel micro-patches: divide reflected energy rather
            // than duplicate it. No time modulation or per-source RNG jumps.
            std::uint32_t rng=(std::uint32_t)(seed+1)^((std::uint32_t)(surface.identity+1)*0x9e3779b9u);
            constexpr int rays=8;
            std::array<RoomVector,8> points{};std::array<double,8> powers{};double sampledPower=0,panelPower=0;
            {
                if(surface.scattering>0)panelPower=perceptualPanelPower(surface,source,receiver);
                for(int j=0;j<8;++j)
                {const double a=hash(rng),b=hash(rng),x=-1+((j%4)+.15+.7*a)*.5,y=-1+(j/4)+.15+.7*b;
                    points[j]=plus(surface.centre,plus(scale(surface.horizontal,x*surface.halfWidth),scale(vertical,y*surface.halfHeight)));
                    sampledPower+=(powers[j]=perceptualDiffusePower(surface,source,receiver,points[j],4*surface.halfWidth*surface.halfHeight/rays));}
            }
            for(int j=0;j<rays;++j)
            {
                const auto scatterPoint=points[j];
                const double distance=norm(minus(source,scatterPoint))+norm(minus(scatterPoint,receiver));
                // Equivalent world image on arrival ray retains the actual
                // broken-ray path length for delays, and its arrival direction.
                const auto direction=minus(scatterPoint,receiver);
                double split=0;
                {
                    // Lambert root-power quadrature. Undo emit's image-source
                    // range factor; diffuse transport uses two legs and area.
                    // Integrate geometry independently of the eight coherent
                    // output modes. More quadrature cells do NOT add filters,
                    // extra reflected energy or post-absorption makeup.
                    const double geometricPower=sampledPower>0?powers[j]*panelPower/sampledPower:0;
                    split=std::sqrt(.5*surface.scattering*geometricPower)*distance/result.directDistance
                        *perceptualSourceGain(source,scatterPoint,s);
                }
                emit(plus(receiver,scale(direction,distance/norm(direction))),scatterPoint,distance,split,true,j);
            }
        }
        if(result.paths.empty())throw std::runtime_error("No visible perceptual reflecting surfaces.");
        // Smooth overlapping 1 ms pressure clusters avoid hard time-bin
        // boundaries as geometry changes. Attenuation only; no absorbed energy
        // is restored, and the independently reserved Late branches stay exact.
        result.peakClusterPressure=perceptualEarlyClusterBound(result.paths,cancel);
        const double ceiling=std::pow(10.,s.earlyCeilingDb/20.);
        const double attenuation=result.peakClusterPressure>ceiling?ceiling/result.peakClusterPressure:1.;
        result.earlyAttenuationDb=20*std::log10(attenuation);result.earlyEnergy={};
        for(auto& p:result.paths)for(int b=0;b<3;++b)
        {p.bands[b]*=attenuation;result.earlyEnergy[b]+=p.bands[b]*p.bands[b];}
    }
    catch(const std::exception& e){result.error=e.what();result.paths.clear();}
    return result;
}
double perceptualDiffusePower(const RoomSurface& wall,const RoomVector& source,const RoomVector& receiver,
    const RoomVector& point,double area) noexcept
{
    const auto a=minus(source,point),b=minus(receiver,point);const double rs=norm(a),rr=norm(b),d=norm(minus(source,receiver));
    if(!finite(a)||!finite(b)||!std::isfinite(area)||area<=0||rs<.25||rr<.25)return 0;
    const double cs=std::max(0.,dot(a,wall.normal)/rs),cr=std::max(0.,dot(b,wall.normal)/rr);
    return area*cs*cr*d*d/(pi*rs*rs*rr*rr);
}
double perceptualPanelPower(const RoomSurface& wall,const RoomVector& source,const RoomVector& receiver,int grid)
{
    if(grid<0||grid==1||grid>512||!std::isfinite(wall.halfWidth)||!std::isfinite(wall.halfHeight)||wall.halfWidth<0||wall.halfHeight<0
        ||!finite(source)||!finite(receiver)||!finite(wall.centre)||std::abs(norm(wall.normal)-1)>1e-10
        ||std::abs(norm(wall.horizontal)-1)>1e-10||std::abs(dot(wall.normal,wall.horizontal))>1e-10)
        throw std::runtime_error("Invalid bounded panel integration.");
    if(wall.halfWidth==0||wall.halfHeight==0)return 0;
    const auto vertical=cross(wall.normal,wall.horizontal),s=minus(source,wall.centre),r=minus(receiver,wall.centre);
    const double sn=dot(s,wall.normal),rn=dot(r,wall.normal);if(sn<=0||rn<=0)return 0;
    if(grid==0)
    {
        const double ratio=std::min(sn,rn)/std::max(wall.halfWidth,wall.halfHeight);
        if(ratio<=.02)grid=256;else if(ratio>=.03)grid=128;
        else {const double w=smooth((ratio-.02)/.01);return w*perceptualPanelPower(wall,source,receiver,128)+(1-w)*perceptualPanelPower(wall,source,receiver,256);}
    }
    const double sh=dot(s,wall.horizontal),sv=dot(s,vertical),rh=dot(r,wall.horizontal),rv=dot(r,vertical);
    const auto direct=minus(source,receiver);const double area=4*wall.halfWidth*wall.halfHeight/(grid*grid);
    const double factor=area*sn*rn*dot(direct,direct)/pi;double sum=0;
    for(int y=0;y<grid;++y)for(int x=0;x<grid;++x)
    {const double h=(-1+(2.*x+1)/grid)*wall.halfWidth,v=(-1+(2.*y+1)/grid)*wall.halfHeight;
        const double a=sn*sn+(sh-h)*(sh-h)+(sv-v)*(sv-v),b=rn*rn+(rh-h)*(rh-h)+(rv-v)*(rv-v);
        if(a>=.0625&&b>=.0625)sum+=factor/(a*std::sqrt(a)*b*std::sqrt(b));}
    return sum;
}
namespace
{
struct BeamFrameV1
{
    RoomVector source,axis,right,up;
    double ph,pv,k,eh,ev;
    BeamFrameV1(const RoomVector& position,const PerceptualRoomSettings& s):source(position)
    {
        const double distance=norm(source);
        if(!validPerceptualRoom(s)||!finite(source)||!std::isfinite(distance)||distance<1e-12)
            throw std::runtime_error("Invalid experimental beam frame.");
        axis=scale(source,-1/distance);right=cross(axis,{0,0,1});
        const double length=norm(right);right=length<1e-9?RoomVector{0,1,0}:scale(right,1/length);
        up=cross(right,axis);
        ph=std::log(.5)/std::log(std::cos(s.horizontalBeamDegrees*pi/720));
        pv=std::log(.5)/std::log(std::cos(s.verticalBeamDegrees*pi/720));
        k=std::log(2.)/(1-std::cos(std::max(s.horizontalBeamDegrees,s.verticalBeamDegrees)*pi/360));
        const auto extra=[&](double width){const double a=width*pi/360;return std::max(0.,(std::log(2.)-k*(1-std::cos(a)))/(std::sin(a)*std::sin(a)));};
        eh=extra(s.horizontalBeamDegrees);ev=extra(s.verticalBeamDegrees);
    }
    double gain(const RoomVector& target,PerceptualBeamLawV1 law)const
    {
        const auto delta=minus(target,source);const double length=norm(delta);
        if(!finite(target)||!std::isfinite(length))throw std::runtime_error("Invalid experimental beam target.");
        if(length<1e-12)return 0;
        const auto ray=scale(delta,1/length);
        const double x=std::clamp(dot(axis,ray),-1.,1.),h=dot(ray,right),v=dot(ray,up);
        if(law==PerceptualBeamLawV1::legacy)return std::exp(-k*(1-x)-eh*h*h-ev*v*v);
        if(law!=PerceptualBeamLawV1::cosine)throw std::runtime_error("Unknown experimental beam law.");
        const double tangent=h*h+v*v,exponent=tangent>0?(ph*h*h+pv*v*v)/tangent:(ph+pv)*.5;
        return std::pow(std::clamp((1+x)*.5,0.,1.),exponent*.5);
    }
};
}
double perceptualSourceGainV1(const RoomVector& source,const RoomVector& target,const PerceptualRoomSettings& s)
{return BeamFrameV1(source,s).gain(target,PerceptualBeamLawV1::cosine);}
PerceptualBeamTransportV1 perceptualBeamTransportV1(const RoomSurface& wall,const RoomVector& source,
    const RoomVector& receiver,const PerceptualRoomSettings& s,PerceptualBeamLawV1 law,int grid,
    const std::function<bool()>& cancel)
{
    const BeamFrameV1 beam(source,s);
    if(grid<4||grid>512||grid%4!=0||!finite(receiver)||!finite(wall.centre)||!finite(wall.normal)||!finite(wall.horizontal)
        ||!std::isfinite(wall.halfWidth)||!std::isfinite(wall.halfHeight)||wall.halfWidth<0||wall.halfHeight<0
        ||std::abs(norm(wall.normal)-1)>1e-10||std::abs(norm(wall.horizontal)-1)>1e-10
        ||std::abs(dot(wall.normal,wall.horizontal))>1e-10
        ||(law!=PerceptualBeamLawV1::legacy&&law!=PerceptualBeamLawV1::cosine))
        throw std::runtime_error("Invalid experimental beam panel integration.");
    PerceptualBeamTransportV1 result;result.grid=grid;
    const auto vertical=cross(wall.normal,wall.horizontal),sr=minus(source,wall.centre),rr=minus(receiver,wall.centre);
    const double sn=dot(sr,wall.normal),rn=dot(rr,wall.normal);
    if(!finite(sr)||!finite(rr)||!std::isfinite(sn)||!std::isfinite(rn))
        throw std::runtime_error("Experimental beam panel geometry overflow.");
    for(int j=0;j<8;++j)result.patches[(size_t)j].centroid=plus(wall.centre,
        plus(scale(wall.horizontal,(-.75+.5*(j%4))*wall.halfWidth),scale(vertical,(-.5+j/4)*wall.halfHeight)));
    for(const auto& patch:result.patches)if(!finite(patch.centroid))
        throw std::runtime_error("Experimental beam centroid overflow.");
    if(cancel&&cancel())throw std::runtime_error("Experimental beam integration cancelled.");
    if(wall.halfWidth==0||wall.halfHeight==0||sn<=0||rn<=0)return result;
    const auto clearance=[&](const RoomVector& p,double side){const double h=std::max(0.,std::abs(dot(p,wall.horizontal))-wall.halfWidth),v=std::max(0.,std::abs(dot(p,vertical))-wall.halfHeight);return std::sqrt(side*side+h*h+v*v);};
    if(clearance(sr,sn)<.25||clearance(rr,rn)<.25)throw std::runtime_error("Experimental beam panel requires .25 m clearance.");
    const double area=4*wall.halfWidth*wall.halfHeight/(grid*grid);
    if(!std::isfinite(area)||!std::isfinite(sn)||!std::isfinite(rn)||!std::isfinite(norm(minus(source,receiver))))
        throw std::runtime_error("Experimental beam panel geometry overflow.");
    std::array<double,8> horizontalMoment{},verticalMoment{};
    for(int y=0;y<grid;++y)
    {
        if(cancel&&cancel())throw std::runtime_error("Experimental beam integration cancelled.");
        for(int x=0;x<grid;++x)
        {
            const double h=(-1+(2.*x+1)/grid)*wall.halfWidth,v=(-1+(2.*y+1)/grid)*wall.halfHeight;
            const auto point=plus(wall.centre,plus(scale(wall.horizontal,h),scale(vertical,v)));
            const double geometric=perceptualDiffusePower(wall,source,receiver,point,area),gain=beam.gain(point,law),power=geometric*gain*gain;
            if(!std::isfinite(geometric)||!std::isfinite(power)||geometric<0||power<0||gain>1)
                throw std::runtime_error("Experimental beam transport overflow.");
            const auto j=(size_t)((y/(grid/2))*4+x/(grid/4));
            result.geometricPower+=geometric;result.patches[j].power+=power;
            horizontalMoment[j]+=power*h;verticalMoment[j]+=power*v;
        }
    }
    for(size_t j=0;j<8;++j)
    {
        const double power=result.patches[j].power;result.beamPower+=power;
        if(power>0)result.patches[j].centroid=plus(wall.centre,plus(scale(wall.horizontal,horizontalMoment[j]/power),scale(vertical,verticalMoment[j]/power)));
        if(!finite(result.patches[j].centroid))throw std::runtime_error("Experimental beam centroid overflow.");
    }
    if(!std::isfinite(result.geometricPower)||!std::isfinite(result.beamPower))throw std::runtime_error("Experimental beam power overflow.");
    return result;
}
std::array<double,8> perceptualRoomLateSends(const PerceptualRoomPaths& room,const RoomVector& receiver)
{
    std::array<double,8> sends{};double energy=0;
    if(!room)return sends;
    for(const auto& path:room.paths)if(path.diffuse)
    {
        const auto vector=minus(path.image,receiver);const double distance=norm(vector);if(distance<=0)continue;
        const auto direction=scale(vector,1/distance);double e=path.bands[1]*path.bands[1];
        e=0;for(double x:path.lateBands)e=std::max(e,x*x);energy+=e;
        std::array<double,8> weights{};double sum=0;
        for(int p=0;p<8;++p)
        {const double az=(-157.5+p*45)*pi/180,el=(p%2?25.:-25.)*pi/180;const RoomVector u{std::cos(az)*std::cos(el),std::sin(az)*std::cos(el),std::sin(el)};weights[p]=std::pow(.1+.9*std::max(0.,dot(direction,u)),2);sum+=weights[p];}
        for(int p=0;p<8;++p)sends[p]+=e*weights[p]/sum;
    }
    double square=0;for(double x:sends)square+=x*x;
    if(square>0)for(auto& x:sends)x*=std::sqrt(energy/square);
    return sends;
}
std::array<double,3> perceptualRoomLateColour(const PerceptualRoomPaths& room)
{
    std::array<double,3> energy{};double reference=0;
    for(const auto& path:room.paths)if(path.diffuse)
    {double maximum=0;for(int b=0;b<3;++b){const double e=path.lateBands[b]*path.lateBands[b];energy[b]+=e;maximum=std::max(maximum,e);}reference+=maximum;}
    for(auto& x:energy)x=reference>0?std::sqrt(x/reference):0;return energy;
}
std::vector<float> perceptualRoomColourKernel(const std::array<double,3>& gains)
{
    if(!validPerceptualLateColour(gains))throw std::runtime_error("Invalid passive late colour.");
    if(gains==std::array<double,3>{1,1,1})return {1};
    std::vector<float> kernel(1024);double low=0,high=0;
    const double a=1-std::exp(-2*pi*350/48000),b=1-std::exp(-2*pi*3500/48000);
    for(size_t n=0;n<kernel.size();++n){const double x=n==0?1.:0.;low+=a*(x-low);high+=b*(x-high);kernel[n]=(float)(gains[2]*x+(gains[1]-gains[2])*high+(gains[0]-gains[1])*low);}
    return kernel;
}
bool validPerceptualLateColour(const std::array<double,3>& g) noexcept
{for(double x:g)if(!std::isfinite(x)||x<0||x>1)return false;return true;}
bool PerceptualLateColour::prepare(const std::array<double,3>& value) noexcept
{if(!validPerceptualLateColour(value))return false;gains=value;reset();return true;}
void PerceptualLateColour::reset() noexcept{history.fill(0);position=0;low=high=0;}
float PerceptualLateColour::process(float x) noexcept
{
    if(gains==std::array<double,3>{1,1,1})return x;
    // Exact finite geometric convolution: the delayed subtraction cancels
    // coefficient1024 and every later term. Storage and work are fixed.
    constexpr double rl=.9552187636353823,rh=.6324532787811342;
    const double old=history[(size_t)position];history[(size_t)position]=x;if(++position==1024)position=0;
    const double al=1-rl,ah=1-rh;
    constexpr double tl=4.2200064617508864e-21,th=1.7911467097394834e-204;
    low=rl*low+al*x-al*tl*old;high=rh*high+ah*x-ah*th*old;
    return (float)(gains[2]*x+(gains[1]-gains[2])*high+(gains[0]-gains[1])*low);
}
std::vector<float> perceptualRoomColourResponse(const std::vector<float>& input,const std::array<double,3>& gains)
{
    if(gains==std::array<double,3>{1,1,1})return input;
    PerceptualLateColour filter;if(!filter.prepare(gains))throw std::runtime_error("Invalid source late colour.");
    std::vector<float> output(input.size()+1023);
    for(size_t n=0;n<output.size();++n)output[n]=filter.process(n<input.size()?input[n]:0.f);return output;
}
std::vector<float> perceptualRoomKernel(const std::array<double,3>& bands,double cutoff,double allpass)
{
    if(!std::isfinite(cutoff)||cutoff<500||cutoff>20000||!std::isfinite(allpass)||std::abs(allpass)>.8)
        throw std::runtime_error("Invalid room kernel settings.");
    for(double g:bands)if(!std::isfinite(g)||g<0||g>8)throw std::runtime_error("Invalid room band gain.");
    std::vector<float> kernel(1024);double l=0,h=0,tone=0,previousIn=0,previousOut=0;
    const double a=1-std::exp(-2*pi*350/48000),b=1-std::exp(-2*pi*3500/48000),f=1-std::exp(-2*pi*cutoff/48000);
    for(int n=0;n<(int)kernel.size();++n)
    {
        const double impulse=n==0?1.:0.;l+=a*(impulse-l);h+=b*(impulse-h);
        const double value=bands[0]*l+bands[1]*(h-l)+bands[2]*(impulse-h);
        tone+=f*(value-tone);const double filtered=allpass*tone+previousIn-allpass*previousOut;
        previousIn=tone;previousOut=filtered;kernel[(size_t)n]=(float)filtered;
    }
    return kernel;
}
std::vector<float> perceptualRoomPathKernel(const RoomPath& path,double cutoff,double allpass)
{
    const auto material=perceptualRoomKernel(path.bands,cutoff,allpass);
    if(path.diffusionMode<0)return material;
    if(path.diffusionMode>=8)throw std::runtime_error("Invalid finite diffusion mode.");
    constexpr std::array<int,8> delays{0,17,37,71,113,181,257,389};
    std::vector<float> kernel(material.size()+delays.back());
    for(int k=0;k<8;++k){unsigned bits=(unsigned)(path.diffusionMode&k);const double sign=((bits^(bits>>1)^(bits>>2))&1)?-1.:1.;
        for(size_t n=0;n<material.size();++n)kernel[n+(size_t)delays[k]]+=(float)(material[n]*sign/std::sqrt(8.));}
    return kernel;
}
struct PerceptualEarlyCompiler::Impl
{
    using Z=std::complex<float>;
    std::vector<Z> input=std::vector<Z>(2048),a=input,b=input,output=input;
};
PerceptualEarlyCompiler::PerceptualEarlyCompiler():impl(std::make_unique<Impl>()){}
PerceptualEarlyCompiler::~PerceptualEarlyCompiler()=default;
PreparedRoomPath PerceptualEarlyCompiler::prepare(const RoomPath& path,double cutoff,double allpass)
{
    PreparedRoomPath out;double delay=path.excessSeconds*48000;
    if(!std::isfinite(delay)||delay<0)throw std::runtime_error("Invalid Early propagation delay.");
    if(std::abs(delay-std::round(delay))<1e-9)delay=std::round(delay);
    out.offset=(int)std::floor(delay);const double fraction=delay-out.offset;out.taps=perceptualRoomPathKernel(path,cutoff,allpass);
    if(fraction<1e-9)return out;
    if(out.offset<64)
    {for(double x:path.bands)if(x!=0)throw std::runtime_error("Early propagation lacks its causal guard.");out.taps={0};return out;}
    std::array<float,129> sinc{};double sum=0;
    for(int n=0;n<129;++n){const double x=n-64-fraction,w=.42-.5*std::cos(2*pi*n/128)+.08*std::cos(4*pi*n/128);
        const double v=(std::abs(x)<1e-12?1.:std::sin(pi*x)/(pi*x))*w;sinc[n]=(float)v;sum+=v;}
    // Looked up per call: a compiler object may be used on another thread.
    const auto& fft=FftPlanCache::get(11);
    auto& w=*impl;std::fill(w.input.begin(),w.input.end(),Impl::Z{});
    for(size_t n=0;n<out.taps.size();++n)w.input[n]=out.taps[n];fft.perform(w.input.data(),w.a.data(),false);
    std::fill(w.input.begin(),w.input.end(),Impl::Z{});for(int n=0;n<129;++n)w.input[(size_t)n]=(float)(sinc[n]/sum);fft.perform(w.input.data(),w.b.data(),false);
    for(size_t n=0;n<w.a.size();++n)w.a[n]*=w.b[n];fft.perform(w.a.data(),w.output.data(),true);
    out.taps.resize(out.taps.size()+128);for(size_t n=0;n<out.taps.size();++n)out.taps[n]=w.output[n].real();out.offset-=64;return out;
}
PerceptualLatePolicy perceptualLatePolicy(const PerceptualRoomSettings& s)
{
    PerceptualLatePolicy p;if(!validPerceptualRoom(s))return p;
    const auto surfaces=perceptualRoomSurfaces(s);double low=0,mid=0,high=0,total=0;
    for(const auto& wall:surfaces){const double w=4*wall.halfWidth*wall.halfHeight;low+=w*(1-wall.absorption[0]);mid+=w*(1-wall.absorption[1]);high+=w*(1-wall.absorption[2]);total+=w;}
    low/=total;mid/=total;high/=total;
    p.startSeconds=(s.profile==2?.065:s.profile==1?.025:.018)*s.size;
    p.riseSeconds=(s.profile==2?.115:.055)*s.size;
    p.lowMultiplier=std::clamp(std::sqrt(low),.2,1.);
    p.highMultiplier=std::clamp(std::sqrt(high),.15,1.);
    p.midMultiplier=std::clamp(std::sqrt(mid),.15,1.);
    // Algorithm2 accounts for first-bounce loss in the reserved source send
    // and subsequent loss in feedback. Do not apply that first loss twice.
    p.energyMultiplier=1;
    return p;
}
double perceptualLateEnvelope(double seconds,const PerceptualLatePolicy& p) noexcept
{return p.riseSeconds>0?smooth((seconds-p.startSeconds)/p.riseSeconds):1.;}
std::string perceptualRoomDescription(const PerceptualRoomSettings& s)
{
    const char* names[]{"Invalid","RFZ sweet spot","Treated occupied hall","Intimate diffuse space"};
    if(!validPerceptualRoom(s))return "Invalid perceptual room";
    return std::string(names[s.profile])+" / spectral surfaces v5: first-order finite surface paths, wall/ceiling/floor energy absorption (<350 / 350..3500 / >3500 Hz), eight fixed diffusion modes. "
        +"Ideal constant-directivity full -6dB beam "+std::to_string(s.horizontalBeamDegrees)+" x "+std::to_string(s.verticalBeamDegrees)+" degrees, aimed at the fixed reference origin. No real low-frequency radiation/wave claim. "
        +"Bounded128/256 panel transport with eight-point beam sampling; guarded129tap Early propagation; .25m clearance. Continuous1ms Early cluster ceiling "+std::to_string(s.earlyCeilingDb)+" dB before relative Early gain; reserved Late energy is independent. "
        +"Smooth direct-protection and late buildup are perceptual design choices; not measured materials, CAD validation, Griesinger LOC, or a listening-quality score.\n";
}
}
