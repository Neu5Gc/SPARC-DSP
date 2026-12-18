#pragma once
#include "SpatialBrir.h"
#include <juce_cryptography/juce_cryptography.h>
#include <map>
#include <set>
#include <stdexcept>

namespace xtc::spatial
{
inline constexpr const char* sourceVirtualTiming="source_virtual_head_centre_v1";
inline constexpr const char* sourceVirtualModel="source-virtual-head-centre-integer-v1";
inline juce::String sourceVirtualHash(const juce::var& value)
{
    const auto text=juce::JSON::toString(value,true);return juce::SHA256(text.toRawUTF8(),text.getNumBytesAsUTF8()).toHexString();
}
inline juce::String sourceVirtualSamplesHash(const std::vector<float>& samples)
{
    juce::MemoryOutputStream bytes;for(float sample:samples)bytes.writeFloat(sample);
    return juce::SHA256(bytes.getData(),bytes.getDataSize()).toHexString();
}
// Native JSON transport sorts object keys recursively. Certificate values and
// array order remain bound to the original canonical bytes, not transport order.
inline bool sourceVirtualJsonEqual(const juce::var& a,const juce::var& b,int depth=0)
{
    if(depth>16)return false;
    // JUCE arrays also report isObject(); classify them before DynamicObject.
    if(a.isArray()||b.isArray())
    {
        const auto* x=a.getArray();const auto* y=b.getArray();if(!x||!y||x->size()!=y->size())return false;
        for(int i=0;i<x->size();++i)if(!sourceVirtualJsonEqual(x->getReference(i),y->getReference(i),depth+1))return false;
        return true;
    }
    if(a.isObject()||b.isObject())
    {
        const auto* x=a.getDynamicObject();const auto* y=b.getDynamicObject();if(!x||!y)return false;
        const auto& left=x->getProperties();const auto& right=y->getProperties();if(left.size()!=right.size())return false;
        for(int i=0;i<left.size();++i)
            if(!right.contains(left.getName(i))||!sourceVirtualJsonEqual(left.getValueAt(i),right[left.getName(i)],depth+1))return false;
        return true;
    }
    // JSON has one integer class; parsing can narrow a live int64 to int.
    if(a.isInt()||a.isInt64()||b.isInt()||b.isInt64())
        return (a.isInt()||a.isInt64())&&(b.isInt()||b.isInt64())&&(juce::int64)a==(juce::int64)b;
    return a.equalsWithSameType(b);
}
inline bool sourceVirtualCertificateValid(const juce::var& value)
{
    if(!value.isObject()||value["model"].toString()!=sourceVirtualModel||!value["common_guard_samples"].isInt()
        ||(int)value["common_guard_samples"]<0||!value["directions"].isArray()||value["directions"].getArray()->size()<2)return false;
    const auto canonical=value["canonical_json"].toString();
    if(juce::SHA256(canonical.toRawUTF8(),canonical.getNumBytesAsUTF8()).toHexString()!=value["sha256"].toString())return false;
    auto copy=value.clone();copy.getDynamicObject()->removeProperty("sha256");copy.getDynamicObject()->removeProperty("canonical_json");
    // Preserve the exact originally generated live-JUCE contract, including
    // JSON's defined numeric serialization, before considering reordered input.
    if(juce::JSON::toString(copy,true)==canonical)return true;
    const auto parsed=juce::JSON::parse(canonical);
    // The canonical text was emitted by JUCE. Exact parse/re-encode also rejects
    // duplicate canonical fields instead of accepting a parser's last value.
    if(!parsed.isObject()||juce::JSON::toString(parsed,true)!=canonical)return false;
    return sourceVirtualJsonEqual(copy,parsed);
}
inline juce::String sourceVirtualCellBindingJson(const juce::var& cell)
{
    auto* key=new juce::DynamicObject;
    for(const auto* field:{"position","speaker","sha256","channel","crop_start_sample","arrival_sample","direct_end_sample","arrival_kind",
        "original_sha256","original_channel","original_brir_sha256","original_brir_left","original_brir_right",
        "common_padding_samples","effective_source_preparation_sha256","source_virtual_reference_sha256"})key->setProperty(field,cell[field]);
    return juce::JSON::toString(juce::var(key),true);
}
inline juce::String sourceVirtualCellBinding(const juce::var& cell)
{const auto text=sourceVirtualCellBindingJson(cell);return juce::SHA256(text.toRawUTF8(),text.getNumBytesAsUTF8()).toHexString();}
// Cheap immutable-data check for UI availability. Actual source/snapshot bytes
// are independently verified by the worker and again by source application.
inline bool sourceVirtualMeasurementQualified(const juce::var& measurement)
{
    const auto certificate=measurement["source_virtual_reference"];
    if(measurement["timing_reference"].toString()!=sourceVirtualTiming||!sourceVirtualCertificateValid(certificate)
        ||!measurement["measurements"].isArray()||measurement["measurements"].getArray()->isEmpty())return false;
    std::set<juce::String> speakers;
    for(const auto& row:*certificate["directions"].getArray())speakers.insert(row["speaker"].toString());
    for(const auto& cell:*measurement["measurements"].getArray())
        if(!speakers.erase(cell["speaker"].toString())||cell["source_virtual_reference_sha256"].toString()!=certificate["sha256"].toString()
            ||!sourceVirtualCertificateValid(cell["source_virtual_reference"])
            ||cell["source_virtual_reference"]["sha256"].toString()!=certificate["sha256"].toString()
            ||cell["source_virtual_reference_binding_json"].toString()!=sourceVirtualCellBindingJson(cell)
            ||cell["source_virtual_reference_binding_sha256"].toString()!=sourceVirtualCellBinding(cell))return false;
    return speakers.empty();
}
struct SourceVirtualReference
{
    std::vector<StereoBrir> responses;
    juce::var certificate;
    int commonGuardSamples=0;
    juce::String error;
    explicit operator bool()const noexcept{return error.isEmpty()&&certificate.isObject();}
};
// Worker only. This establishes reproducible DIGITAL coordinates; it does not
// infer a shared physical capture clock, SPL, propagation or microphone phase.
// Every BRIR sample is preserved with one common integer prefix. ORIR samples
// use only nonnegative integer prefixes; there is no crop, gain or resampling.
inline SourceVirtualReference prepareSourceVirtualReference(const std::vector<StereoBrir>& source,
    const juce::String& effectiveIdentity,const std::function<bool()>& cancel={})
{
    SourceVirtualReference result;
    try
    {
        const auto require=[](bool ok,const juce::String& error){if(!ok)throw std::runtime_error(error.toStdString());};
        require(effectiveIdentity.isNotEmpty(),"Missing effective source identity for digital reference.");
        std::map<juce::String,juce::var> rows;std::map<juce::String,int> offsets;
        for(const auto& h:source)if(!h.direction.lowFrequencyEffects)
        {
            require(!cancel||!cancel(),"Source digital reference cancelled.");require(h.sampleRate==48000,"Source digital reference requires 48 kHz.");
            const auto left=detectBrirDirectArrival(h.ears[0],12,cancel),right=detectBrirDirectArrival(h.ears[1],12,cancel),omni=detectBrirDirectArrival(h.omnidirectionalImpulse,12,cancel);
            require(left&&right&&omni,h.direction.id+": trusted BRIR L/R and ORIR direct arrivals are required for a digital source reference.");
            require(std::abs(left.peakSample-right.peakSample)<=96,h.direction.id+": paired BRIR ITD exceeds 2 ms.");
            const int centre=(left.peakSample+right.peakSample+1)/2,offset=centre-omni.peakSample;
            require(rows.count(h.direction.id)==0,"Duplicate direction in source digital reference.");offsets[h.direction.id]=offset;
            result.commonGuardSamples=std::max(result.commonGuardSamples,-offset);
            auto* row=new juce::DynamicObject;row->setProperty("speaker",h.direction.id);row->setProperty("left_peak_sample",left.peakSample);row->setProperty("right_peak_sample",right.peakSample);
            row->setProperty("head_centre_sample",centre);row->setProperty("centre_rounding_samples",centre-.5*(left.peakSample+right.peakSample));
            row->setProperty("orir_peak_sample",omni.peakSample);row->setProperty("orir_relative_shift_samples",offset);
            row->setProperty("brir_left_sha256",sourceVirtualSamplesHash(h.ears[0]));row->setProperty("brir_right_sha256",sourceVirtualSamplesHash(h.ears[1]));
            row->setProperty("orir_sha256",sourceVirtualSamplesHash(h.omnidirectionalImpulse));rows[h.direction.id]=juce::var(row);
        }
        require(rows.size()>=2&&rows.size()<=24,"Digital source reference needs 2..24 complete paired directions.");
        result.responses=source;
        for(auto& h:result.responses)
        {
            const int omniShift=result.commonGuardSamples+(h.direction.lowFrequencyEffects?0:offsets.at(h.direction.id));
            for(auto& ear:h.ears){require(ear.size()+(size_t)result.commonGuardSamples<=262144,"Digital source BRIR guard exceeds full-support capacity.");ear.insert(ear.begin(),(size_t)result.commonGuardSamples,0.f);}
            if(!h.omnidirectionalImpulse.empty()){require(h.omnidirectionalImpulse.size()+(size_t)omniShift<=262144,"Digital source ORIR alignment exceeds full-support capacity.");h.omnidirectionalImpulse.insert(h.omnidirectionalImpulse.begin(),(size_t)omniShift,0.f);}
        }
        auto* certificate=new juce::DynamicObject;certificate->setProperty("model",sourceVirtualModel);certificate->setProperty("sample_rate",48000);
        certificate->setProperty("effective_source_preparation_sha256",effectiveIdentity);certificate->setProperty("common_guard_samples",result.commonGuardSamples);
        juce::Array<juce::var> directions;for(const auto& row:rows)directions.add(row.second);certificate->setProperty("directions",directions);
        result.certificate=juce::var(certificate);const auto canonical=juce::JSON::toString(result.certificate,true);
        const auto hash=sourceVirtualHash(result.certificate);certificate->setProperty("canonical_json",canonical);certificate->setProperty("sha256",hash);
    }
    catch(const std::exception& error){result.responses.clear();result.error=error.what();}
    return result;
}
}
