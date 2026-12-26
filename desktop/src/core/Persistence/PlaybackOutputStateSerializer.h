#pragma once
#include "Routing/PlaybackOutputState.h"
#include "RoutingStateSerializer.h"
#include "Mimo/MimoAuthoring.h"

namespace xtc::persistence
{
inline juce::var serialisePlaybackOutputs(const PlaybackOutputState& state)
{
    auto root=juce::var(new juce::DynamicObject());auto* o=root.getDynamicObject();
    o->setProperty("version",1);o->setProperty("selected",(int)state.selected);o->setProperty("systemDb",state.systemDb);
    o->setProperty("layout",juce::JSON::parse(serialiseRoutingState(state.layout)));
    if(!state.ports.empty())
    {juce::Array<juce::var> ports;for(const auto& row:state.ports){juce::Array<juce::var> names;for(const auto& name:row)names.add(name);ports.add(names);}o->setProperty("outputPorts",ports);}
    juce::Array<juce::var> banks;
    for(const auto& b:state.banks)
    {
        if(b.mimoEnabled&&b.mimoFile.isEmpty())return {};
        auto v=juce::var(new juce::DynamicObject());auto* p=v.getDynamicObject();
        if(b.mimoRecipe.isObject())p->setProperty("mimoRecipe",b.mimoRecipe);
        p->setProperty("configured",b.configured);p->setProperty("subs",b.includeSubs);p->setProperty("tr",b.includeTr);
        const auto count=[&](OutputRole role,bool enabled,int saved)
        {const auto& outputs=b.legacyBindings?b.routing.outputChannels:state.layout.outputChannels;return enabled?(saved<0?(int)std::count_if(outputs.begin(),outputs.end(),[&](const auto& o){return o.role==role;}):saved):0;};
        p->setProperty("subCount",count(OutputRole::lfe,b.includeSubs,b.includedSubCount));p->setProperty("trCount",count(OutputRole::tr,b.includeTr,b.includedTrCount));
        p->setProperty("reviewed",b.correctionReviewed);p->setProperty("left",b.headphoneLeft);p->setProperty("right",b.headphoneRight);
        p->setProperty("legacyBindings",b.legacyBindings);
        p->setProperty("speakerXtc",b.speakerXtc);
        spatial::SpatialConfiguration routes;routes.customOutputRoutes=b.customRoutes;
        p->setProperty("customRoutes",spatial::serialise(routes)["customOutputRoutes"]);
        p->setProperty("topology",b.topology);p->setProperty("routing",juce::JSON::parse(serialiseRoutingState(b.routing)));
        p->setProperty("headphoneDb",b.headphoneDb);p->setProperty("trGroupDb",b.trGroupDb);p->setProperty("appliedRevision",b.appliedRevision);
        if(b.mimoFile.isNotEmpty())
        {
            auto matrix=juce::var(new juce::DynamicObject());auto* m=matrix.getDynamicObject();
            m->setProperty("file",b.mimoFile);m->setProperty("sha256",b.mimoSha256);m->setProperty("enabled",b.mimoEnabled);
            juce::Array<juce::var> rows;for(const auto& id:b.mimoOutputIds)rows.add(id);m->setProperty("outputs",rows);
            p->setProperty("mimo",matrix);
        }
        p->setProperty("applied",b.applied.has_value());p->setProperty("verification",b.verification.has_value());
        juce::Array<juce::var> levels;for(double level:b.trDb)levels.add(level);p->setProperty("trDb",levels);banks.add(v);
    }
    o->setProperty("banks",banks);return root;
}
inline bool deserialisePlaybackOutputs(const juce::var& value,PlaybackOutputState& result)
{
    if(!value.isObject()||!value["version"].isInt()||(int)value["version"]!=1||!value["selected"].isInt()||!value["banks"].isArray()||value["banks"].getArray()->size()!=2)return false;
    const int selected=(int)value["selected"];if(selected<0||selected>1)return false;
    const auto finite=[](const juce::var& v,double lo,double hi){return (v.isDouble()||v.isInt()||v.isInt64())&&std::isfinite((double)v)&&(double)v>=lo&&(double)v<=hi;};
    if(!finite(value["systemDb"],-100,0)||!value["layout"].isObject())return false;
    PlaybackOutputState state;state.selected=(PlaybackOutputType)selected;state.systemDb=(double)value["systemDb"];
    const auto route=[](const juce::var& v,RoutingState& target)
    {
        return v.isObject()&&deserialiseCanonicalRoutingState(juce::JSON::toString(v),target)
            // Store physical routing rows even beyond the 32 controllable playback lanes.
            &&target.outputChannels.size()<=128;
    };
    if(!route(value["layout"],state.layout))return false;
    if(value.hasProperty("outputPorts"))
    {
        const auto* rows=value["outputPorts"].getArray();if(!rows||rows->size()>128)return false;
        for(const auto& row:*rows)
        {
            if(!row.isArray())return false;auto& ports=state.ports.emplace_back();
            for(const auto& port:*row.getArray()){if(!port.isString())return false;ports.add(port.toString());}
        }
        // Only a missing property denotes a legacy document. An explicitly
        // empty mapping cannot confirm the bank's declared device order.
        if(state.ports.empty())state.ports.resize(state.layout.outputChannels.size());
    }
    for(int i=0;i<2;++i)
    {
        const auto& v=value["banks"].getArray()->getReference(i);auto& b=state.banks[(size_t)i];
        if(!v.isObject()||!v["configured"].isBool()||!v["subs"].isBool()||!v["tr"].isBool()||!v["reviewed"].isBool()
            ||!v["topology"].isString()||!v["appliedRevision"].isString()||!v["applied"].isBool()||!v["verification"].isBool()
            ||!finite(v["left"],-1,31)||!finite(v["right"],-1,31)||(double)v["left"]!=(int)v["left"]||(double)v["right"]!=(int)v["right"]
            ||!finite(v["headphoneDb"],-100,0)||!finite(v["trGroupDb"],-100,0)||!v["trDb"].isArray()||v["trDb"].getArray()->size()!=32||!route(v["routing"],b.routing))return false;
        if(!mimo::validRecipe(v["mimoRecipe"]))return false;b.mimoRecipe=mimo::copy(v["mimoRecipe"]);
        b.configured=(bool)v["configured"];b.includeSubs=(bool)v["subs"];b.includeTr=(bool)v["tr"];b.correctionReviewed=(bool)v["reviewed"];
        if(v.hasProperty("subCount")!=v.hasProperty("trCount"))return false;
        if(v.hasProperty("subCount"))
        {
            if(!v["subCount"].isInt()||!v["trCount"].isInt()||(int)v["subCount"]<0||(int)v["subCount"]>32||(int)v["trCount"]<0||(int)v["trCount"]>32)return false;
            b.includedSubCount=(int)v["subCount"];b.includedTrCount=(int)v["trCount"];
            if(b.includeSubs!=(b.includedSubCount>0)||b.includeTr!=(b.includedTrCount>0))return false;
        }
        else if(i==1)
        {
            // Older versions copied shared speaker membership into both banks.
            // No provenance distinguishes that bug from a real headphone opt-in.
            b.includeSubs=b.includeTr=false;b.includedSubCount=b.includedTrCount=0;
        }
        if(v.hasProperty("legacyBindings")&&!v["legacyBindings"].isBool())return false;b.legacyBindings=(bool)v["legacyBindings"];
        if(v.hasProperty("speakerXtc")&&!v["speakerXtc"].isBool())return false;b.speakerXtc=(bool)v["speakerXtc"];
        if(v.hasProperty("customRoutes")){spatial::SpatialConfiguration routes;auto json=spatial::serialise(routes);json.getDynamicObject()->setProperty("customOutputRoutes",v["customRoutes"]);juce::String why;if(!spatial::deserialise(json,routes,why))return false;b.customRoutes=std::move(routes.customOutputRoutes);}
        b.headphoneLeft=(int)v["left"];b.headphoneRight=(int)v["right"];b.topology=v["topology"].toString();b.appliedRevision=v["appliedRevision"].toString();
        b.headphoneDb=(double)v["headphoneDb"];b.trGroupDb=(double)v["trGroupDb"];
        if(v.hasProperty("mimo"))
        {
            const auto matrix=v["mimo"];
            if(!matrix.isObject()||!matrix["file"].isString()||matrix["file"].toString().isEmpty()
                ||!matrix["sha256"].isString()||matrix["sha256"].toString().length()!=64
                ||!matrix["sha256"].toString().containsOnly("0123456789abcdef")||!matrix["enabled"].isBool()
                ||!matrix["outputs"].isArray()||matrix["outputs"].getArray()->isEmpty()||matrix["outputs"].getArray()->size()>24)return false;
            b.mimoFile=matrix["file"].toString();b.mimoSha256=matrix["sha256"].toString();b.mimoEnabled=(bool)matrix["enabled"];
            for(const auto& id:*matrix["outputs"].getArray())
            {if(!id.isString()||id.toString().isEmpty()||id.toString().length()>64||std::find(b.mimoOutputIds.begin(),b.mimoOutputIds.end(),id.toString())!=b.mimoOutputIds.end())return false;b.mimoOutputIds.push_back(id.toString());}
        }
        for(int j=0;j<32;++j){const auto x=v["trDb"].getArray()->getReference(j);if(!finite(x,-100,0))return false;b.trDb[(size_t)j]=(double)x;}
        if((bool)v["applied"])b.applied.emplace();if((bool)v["verification"])b.verification.emplace();
    }
    result=std::move(state);return true;
}
}
