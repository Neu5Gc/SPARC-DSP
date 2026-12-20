#include "Scene.h"
#include <algorithm>
#include <cmath>
#include <set>

namespace xtc::spatial
{
namespace
{
bool in(double v,double a,double b){return std::isfinite(v)&&v>=a&&v<=b;}
using Vec=std::array<double,3>;
double dot(const Vec&a,const Vec&b){return a[0]*b[0]+a[1]*b[1]+a[2]*b[2];}
Vec cross(const Vec&a,const Vec&b){return {a[1]*b[2]-a[2]*b[1],a[2]*b[0]-a[0]*b[2],a[0]*b[1]-a[1]*b[0]};}
Vec unit(const ScenePose& p){return directionUnitVector({"","",p.azimuth,p.elevation,p.distance,false});}
bool number(const juce::var& v){return (v.isDouble()||v.isInt()||v.isInt64())&&std::isfinite((double)v);}
}
bool validScenePose(const ScenePose& p) noexcept
{return in(p.azimuth,-180,180)&&in(p.elevation,-90,90)&&in(p.distance,.05,1000);}
bool validateScene(const SceneSettings& s,int capacity,juce::String& error)
{
    if(capacity<1||capacity>32||s.sources.size()>32||!in(s.crossoverHz,20,500)
        ||!in(s.lfeLowpassHz,20,500)||!in(s.headphoneBassMix,0,2))
    {error="Invalid Scene capacity or bass policy.";return false;}
    std::set<juce::String> ids;
    for(const auto& v:s.sources)
        if(v.id.isEmpty()||v.id.length()>128||!ids.insert(v.id).second||v.input<0||v.input>=capacity
            ||(int)v.kind<0||(int)v.kind>2||!validScenePose(v.pose)||!in(v.gain,0,4)||!in(v.spread,0,1)||v.directPort < -1||v.directPort>=32
            ||(v.directPort>=0&&v.kind!=SceneSourceKind::bed))
        {error="Scene sources require unique IDs, valid PCM channels and finite poses/gains.";return false;}
    error.clear();return true;
}
juce::var serialiseScene(const SceneSettings& s)
{
    auto* o=new juce::DynamicObject;o->setProperty("version",1);
    o->setProperty("redirectBass",s.redirectBass);o->setProperty("crossoverHz",s.crossoverHz);
    o->setProperty("lfeLowpassHz",s.lfeLowpassHz);o->setProperty("headphoneBassMix",s.headphoneBassMix);
    juce::Array<juce::var> sources;
    for(const auto& v:s.sources)
    {
        auto* x=new juce::DynamicObject;x->setProperty("id",v.id);x->setProperty("input",v.input);x->setProperty("kind",(int)v.kind);
        x->setProperty("azimuth",v.pose.azimuth);x->setProperty("elevation",v.pose.elevation);x->setProperty("distance",v.pose.distance);
        x->setProperty("gain",(double)v.gain);x->setProperty("spread",(double)v.spread);if(v.directPort>=0)x->setProperty("directPort",v.directPort);sources.add(x);
    }
    o->setProperty("sources",sources);return o;
}
bool deserialiseScene(const juce::var& v,SceneSettings& result,juce::String& error)
{
    auto fail=[&]{error="Invalid Scene format (version 1).";return false;};
    if(!v.isObject()||!v["version"].isInt()||(int)v["version"]!=1||!v["redirectBass"].isBool())return fail();
    for(const char* k:{"crossoverHz","lfeLowpassHz","headphoneBassMix"})if(!number(v[k]))return fail();
    const auto* a=v["sources"].getArray();if(!a||a->size()>32)return fail();
    SceneSettings s;s.redirectBass=(bool)v["redirectBass"];s.crossoverHz=(double)v["crossoverHz"];
    s.lfeLowpassHz=(double)v["lfeLowpassHz"];s.headphoneBassMix=(double)v["headphoneBassMix"];
    for(const auto& e:*a)
    {
        if(!e.isObject()||!e["id"].isString()||!e["input"].isInt()||!e["kind"].isInt())return fail();
        for(const char* k:{"azimuth","elevation","distance","gain","spread"})if(!number(e[k]))return fail();
        s.sources.push_back({e["id"].toString(),(int)e["input"],(SceneSourceKind)(int)e["kind"],
            {(double)e["azimuth"],(double)e["elevation"],(double)e["distance"]},(float)(double)e["gain"],(float)(double)e["spread"]});
        if(e.hasProperty("directPort")){if(!e["directPort"].isInt())return fail();s.sources.back().directPort=(int)e["directPort"];}
        if(e.getDynamicObject()->getProperties().size()!=(e.hasProperty("directPort")?9:8))return fail();
    }
    if(!validateScene(s,32,error))return false;
    if(v.getDynamicObject()->getProperties().size()!=6)return fail();
    result=std::move(s);error.clear();return true;
}
std::vector<SceneSource> pcmScene(int channels,bool sideFirst)
{
    const std::array<const char*,16> back{"FL","FR","FC","LFE","BL","BR","SL","SR","TFL","TFR","TBL","TBR","FWL","FWR","TML","TMR"};
    auto names=back;if(sideFirst){names[4]="SL";names[5]="SR";names[6]="BL";names[7]="BR";}
    const auto catalogue=channelCatalogue();std::vector<SceneSource> result;
    for(int i=0;i<std::clamp(channels,0,16);++i)
    {
        const auto id=channels==1?"FC":names[(size_t)i];const auto& d=catalogue.channels[(size_t)findChannel(catalogue,id)];
        result.push_back({id,i,d.isLfe?SceneSourceKind::lfe:SceneSourceKind::bed,{d.azimuthDegrees,d.elevationDegrees,1},1,0});
    }
    return result;
}
SpeakerDirection sceneDirection(const SceneSource& s)
{return {s.id.toStdString(),s.id.toStdString(),s.pose.azimuth,s.pose.elevation,s.pose.distance,s.kind==SceneSourceKind::lfe};}
std::vector<SceneSource> stereoFrontSources(const std::vector<SceneSource>& sources)
{
    std::vector<SceneSource> fronts;
    for(const char* id:{"FL","FR"})
        for(const auto& source:sources)
            if(source.kind==SceneSourceKind::bed&&source.id==id)
            {auto front=source;front.directPort=source.id=="FL"?0:1;fronts.push_back(std::move(front));break;}
    return fronts;
}
bool ScenePanner::prepare(const SpatialLayout& layout,juce::String& error)
{
    count=0;horizontal=true;
    if(const auto why=validateLayout(layout);!why.empty()){error=why;return false;}
    for(const auto& d:layout.channels)
    {
        if(d.isLfe){error="A directional speaker cannot be an LFE identity.";return false;}
        directions[(size_t)count++]=directionUnitVector(d);horizontal&=std::abs(d.elevationDegrees)<1.e-6;
    }
    error.clear();return count>0;
}
bool ScenePanner::weights(const ScenePose& pose,float spread,Gains& result) const noexcept
{
    result.fill(0);if(count==0||!validScenePose(pose)||!in(spread,0,1))return false;
    auto source=unit(pose);
    // Chord-distance Shepard interpolation is continuous over the entire sphere,
    // including uncovered regions and duplicate directions. A small finite
    // kernel radius avoids singularities while effectively preserving a speaker
    // located exactly at the requested source direction.
    double norm=0;
    for(int i=0;i<count;++i)
    {
        const double d=1.e-5+std::max(0.,1-dot(source,directions[(size_t)i]));
        result[(size_t)i]=(float)(1/(d*d));norm+=(double)result[(size_t)i]*result[(size_t)i];
    }
    const double scale=1/std::sqrt(norm),diffuse=1/std::sqrt((double)count);norm=0;
    for(int i=0;i<count;++i){result[(size_t)i]=(float)((1-spread)*result[(size_t)i]*scale+spread*diffuse);norm+=(double)result[(size_t)i]*result[(size_t)i];}
    for(int i=0;i<count;++i)result[(size_t)i]/=(float)std::sqrt(norm);
    return true;
}
}
