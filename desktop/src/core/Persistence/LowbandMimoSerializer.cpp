#include "LowbandMimoSerializer.h"
#include <juce_cryptography/juce_cryptography.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>

namespace xtc
{
namespace
{
constexpr std::size_t headerBytes=56, maxMetadata=1024*1024, maxPayload=128u*1024u*1024u;
template<class T>T le(const std::uint8_t* p){T v=0;for(std::size_t i=0;i<sizeof(T);++i)v|=(T)p[i]<<(8*i);return v;}
bool fail(juce::String& e,const char* text){e=text;return false;}
bool boundedJson(const char* p,std::size_t n)
{
    char stack[32]{};int depth=0;char quote=0;bool escape=false;
    for(std::size_t i=0;i<n;++i)
    {
        const char c=p[i];if(c==0)return false;
        if(quote){if(escape)escape=false;else if(c=='\\')escape=true;else if(c==quote)quote=0;continue;}
        if(c=='"'||c=='\''){quote=c;continue;}
        if(c=='{'||c=='['){if(depth==32)return false;stack[depth++]=c;}
        if(c=='}'||c==']'){if(depth==0||stack[--depth]!=(c=='}'?'{':'['))return false;}
    }
    return quote==0&&depth==0;
}
bool finiteJson(const juce::var& v)
{
    if(v.isDouble())return std::isfinite((double)v);
    if(auto* a=v.getArray()){for(const auto& x:*a)if(!finiteJson(x))return false;}
    if(auto* o=v.getDynamicObject())for(const auto& p:o->getProperties())if(!finiteJson(p.value))return false;
    return true;
}
bool number(const juce::var& v,int low,int high,int& out)
{
    if(!v.isInt()&&!v.isInt64())return false;const auto n=(juce::int64)v;
    if(n<low||n>high)return false;out=(int)n;return true;
}
bool boolean(const juce::var& v,bool& out){if(!v.isBool())return false;out=(bool)v;return true;}
bool names(const juce::var& v,std::vector<std::string>& out)
{
    auto* a=v.getArray();if(!a||a->isEmpty()||a->size()>24)return false;
    for(const auto& x:*a){if(!x.isString())return false;out.push_back(x.toString().toStdString());}return true;
}
bool integers(const juce::var& v,std::size_t count,int low,int high,std::vector<int>& out)
{
    auto* a=v.getArray();if(!a||(std::size_t)a->size()!=count)return false;
    for(const auto& x:*a){int n=0;if(!number(x,low,high,n))return false;out.push_back(n);}return true;
}
struct Reader
{
    const std::uint8_t* p;std::size_t left;
    bool value(float& v){if(left<4)return false;const auto bits=le<std::uint32_t>(p);std::memcpy(&v,&bits,4);p+=4;left-=4;return std::isfinite(v);}
    bool value(double& v){if(left<8)return false;const auto bits=le<std::uint64_t>(p);std::memcpy(&v,&bits,8);p+=8;left-=8;return std::isfinite(v);}
    bool sos(LowbandMimoArtifact::Sos& s){for(auto& v:s)if(!value(v))return false;return true;}
};
}

bool decodeLowbandMimoArtifact(const void* data,std::size_t length,std::shared_ptr<const LowbandMimoArtifact>& result,juce::String& error)
{
    error.clear();
    if(!data||length<headerBytes||length>headerBytes+maxMetadata+maxPayload)return fail(error,"Invalid native MIMO file length.");
    const auto* bytes=static_cast<const std::uint8_t*>(data);
    if(std::memcmp(bytes,"SPMIMO01",8)!=0||le<std::uint32_t>(bytes+8)!=1)return fail(error,"Unknown native MIMO format/version.");
    const auto metadataBytes=le<std::uint32_t>(bytes+12);const auto payloadBytes=le<std::uint64_t>(bytes+16);
    if(metadataBytes==0||metadataBytes>maxMetadata||payloadBytes>maxPayload
       ||metadataBytes>length-headerBytes||payloadBytes!=(std::uint64_t)(length-headerBytes)-metadataBytes)
        return fail(error,"Truncated or oversized native MIMO sections.");
    const char* json=reinterpret_cast<const char*>(bytes+headerBytes);
    if(!boundedJson(json,metadataBytes)||!juce::CharPointer_UTF8::isValidString(json,(int)metadataBytes))return fail(error,"Invalid or deeply nested native MIMO JSON.");
    try
    {
        std::vector<std::uint8_t> signedBytes; signedBytes.reserve(length-32);
        signedBytes.insert(signedBytes.end(),bytes,bytes+24);signedBytes.insert(signedBytes.end(),bytes+56,bytes+length);
        const auto digest=juce::SHA256(signedBytes.data(),signedBytes.size()).getRawData();
        if(std::memcmp(digest.getData(),bytes+24,32)!=0)return fail(error,"Native MIMO checksum mismatch.");
        juce::var meta;auto parsed=juce::JSON::parse(juce::String::fromUTF8(json,(int)metadataBytes),meta);
        if(parsed.failed()||!meta.isObject()||!finiteJson(meta))return fail(error,"Malformed native MIMO metadata.");
        if(meta["format"].toString()!="sparc.mimo.native.v1" || meta["payload_endian"].toString()!="little"
           || !meta["backend"].isString())return fail(error,"Unsupported native MIMO metadata contract.");
        auto a=std::make_shared<LowbandMimoArtifact>();
        const auto backend=meta["backend"].toString();
        if(backend=="fir")a->backend=LowbandMimoArtifact::Backend::fir;
        else if(backend=="iir")a->backend=LowbandMimoArtifact::Backend::iir;
        else return fail(error,"Unknown native MIMO backend.");
        if(!number(meta["sample_rate"],48000,48000,a->sampleRate)||!names(meta["input_ids"],a->inputIds)||!names(meta["output_ids"],a->outputIds))return fail(error,"Invalid native MIMO channel IDs or sample rate.");
        const auto k=a->inputIds.size(),n=a->outputIds.size(),cells=k*n;
        if(!integers(meta["primary_outputs"],k,0,(int)n-1,a->primaryOutputs)||!integers(meta["path_delays_samples"],cells,0,524288,a->pathDelaySamples)
           ||!number(meta["reference_delay_samples"],0,720,a->referenceDelaySamples)
           ||!number(meta["declared_new_buffer_samples"],0,720,a->declaredNewBufferSamples)
           ||!number(meta["maximum_additional_samples"],0,720,a->maximumAdditionalSamples))return fail(error,"Invalid native MIMO timing/mapping.");
        bool baked=false;
        if(!boolean(meta["contains_direct_eq"],a->directEqIncluded)||!boolean(meta["contains_lowband_mimo"],a->lowbandMimoIncluded)
           ||!boolean(meta["reference_baked_in"],baked)||!baked||(!meta["makeup_gain_db"].isDouble()&& !meta["makeup_gain_db"].isInt()))return fail(error,"Missing native MIMO correction ownership.");
        if((double)meta["makeup_gain_db"]!=0.)return fail(error,"Native MIMO automatic makeup is forbidden.");
        if(!meta["status"].isString()||!meta["origin_kind"].isString()||!meta["stage_id"].isString()||!meta["source_package_sha256"].isString())return fail(error,"Missing native MIMO provenance.");
        a->status=meta["status"].toString().toStdString();a->originKind=meta["origin_kind"].toString().toStdString();
        a->stageId=meta["stage_id"].toString().toStdString();a->sourcePackageHash=meta["source_package_sha256"].toString().toStdString();
        if(!boolean(meta["offline_qualified"],a->offlineQualified)||!boolean(meta["timing_qualified"],a->timingQualified))return fail(error,"Invalid native MIMO qualification flags.");
        const auto domain=meta["generator_settings"]["design_domain"];
        if(!domain.isVoid()&&(!domain.isString()||(domain.toString()!="physical"&&domain.toString()!="source")))return fail(error,"Invalid MIMO design domain.");
        a->sourceOnly=domain.toString()=="source";
        if(a->sourceOnly&&a->offlineQualified)return fail(error,"Source-only MIMO cannot claim physical qualification.");
        const char* gates[]={"solver","realized_drive_grid","numeric","direct_gain_limits","direct_acoustic_target","acoustic_target","measured_multipoint_qualification","realized_seat_protection"};
        auto gateObject=meta["gates"];if(!gateObject.isObject())return fail(error,"Missing native MIMO gate evidence.");
        bool passed=true;for(auto name:gates){bool value=false;if(!boolean(gateObject[name],value))return fail(error,"Incomplete native MIMO gate evidence.");passed&=value;}
        if(a->offlineQualified && (!passed||!a->timingQualified||a->status!="offline_validated_pending_physical_acceptance"))return fail(error,"Native MIMO qualification contradicts its evidence.");
        Reader reader{bytes+headerBytes+metadataBytes,(std::size_t)payloadBytes};
        if(a->backend==LowbandMimoArtifact::Backend::fir)
        {
            if(meta["payload_layout"].toString()!="output-input-tap-f32le"||!number(meta["fir_length"],1,524288,a->firLength)
               ||cells*(std::size_t)a->firLength>maxPayload/4||payloadBytes!=cells*(std::size_t)a->firLength*4)return fail(error,"Invalid native FIR payload shape.");
            a->fir.resize(cells*(std::size_t)a->firLength);for(auto& v:a->fir)if(!reader.value(v))return fail(error,"Invalid native FIR coefficient.");
        }
        else
        {
            int lp=0;std::vector<int> directCounts;
            if(meta["payload_layout"].toString()!="feed-parallel-lp-direct-f64le"||!number(meta["parallel_sections"],0,32,a->parallelSections)
               ||!number(meta["lowpass_sections"],0,32,lp)||!integers(meta["direct_section_counts"],n,0,32,directCounts))return fail(error,"Invalid native IIR payload shape.");
            std::size_t directTotal=0;for(int count:directCounts)directTotal+=(std::size_t)count;
            const auto expected=(cells+cells*(std::size_t)a->parallelSections*6+(std::size_t)lp*6+directTotal*6)*8;
            if(payloadBytes!=expected)return fail(error,"Native IIR coefficient count mismatch.");
            a->feed.resize(cells);a->parallel.resize(cells*(std::size_t)a->parallelSections);a->lowpass.resize((std::size_t)lp);a->direct.resize(n);
            for(auto& v:a->feed)if(!reader.value(v))return fail(error,"Invalid IIR feedthrough.");
            for(auto& s:a->parallel)if(!reader.sos(s))return fail(error,"Invalid parallel SOS payload.");
            for(auto& s:a->lowpass)if(!reader.sos(s))return fail(error,"Invalid low-pass SOS payload.");
            for(std::size_t i=0;i<n;++i){a->direct[i].resize((std::size_t)directCounts[i]);for(auto& s:a->direct[i])if(!reader.sos(s))return fail(error,"Invalid direct SOS payload.");}
        }
        if(reader.left!=0)return fail(error,"Unexpected native MIMO trailing payload.");
        std::string reason;if(!validateLowbandMimoArtifact(*a,reason)){error=juce::String(reason);return false;}
        a->metadataJson.assign(json,metadataBytes);a->encodedBytes.assign(bytes,bytes+length);
        result=std::move(a);return true;
    }
    catch(const std::bad_alloc&){return fail(error,"Native MIMO decode allocation failed.");}
}
bool loadLowbandMimoArtifact(const juce::File& file,std::shared_ptr<const LowbandMimoArtifact>& result,juce::String& error)
{
    const auto size=file.getSize();if(size<(juce::int64)headerBytes||size>(juce::int64)(headerBytes+maxMetadata+maxPayload))return fail(error,"Native MIMO file size exceeds limits.");
    juce::MemoryBlock block;if(!file.loadFileAsData(block))return fail(error,"Cannot read native MIMO file.");
    return decodeLowbandMimoArtifact(block.getData(),block.getSize(),result,error);
}
} // namespace xtc
