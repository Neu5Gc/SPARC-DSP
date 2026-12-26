#include "SpatialGraphArchive.h"
#include "MeasuredYawGraph.h"
#include "Spatialization/SpatialGain.h"
#include "Spatialization/SpatialOutputRouting.h"
#include "Spatialization/SpatialPreparationAnalysis.h"
#include "Persistence/RoutingStateSerializer.h"
#include "Spatialization/RmsFirBank.h"
#include "Xtc/Design/FilterDesignTypes.h"
#include <juce_cryptography/juce_cryptography.h>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <set>

namespace xtc::spatial
{
bool compatibleFieldArchiveConfiguration(const SpatialConfiguration& archived,const SpatialConfiguration& restored)
{
    if(!archived.field.enabled&&!restored.field.enabled
        && archived.rendererMode==RendererMode::legacy && restored.rendererMode==RendererMode::legacy)return true;
    if(archived.field.enabled!=restored.field.enabled)return false;
    const auto portableKey=[](SpatialConfiguration c)
    {
        c.sourceMimoRecipe=juce::var{};
        const auto relocate=[](juce::String& path)
        {if(path.isNotEmpty()&&!isBuiltInResponseTarget(path))path="<relocated-asset>";};
        for(auto* bank:{&c.virtualBrirs,&c.speakerBrirs})for(auto& entry:*bank){relocate(entry.stereoFile);relocate(entry.omniFile);}
        for(auto& pose:c.measuredYawPoses)for(auto& entry:pose.assignments)
        {relocate(entry.stereoFile);relocate(entry.omniFile);}
        for(auto& cell:c.matrix)relocate(cell.impulseFile);
        for(auto* routes:{&c.spatialToVirtual,&c.virtualToHardware,&c.customOutputRoutes})for(auto& route:*routes)relocate(route.impulseFile);
        relocate(c.brirPreparation.bassTargetFile);relocate(c.headphoneEtcTargetCsv);relocate(c.headphoneVoicingDonorFile);
        relocate(c.postEq.headphone.impulseFile);relocate(c.postEq.headphone.targetCurveFile);relocate(c.postEq.headphone.transferCurveFile);
        relocate(c.postEq.headphone.referenceSiteFile);relocate(c.postEq.headphone.personalReferenceFile);
        relocate(c.sourceMimoFile); // exact matrix identity remains pinned by SHA256
        relocate(c.learnedHrtfFile); // exact model identity remains pinned by SHA256
        return juce::JSON::toString(serialise(c));
    };
    return portableKey(archived)==portableKey(restored);
}
namespace
{
constexpr char magic[8] { 'S', 'P', 'A', 'R', 'C', 'G', '0', '1' };
constexpr juce::int64 maximumCoefficientBytes = 128ll * 1024 * 1024;
constexpr int maximumMetadataBytes = 16 * 1024 * 1024;
constexpr juce::int64 maximumFileBytes = maximumCoefficientBytes + maximumMetadataBytes + 56;
constexpr size_t maximumPaths = 1024;
constexpr auto frontPairCapability="named-bed-fl-fr-v1";
constexpr auto physicalTrackedCapability="tracked-field-physical-fl-fr-v1";
constexpr int physicalTrackedMagic=0x43545850;

bool physicalTrackedRoute(const SpatialGraphDesign& graph)
{return graph.sceneGraph&&graph.trackedField&&graph.configuration.destination==RenderDestination::speakers&&rendererUsesXtc(graph.configuration);}

std::vector<MimoConvolver::Path> physicalBankPaths(const RmsFirBank& bank)
{
    const std::array<FilterPath,4> order{FilterPath::speakerLeftFromLeft,FilterPath::speakerLeftFromRight,
        FilterPath::speakerRightFromLeft,FilterPath::speakerRightFromRight};
    std::vector<MimoConvolver::Path> paths;
    for(int path=0;path<4;++path)paths.push_back({path%2,path/2,bank.taps[(size_t)order[(size_t)path]]});
    return paths;
}

bool validatePhysicalTrackedBank(const SpatialGraphDesign& graph,juce::String& error)
{
    const bool expected=physicalTrackedRoute(graph);
    if(!expected)
    {
        if(graph.trackedField&&graph.trackedField->physicalXtc)
        {error="A physical tracked XTC bank requires the speaker FL/FR route.";return false;}
        return true;
    }
    const auto& bank=graph.physicalXtc;const auto& fieldBank=graph.trackedField->physicalXtc;
    if(!bank||!fieldBank||graph.trackedStereo||graph.configuration.stereoListening
        ||bank->monoProfile||fieldBank->monoProfile||!std::isfinite(bank->trim)||bank->trim<=0
        ||bank->trim!=fieldBank->trim||bank->taps!=fieldBank->taps)
    {error="Physical tracked XTC requires one complete linear neutral FL/FR bank.";return false;}
    juce::MemoryOutputStream scaled;
    for(const auto& path:physicalBankPaths(*bank))
    {
        if(path.taps.empty()||path.taps.size()>(size_t)MimoConvolver::maxTapsPerPath)
        {error="Invalid physical tracked XTC filter capacity.";return false;}
        for(float value:path.taps)
        {
            if(!std::isfinite(value)||!std::isfinite(value*bank->trim))
            {error="Nonfinite physical tracked XTC coefficient or trim.";return false;}
            scaled.writeFloat(value*bank->trim);
        }
    }
    if(juce::SHA256(scaled.getData(),scaled.getDataSize()).toHexString()!=graph.physicalXtcHash)
    {error="Physical tracked XTC neutral bank/hash mismatch.";return false;}
    return true;
}

bool frontPairOnly(const SpatialGraphDesign& graph)
{return graph.sceneGraph&&graph.configuration.stereoListening&&!graph.configuration.spatialBypassed;}

int payloadVersion(const SpatialGraphDesign& graph,bool outputFilters)
{
    if(graph.trackedField&&graph.trackedField->measuredDirect)return 6;
    return graph.monoProfile?12:graph.decoderReferenceFingerprint.isNotEmpty()?11:
        graph.trackedStereo&&graph.trackedStereo->hrtf->isLearned()?10:
        graph.trackedField&&graph.trackedField->hrtf->isLearned()?9:graph.configuration.stereoXtcTracking?8:
        (graph.configuration.spatialBypassed||graph.configuration.stereoXtc)?7:graph.trackedField
        ?(graph.trackedField->hrtf->interpolation()==SphericalHrtfBank::Interpolation::phaseAligned?6:5):graph.sceneGraph?4:outputFilters?3:2;
}

bool frontPairIngressMatches(const SpatialGraphDesign& graph)
{
    using Path=MimoConvolver::Path;
    const auto matches=[&](const std::vector<Path>& expected)
    {
        if(expected.size()!=graph.upmix.size())return false;
        for(const auto& p:expected)if(std::none_of(graph.upmix.begin(),graph.upmix.end(),[&](const auto& x)
            {return x.input==p.input&&x.output==p.output&&x.taps==p.taps;}))return false;
        return true;
    };
    std::vector<Path> identity;
    for(const auto& source:graph.sceneSources)if(source.gain!=0)identity.push_back({source.input,source.directPort,{source.gain}});
    if(matches(identity))return true;
    // Old fixed Stereo generators compiled the conventional FL/FR panner,
    // including its tiny off-diagonal weights. Preserve those exact archived
    // coefficients; the live front-pair extraction still has fixed identities.
    if(graph.sceneSources!=stereoFrontSources(pcmScene(2,false)))return false;
    const auto stereo=makeLayout(LayoutKind::stereo);ScenePanner panner;juce::String error;
    if(!panner.prepare(stereo,error))return false;
    std::vector<Path> legacy;
    for(const auto& source:pcmScene(2,false))
    {
        ScenePanner::Gains weights;if(!panner.weights(source.pose,source.spread,weights))return false;
        double sum=0;for(float x:weights)sum+=x;
        for(int ear=0;ear<2;++ear)if(weights[(size_t)ear]!=0)
            legacy.push_back({source.input,ear,{(float)(source.gain*weights[(size_t)ear]/sum)}});
    }
    return matches(legacy);
}

bool fail (juce::String& error, const juce::String& message) { error = message; return false; }
using PostEqBanks = std::array<std::vector<PostEqBiquad>,3>;
static_assert(sizeof(double)==8 && std::numeric_limits<double>::is_iec559,
              "Exact archived post EQ requires IEEE754 binary64 doubles.");
constexpr auto postEqExactEncoding = "ieee754-binary64-hex-v1";
juce::String binary64Hex(double value)
{
    std::uint64_t bits=0;std::memcpy(&bits,&value,sizeof(bits));char text[17]{};
    for(int i=15;i>=0;--i){text[i]="0123456789abcdef"[bits&15u];bits>>=4;}
    return juce::String::fromUTF8(text,16);
}
juce::var postEqBanksJson(const PostEqBanks& filters,bool exact)
{
    juce::Array<juce::var> banks;
    for(const auto& bank:filters)
    {
        juce::Array<juce::var> stages;
        for(const auto& c:bank)
        {
            juce::Array<juce::var> values;
            for(double value:{c.b0,c.b1,c.b2,c.a1,c.a2})
                values.add(exact?juce::var(binary64Hex(value)):juce::var(value));
            stages.add(values);
        }
        banks.add(stages);
    }
    return banks;
}
bool readExactPostEq(const juce::var& companion,PostEqBanks& numeric,juce::String& error)
{
    const auto* object=companion.getDynamicObject();const auto* banks=companion["banks"].getArray();
    if(object==nullptr||object->getProperties().size()!=2||!companion["encoding"].isString()
        ||companion["encoding"].toString()!=postEqExactEncoding||banks==nullptr||banks->size()!=3)
        return fail(error,"Invalid exact post EQ encoding or bank count.");
    PostEqBanks exact;
    for(int b=0;b<3;++b)
    {
        const auto* bank=(*banks)[b].getArray();
        if(bank==nullptr||bank->size()>64||(size_t)bank->size()!=numeric[(size_t)b].size())
            return fail(error,"Exact post EQ stage count disagrees with numeric banks.");
        for(const auto& stage:*bank)
        {
            const auto* values=stage.getArray();
            if(values==nullptr||values->size()!=5)return fail(error,"Invalid exact post EQ stage.");
            std::array<double,5> decoded{};
            for(int i=0;i<5;++i)
            {
                const auto& value=values->getReference(i);const auto hex=value.toString();
                if(!value.isString()||hex.length()!=16||!hex.containsOnly("0123456789abcdefABCDEF"))
                    return fail(error,"Exact post EQ coefficients require sixteen hexadecimal digits.");
                std::uint64_t bits=0;
                for(const auto c:hex)
                    bits=(bits<<4)|(std::uint64_t)(c>='0'&&c<='9'?c-'0':c>='a'&&c<='f'?c-'a'+10:c-'A'+10);
                std::memcpy(&decoded[(size_t)i],&bits,sizeof(bits));
                if(!std::isfinite(decoded[(size_t)i]))return fail(error,"Non-finite exact post EQ coefficient.");
            }
            exact[(size_t)b].push_back({decoded[0],decoded[1],decoded[2],decoded[3],decoded[4]});
        }
    }
    if(!validatePostEqFilters(exact,error))return false;
    // Numeric banks intentionally use the historic JSON precision. Compare to
    // that writer's parsed projection, not to the original binary64 values.
    const auto projected=juce::JSON::parse(juce::JSON::toString(postEqBanksJson(exact,false),true));
    for(int b=0;b<3;++b)for(size_t s=0;s<numeric[(size_t)b].size();++s)
    {
        const auto& c=numeric[(size_t)b][s];const std::array<double,5> values{c.b0,c.b1,c.b2,c.a1,c.a2};
        for(int i=0;i<5;++i)
        {
            const double expected=(double)projected[b][(int)s][i];
            if(std::memcmp(&values[(size_t)i],&expected,sizeof(double))!=0)
                return fail(error,"Exact post EQ coefficients conflict with numeric banks.");
        }
    }
    numeric=std::move(exact);return true;
}
PerceptualFieldSettings archiveFieldRecipe(const SpatialConfiguration& c)
{
    auto field=c.field;
    // Tracked Stereo deliberately disables the configuration's ordinary field;
    // its factory enables a private synthesis snapshot instead. Hash that same
    // effective policy, without changing the stored configuration or old paths.
    if(c.stereoXtcTracking&&!c.spatialBypassed){field.enabled=true;if(field.mode==0)field.mode=1;}
    return field;
}
juce::var exactDecoderWindow(double window)
{
    auto* o=new juce::DynamicObject;o->setProperty("encoding",postEqExactEncoding);
    o->setProperty("windowMs",binary64Hex(window));return o;
}
bool readExactDecoderWindow(const juce::var& value,double& numeric,juce::String& error)
{
    const auto* object=value.getDynamicObject();const auto hex=value["windowMs"].toString();
    if(!object||object->getProperties().size()!=2||!value["encoding"].isString()
        ||value["encoding"].toString()!=postEqExactEncoding||!value["windowMs"].isString()
        ||hex.length()!=16||!hex.containsOnly("0123456789abcdefABCDEF"))
        return fail(error,"Invalid exact decoder-window companion.");
    std::uint64_t bits=0;for(const auto c:hex)
        bits=(bits<<4)|(std::uint64_t)(c>='0'&&c<='9'?c-'0':c>='a'&&c<='f'?c-'a'+10:c-'A'+10);
    double exact=0;std::memcpy(&exact,&bits,sizeof(exact));
    if(!std::isfinite(exact)||exact<.5||exact>10)return fail(error,"Exact decoder window must be finite and within 0.5..10ms.");
    juce::Array<juce::var> input;input.add(exact);
    const auto projected=juce::JSON::parse(juce::JSON::toString(juce::var(input),true));
    const double expected=(double)projected[0];
    if(std::memcmp(&numeric,&expected,sizeof(double))!=0)return fail(error,"Exact decoder window conflicts with its numeric projection.");
    numeric=exact;return true;
}
bool boundedJsonNesting (const char* text, size_t length)
{
    // JUCE's JSON parser recursively descends before finiteJson can validate
    // the resulting tree. Bound nesting first, without allocating that tree.
    char containers[32] {};
    size_t depth = 0;
    char quote = 0;
    bool escaped = false;
    for (size_t i = 0; i < length; ++i)
    {
        const auto c = text[i];
        if (quote != 0)
        {
            if (escaped) escaped = false;
            else if (c == '\\') escaped = true;
            else if (c == quote) quote = 0;
            continue;
        }
        // JUCE accepts single-quoted strings as well as standard JSON strings.
        if (c == '"' || c == '\'') { quote = c; continue; }
        if (c == '{' || c == '[')
        {
            if (depth == sizeof (containers)) return false;
            containers[depth++] = c;
        }
        else if (c == '}' || c == ']')
        {
            if (depth == 0 || containers[depth - 1] != (c == '}' ? '{' : '[')) return false;
            --depth;
        }
    }
    return quote == 0 && depth == 0;
}
bool finiteJson (const juce::var& value, int depth = 0)
{
    if (depth > 32) return false;
    if (value.isDouble()) return std::isfinite ((double) value);
    if (const auto* array = value.getArray())
    {
        if (array->size() > 65536) return false;
        for (const auto& item : *array) if (! finiteJson (item, depth + 1)) return false;
    }
    if (const auto* object = value.getDynamicObject())
        for (const auto& property : object->getProperties())
            if (! finiteJson (property.value, depth + 1)) return false;
    return true;
}
bool integer (const juce::var& value, int minimum, int maximum, int& result)
{
    if (! value.isInt() && ! value.isInt64()) return false;
    const auto number = (juce::int64) value;
    if (number < minimum || number > maximum) return false;
    result = (int) number; return true;
}
constexpr auto roomPreviewCapability="room-fl-before-xtc-output-v1";
constexpr auto roomPreviewEncoding="float32-le-peak-bins-v1";
size_t previewStride(size_t samples)
{size_t stride=1;while((samples+stride-1)/stride>16384)stride*=2;return stride;}
bool validateRoomPreview(const SpatialImpulsePreview& preview,juce::String& error)
{
    if(!preview||preview.samples>1048576||preview.sampleRate!=48000
        ||preview.samplesPerBin!=previewStride(preview.samples)||preview.scope.getNumBytesAsUTF8()>2048)
        return fail(error,"Invalid room impulse preview size, scale or time convention.");
    double maximum=-160;
    for(const auto& ear:preview.peakDb)
    {
        size_t count=(preview.samples+preview.samplesPerBin-1)/preview.samplesPerBin,level=0;
        for(;;)
        {
            if(level>=ear.size()||ear[level].size()!=count)return fail(error,"Invalid room impulse preview pyramid shape.");
            for(size_t n=0;n<count;++n)
            {
                const auto value=ear[level][n];
                if(!std::isfinite(value)||value< -160||value>800)return fail(error,"Invalid room impulse preview dB value.");
                if(level==0)maximum=std::max(maximum,(double)value);
                else
                {const auto& previous=ear[level-1];if(value!=(2*n+1<previous.size()?std::max(previous[2*n],previous[2*n+1]):previous[2*n]))return fail(error,"Room impulse preview peak levels disagree.");}
            }
            ++level;if(count==1)break;count=(count+1)/2;
        }
        if(level!=ear.size())return fail(error,"Trailing room impulse preview levels.");
    }
    return maximum==preview.maximumDb||fail(error,"Room impulse preview maximum disagrees with its data.");
}
bool roomPreviewJson(const SpatialGraphDesign& graph,juce::var& value,juce::String& error)
{
    const auto& preview=graph.roomImpulsePreview;if(!preview||!*preview)return true;
    if(!graph.sceneGraph||graph.configuration.stereoListening||graph.configuration.spatialBypassed||findChannel(graph.sceneBasis,"FL")<0
        ||!validateRoomPreview(*preview,error))return fail(error,"Invalid separated room preview capability: "+error);
    juce::MemoryOutputStream blob;for(const auto& ear:preview->peakDb)for(float x:ear[0])blob.writeFloat(x);
    auto* o=new juce::DynamicObject;value=juce::var(o);
    o->setProperty("capability",roomPreviewCapability);o->setProperty("encoding",roomPreviewEncoding);
    o->setProperty("sampleRate",48000);o->setProperty("samples",(int)preview->samples);o->setProperty("samplesPerBin",(int)preview->samplesPerBin);
    o->setProperty("timeOrigin","prepared-sample-0");o->setProperty("extent","sample-count-exclusive-end");o->setProperty("reference","unit-amplitude-0dB");
    o->setProperty("scope",preview->scope);o->setProperty("blob",juce::Base64::toBase64(blob.getData(),blob.getDataSize()));return true;
}
bool readRoomPreview(const juce::var& value,SpatialGraphDesign& graph,juce::String& error)
{
    int rate=0,samples=0,stride=0;
    const auto* o=value.getDynamicObject();
    if(!o||o->getProperties().size()!=10||!graph.sceneGraph||graph.configuration.stereoListening||graph.configuration.spatialBypassed||findChannel(graph.sceneBasis,"FL")<0
        ||value["capability"].toString()!=roomPreviewCapability||value["encoding"].toString()!=roomPreviewEncoding
        ||value["timeOrigin"].toString()!="prepared-sample-0"||value["extent"].toString()!="sample-count-exclusive-end"||value["reference"].toString()!="unit-amplitude-0dB"
        ||!integer(value["sampleRate"],48000,48000,rate)||!integer(value["samples"],1,1048576,samples)
        ||!integer(value["samplesPerBin"],1,64,stride)||(size_t)stride!=previewStride((size_t)samples)
        ||!value["scope"].isString()||value["scope"].toString().getNumBytesAsUTF8()>2048||!value["blob"].isString())
        return fail(error,"Invalid separated room preview metadata.");
    const size_t count=((size_t)samples+(size_t)stride-1)/(size_t)stride;
    const size_t bytes=count*2*sizeof(float),encodedLength=4*((bytes+2)/3);
    const auto encoded=value["blob"].toString();
    // Check the exact bounded decoded extent before any blob allocation.
    if((size_t)encoded.length()!=encodedLength||!encoded.containsOnly("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/="))
        return fail(error,"Invalid room preview blob length or alphabet.");
    juce::MemoryOutputStream blob(bytes);
    if(!juce::Base64::convertFromBase64(blob,encoded)||blob.getDataSize()!=bytes
        ||juce::Base64::toBase64(blob.getData(),blob.getDataSize())!=encoded)
        return fail(error,"Invalid or noncanonical room preview blob.");
    auto preview=std::make_shared<SpatialImpulsePreview>();preview->samples=(size_t)samples;preview->samplesPerBin=(size_t)stride;
    preview->scope=value["scope"].toString();juce::MemoryInputStream input(blob.getData(),bytes,false);
    for(auto& ear:preview->peakDb)
    {
        std::vector<float> first(count);for(auto& x:first){x=input.readFloat();if(!std::isfinite(x)||x< -160||x>800)return fail(error,"Invalid room preview blob dB value.");preview->maximumDb=std::max(preview->maximumDb,(double)x);}
        ear.push_back(std::move(first));while(ear.back().size()>1)
        {const auto& previous=ear.back();std::vector<float> next((previous.size()+1)/2);for(size_t n=0;n<next.size();++n)next[n]=2*n+1<previous.size()?std::max(previous[2*n],previous[2*n+1]):previous[2*n];ear.push_back(std::move(next));}
    }
    if(!validateRoomPreview(*preview,error))return false;graph.roomImpulsePreview=std::move(preview);return true;
}
// Version 12 is a fixed-Stereo nonlinear capability, never a legacy FIR bank.
static_assert(sizeof(float)==4&&std::numeric_limits<float>::is_iec559,"Mono archives require IEEE754 binary32 coefficients.");
constexpr auto monoArchiveCapabilityV1="fixed-stereo-common-v1";
constexpr auto monoArchiveCapabilityV2="fixed-stereo-common-v2";
constexpr int monoPayloadMagic=0x314f4e4d;
juce::String monoFingerprintHex(std::uint64_t bits)
{
    char text[17]{};for(int i=15;i>=0;--i){text[i]="0123456789abcdef"[bits&15u];bits>>=4;}
    return juce::String::fromUTF8(text,16);
}
bool monoRequested(const SpatialConfiguration& c)
{return !c.spatialBypassed&&c.headphoneRoom.mode!=0&&c.headphoneRoom.generator.monoCorrection!=generation::MonoCorrectionMode::off;}
juce::int64 monoPayloadBytes(const SpatialGraphDesign& graph)
{
    if(!graph.monoProfile)return 0;
    juce::int64 count=(juce::int64)graph.monoProfile->delta.size();
    for(const auto& p:graph.monoParentW4)count+=(juce::int64)p.size();
    return (graph.monoProfile->profileVersion==2?120:108)+4*count;
}
juce::var monoArchiveMetadata(const MonoCorrectionProfile& p)
{
    auto* o=new juce::DynamicObject;o->setProperty("capability",p.profileVersion==2?monoArchiveCapabilityV2:monoArchiveCapabilityV1);
    o->setProperty("profileVersion",p.profileVersion);
    o->setProperty("fingerprint",monoFingerprintHex(p.fingerprint()));return o;
}
bool validateMonoArchiveMetadata(const juce::var& value,juce::String& error)
{
    const auto* o=value.getDynamicObject();int version=0;
    if(!o||o->getProperties().size()!=3||!value["capability"].isString()
       ||!integer(value["profileVersion"],1,2,version)
       ||value["capability"].toString()!=(version==2?monoArchiveCapabilityV2:monoArchiveCapabilityV1)
       ||!value["fingerprint"].isString()||value["fingerprint"].toString().length()!=16
       ||!value["fingerprint"].toString().containsOnly("0123456789abcdef"))
        return fail(error,"Unsupported or partial nonlinear mono archive capability.");
    return true;
}
void writeMonoPayload(juce::OutputStream& out,const SpatialGraphDesign& graph)
{
    const auto& p=*graph.monoProfile;out.writeInt(monoPayloadMagic);out.writeInt(p.profileVersion);
    out.writeInt((int)p.mode);out.writeInt(p.analysisSize);
    for(double x:{p.sampleRate,p.budgetMs,p.detectorSeconds,p.confidenceThreshold,p.levelGainDb,p.energyGainUpper})out.writeDouble(x);
    out.writeInt64((juce::int64)p.parentFingerprint);out.writeInt64((juce::int64)p.fingerprint());
    out.writeDouble(graph.monoReferenceGainLinear);
    if(p.profileVersion==2)
    {out.writeInt((int)p.quality);out.writeInt(p.referenceDelaySamples);out.writeInt(p.overlapFactor);}
    const auto writeVector=[&](const std::vector<float>& v){out.writeInt((int)v.size());for(float x:v)out.writeFloat(x);};
    writeVector(p.delta);for(const auto& path:graph.monoParentW4)writeVector(path);
}
bool readMonoPayload(juce::MemoryInputStream& in,const juce::var& metadata,SpatialGraphDesign& graph,juce::String& error)
{
    const auto remaining=[&]{return in.getTotalLength()-in.getPosition();};
    if(!validateMonoArchiveMetadata(metadata,error))return false;
    const int profileVersion=(int)metadata["profileVersion"];
    if(remaining()<(profileVersion==2?120:108)||in.readInt()!=monoPayloadMagic||in.readInt()!=profileVersion)
        return fail(error,"Missing, truncated or unsupported mono profile payload.");
    auto p=std::make_shared<MonoCorrectionProfile>();p->profileVersion=profileVersion;const int mode=in.readInt();
    if(mode<1||mode>2)return fail(error,"Invalid archived mono profile mode.");
    p->mode=(generation::MonoCorrectionMode)mode;p->analysisSize=in.readInt();
    p->sampleRate=in.readDouble();p->budgetMs=in.readDouble();p->detectorSeconds=in.readDouble();
    p->confidenceThreshold=in.readDouble();p->levelGainDb=in.readDouble();p->energyGainUpper=in.readDouble();
    p->parentFingerprint=(std::uint64_t)in.readInt64();const auto fingerprint=(std::uint64_t)in.readInt64();
    graph.monoReferenceGainLinear=in.readDouble();
    if(profileVersion==2)
    {
        const int quality=in.readInt();
        if(quality<1||quality>3)return fail(error,"Invalid archived mono quality.");
        p->quality=(generation::MonoCorrectionQuality)quality;
        p->referenceDelaySamples=in.readInt();p->overlapFactor=in.readInt();
    }
    const auto readVector=[&](std::vector<float>& v,int maximum)
    {
        if(remaining()<4)return fail(error,"Truncated mono coefficient count.");const int count=in.readInt();
        if(count<1||count>maximum||remaining()<(juce::int64)count*4)return fail(error,"Invalid mono coefficient length.");
        v.resize((size_t)count);for(float& x:v){x=in.readFloat();if(!std::isfinite(x))return fail(error,"Nonfinite mono coefficient.");}
        return true;
    };
    if(!readVector(p->delta,8192))return false;
    for(auto& path:graph.monoParentW4)if(!readVector(path,32768))return false;
    if(!p->valid()||fingerprint!=p->fingerprint()||metadata["fingerprint"].toString()!=monoFingerprintHex(fingerprint))
        return fail(error,"Invalid mono profile or exact fingerprint mismatch.");
    // Configuration JSON is the legacy numeric projection. Restore the exact
    // binary64 budget only after proving agreement with that writer's projection.
    juce::Array<juce::var> exact;exact.add(p->budgetMs);
    const auto projected=juce::JSON::parse(juce::JSON::toString(juce::var(exact),true));
    const double expected=(double)projected[0],numeric=graph.configuration.headphoneRoom.generator.monoLatencyBudgetMs;
    if(std::memcmp(&numeric,&expected,sizeof(double))!=0)return fail(error,"Exact mono budget conflicts with its numeric projection.");
    graph.configuration.headphoneRoom.generator.monoLatencyBudgetMs=p->budgetMs;graph.monoProfile=std::move(p);return true;
}
bool validatePaths (const std::vector<MimoConvolver::Path>& paths, int inputs, int outputs,
                    juce::int64& totalBytes, juce::String& error)
{
    if (paths.size() > maximumPaths) return fail (error, "Spatial archive has too many matrix paths.");
    std::set<std::pair<int, int>> occupied;
    totalBytes += 4;
    for (const auto& path : paths)
    {
        if (path.input < 0 || path.input >= inputs || path.output < 0 || path.output >= outputs
            || path.taps.empty() || path.taps.size() > (size_t) MimoConvolver::maxTapsPerPath
            || ! occupied.emplace (path.output, path.input).second)
            return fail (error, "Spatial archive has an invalid or duplicate matrix path.");
        const auto bytes = (juce::int64) path.taps.size() * 4 + 12;
        if (totalBytes > maximumCoefficientBytes - bytes) return fail (error, "Spatial archive coefficient budget exceeds 128 MiB.");
        totalBytes += bytes;
        for (const auto value : path.taps)
            if (! std::isfinite (value)) return fail (error, "Spatial archive contains a non-finite FIR coefficient.");
    }
    return true;
}
bool validateGraph (const SpatialGraphDesign& graph, juce::String& error,
                    const OutputMatrixFilters* outputFilters = nullptr)
{
    if(!measuredYawMatches(graph))return fail(error,"Missing or inconsistent measured yaw transfer.");
    if(!validateMonoGraphAdmission(graph,error))return false;
    if(!validatePhysicalTrackedBank(graph,error))return false;
    if(graph.monoProfile)
    {
        if(graph.decoderReferenceFingerprint.isNotEmpty())return fail(error,"Mono capability cannot reuse a separate decoder-reference archive policy.");
        const auto standard=makeLayout(LayoutKind::stereo);const auto& b=graph.sceneBasis.channels;
        if(b.size()!=3||!b[2].isLfe)return fail(error,"Mono archive requires the fixed stereo target basis.");
        for(size_t i=0;i<2;++i)if(b[i].id!=standard.channels[i].id||b[i].isLfe
            ||b[i].azimuthDegrees!=standard.channels[i].azimuthDegrees||b[i].elevationDegrees!=standard.channels[i].elevationDegrees
            ||b[i].distanceMetres!=standard.channels[i].distanceMetres)return fail(error,"Mono archive changed its stereo target geometry.");
    }
    for(int value:{graph.appliedBrirTrimSamples,graph.appliedTargetTrimSamples,
        graph.suggestedBrirTrimSamples,graph.suggestedTargetTrimSamples})
        if(value<0||value>262144)return fail(error,"Invalid recording-prefix metadata.");
    if(graph.targetReferenceSamples.processing<0||graph.roomReferenceSamples<0
        ||graph.targetReferenceSamples.processing>130304||graph.roomReferenceSamples>130304
        ||graph.targetReferenceSamples.brirLead<0||graph.targetReferenceSamples.brirLead>=262144
        ||graph.targetReferenceSamples.processing+graph.roomReferenceSamples>graph.referenceDelaySamples)
        return fail(error,"Invalid per-stage reference metadata.");
    if(!std::isfinite(graph.estimatedPeakGainDb)||std::abs(graph.estimatedPeakGainDb)>2000
        ||!std::isfinite(graph.recommendedGainDb)||graph.recommendedGainDb<minimumSpatialAutoGainDb
        ||graph.recommendedGainDb>maximumSpatialAutoGainDb
        ||!std::isfinite(graph.appliedGainDb)||graph.appliedGainDb<minimumSpatialAutoGainDb-24
        ||graph.appliedGainDb>maximumSpatialAutoGainDb+24)
        return fail(error,"Invalid Spatializer gain metadata.");
    if(graph.hasGainEstimate&&graph.configuration.rawBrirPlayback
        &&std::abs(graph.appliedGainDb-(graph.configuration.fixedRmsGain?0.0:((graph.configuration.spatialAutoGain?graph.recommendedGainDb:0.0)
                                        +graph.configuration.spatialGainTrimDb)))>1e-8)
        return fail(error,"Spatializer gain metadata disagrees with its configuration.");
    if (! graph || graph.matrixInputs > 32 || graph.virtualChannels > 32 || graph.physicalOutputs > 32
        || graph.referenceDelaySamples < 0 || graph.referenceDelaySamples > 130304
        || graph.outputBindings.size() != (size_t) graph.physicalOutputs)
        return fail (error, "Invalid spatial archive dimensions, reference delay or output bindings.");
    SpatialConfiguration checked;
    if (! deserialise (serialise (graph.configuration), checked, error)) return false;
    // Validate and preserve the actual primitive's exact window before policy
    // hashing; a JSON projection must not move it across a half-sample boundary.
    if(perceptualFieldPreparationPolicy(graph.configuration).decoderContext==DecoderReferenceContext::measuredNonModelledScene)
    {
        const double window=graph.configuration.field.directWindowMs;
        if(!std::isfinite(window)||window<.5||window>10)return fail(error,"Invalid exact prepared decoder window.");
        checked.field.directWindowMs=window;
    }
    if(!validatePreparedDecoderReference(checked,graph.decoderReferenceFingerprint,error))return false;
    if(graph.decoderReferenceFingerprint.isNotEmpty()&&(!graph.sceneGraph||graph.trackedField||graph.trackedStereo))
        return fail(error,"Separate decoder reference requires an ordinary measured Scene archive.");
    auto frontalEq=checked.postEq;
    if(graph.sceneGraph)frontalEq.enabled=checked.rawHeadphoneEqEnabled&&checked.destination==RenderDestination::headphones
        &&(!checked.spatialBypassed||std::any_of(graph.outputBindings.begin(),graph.outputBindings.end(),[](const auto& o){return o.role==OutputRole::headphone;}));
    else if(checked.rawBrirPlayback)frontalEq.enabled=checked.rawHeadphoneEqEnabled
        &&((!checked.field.enabled&&checked.rendererMode==RendererMode::legacy)||checked.destination==RenderDestination::headphones);
    else if(checked.destination!=RenderDestination::headphones)frontalEq.enabled=false;
    if(frontalEq.headphone.enabled&&frontalEq.headphone.frontalReferenceEnabled&&!frontalEq.enabled
        &&checked.destination==RenderDestination::headphones
        &&std::any_of(graph.postEqFilters.begin(),graph.postEqFilters.end(),[](const auto& bank){return !bank.empty();}))
        return fail(error,"Disabled personal frontal correction contains archived filters.");
    if(!validatePostEqSourceContext(frontalEq,graph.sceneGraph&&checked.spatialBypassed&&checked.inputCount==2
        ?PostEqSourceContext::dryStereoHeadphones:PostEqSourceContext::unknown,error))return false;
    const auto effectiveField=archiveFieldRecipe(checked);
    if(effectiveField.lateModel==1&&effectiveField.enabled&&fieldHasLate(effectiveField.mode))
    {
        if(effectiveField.taps-(int)std::lround(effectiveField.latePredelayMs*48)<1024)return fail(error,"Directional Late archive has insufficient post-predelay support.");
        const auto policy=perceptualLatePolicy(effectiveField.room);
        const std::array<double,3> material{policy.lowMultiplier,policy.midMultiplier,policy.highMultiplier};
        for(const auto& row:effectiveField.directionalRtSeconds)for(size_t b=0;b<3;++b)
            if(row[b]*material[b]<.05||row[b]*material[b]>3)return fail(error,"Directional Late archive has unsupported material-damped decay.");
    }
    if(!checked.spatialBypassed&&checked.destination==RenderDestination::headphones&&checked.headphoneRoom.mode==1&&checked.headphoneRoom.generator.centreAmount>0)
        return fail(error,"Positive centre research filters are not approved for archived playback.");
    const bool needsTracked=usesModelledBrir(checked);
    if(needsTracked!=bool(graph.trackedField))return fail(error,"Tracked renderer archive is missing its factorized bank or has inconsistent policy.");
    if((checked.stereoXtcTracking&&!checked.spatialBypassed)!=bool(graph.trackedStereo))
        return fail(error,"Missing or inconsistent pose-adaptive Stereo XTC model.");
    if(graph.trackedStereo)
    {
        const auto& s=*graph.trackedStereo;
        if(perceptualLateRecipeFingerprint(s.field)!=perceptualLateRecipeFingerprint(effectiveField))
            return fail(error,"Tracked Stereo Late recipe fingerprint mismatch.");
        if(s.hrtf&&s.hrtf->isLearned()&&s.hrtf->learnedFingerprint()!=checked.learnedHrtfSha256)return fail(error,"Tracked Stereo XTC model fingerprint mismatch.");
        if(graph.trackedField||!graph.sceneGraph||!checked.stereoXtc||graph.sceneBasis.channels.size()!=3||!s.hrtf
            ||(!s.hrtf->isLearned()&&s.hrtf->directions()!=2522)||s.hrtf->isLearned()!=checked.learnedHrtfEnabled||s.neutralTransfer.size()!=2||graph.referenceDelaySamples!=TrackedStereoXtcDesign::commonDelay
            ||!std::isfinite(s.distanceMetres)||s.distanceMetres<1.5||s.distanceMetres>3||s.distanceMetres!=checked.trackingDistanceMetres
            ||!std::isfinite(s.effectiveEarSpacingCm)||s.effectiveEarSpacingCm<10||s.effectiveEarSpacingCm>25
            ||!validPerceptualField(s.field,true)||s.field.taps>131072||s.maximumSupport()>MimoConvolver::maxTapsPerPath||s.xtcSettings.mode!=1||!s.xtcSettings.useSpeakerGenerator
            ||!validHeadphoneRoomSettings(s.xtcSettings)||s.xtcSettings.decayEnabled||s.xtcSettings.matchReferenceLevel
            ||s.xtcSettings.physicalReferencePlayback!=checked.headphoneRoom.physicalReferencePlayback)
            return fail(error,"Invalid pose-adaptive Stereo XTC policy or capacity.");
        for(int ear=0;ear<2;++ear)
        {
            const int out=graph.trackedEars[(size_t)ear];if(out<0||out>=graph.physicalOutputs)return fail(error,"Invalid tracked stereo ear index.");
            const auto& endpoint=graph.outputBindings[(size_t)out];
            if(endpoint.role!=OutputRole::headphone||endpoint.speakerPosition!=(ear==0?"HPL":"HPR"))return fail(error,"Tracked stereo ear identity mismatch.");
            for(int input=0;input<2;++input)
            {
                const auto& taps=s.neutralTransfer[(size_t)input].ears[(size_t)ear];
                const auto p=std::find_if(graph.outputs.begin(),graph.outputs.end(),[&](const auto& path){return path.input==input&&path.output==out&&path.taps==taps;});
                if(taps.size()!=(size_t)s.maximumSupport()||p==graph.outputs.end())return fail(error,"Tracked stereo exact neutral transfer mismatch.");
            }
        }
        if(graph.outputs.size()!=4)return fail(error,"Tracked stereo contains extra input/output paths.");
    }
    if(graph.trackedField)
    {
        const auto& field=*graph.trackedField;
        const auto lateFingerprint=perceptualLateRecipeFingerprint(effectiveField);
        if(field.lateRecipeFingerprint!=lateFingerprint)return fail(error,"Tracked Late recipe fingerprint is missing or mismatched.");
        if(lateFingerprint.isNotEmpty())
        {
            if(field.late.size()!=8)return fail(error,"Directional Late archive requires exactly eight diagonal paths.");
            std::array<bool,8> seen{};const int predelay=(int)std::lround(checked.field.latePredelayMs*48);
            for(const auto& path:field.late)
            {
                if(path.input<0||path.input>=8||path.output!=path.input||seen[(size_t)path.input]||path.taps.size()!=(size_t)checked.field.taps)
                    return fail(error,"Directional Late archive has duplicate, non-diagonal or incomplete paths.");
                seen[(size_t)path.input]=true;
                for(int n=0;n<std::min(predelay,(int)path.taps.size());++n)if(path.taps[(size_t)n]!=0)
                    return fail(error,"Directional Late archive precedes its selected predelay.");
            }
        }
        if(field.hrtf&&field.hrtf->isLearned()&&field.hrtf->learnedFingerprint()!=checked.learnedHrtfSha256)return fail(error,"Tracked BRIR model fingerprint mismatch.");
        if(!graph.sceneGraph||!field||(!field.hrtf&&!field.measuredDirect)
            ||(field.hrtf&&((!field.hrtf->isLearned()&&field.hrtf->directions()!=2522)||field.hrtf->isLearned()!=checked.learnedHrtfEnabled))||graph.virtualChannels!=25
            ||graph.trackedEars[0]<0||graph.trackedEars[1]<0||graph.trackedEars[0]==graph.trackedEars[1]
            ||graph.trackedEars[0]>=graph.physicalOutputs||graph.trackedEars[1]>=graph.physicalOutputs)
            return fail(error,"Invalid tracked bank geometry/endpoints.");
        SpatialLayout arrivals;TrackedBrirFieldDesign::arrivalGeometry(graph.sceneBasis,arrivals);
        if(field.sources.channels.size()!=25||field.arrivals.channels.size()!=32||graph.sceneBasis.channels.size()!=25)return fail(error,"Invalid tracked geometry size.");
        for(size_t i=0;i<25;++i)
        {
            const auto& a=graph.sceneBasis.channels[i];const auto& b=field.sources.channels[i];
            if(a.id!=b.id||a.azimuthDegrees!=b.azimuthDegrees||a.elevationDegrees!=b.elevationDegrees||a.isLfe!=b.isLfe)return fail(error,"Tracked source geometry differs from its bank.");
        }
        if(!graph.sceneBasis.channels.back().isLfe)return fail(error,"Tracked LFE port must be last.");
        for(size_t i=0;i<32;++i)
        {const auto& a=field.arrivals.channels[i];const auto& b=arrivals.channels[i];if(a.id!=b.id||a.azimuthDegrees!=b.azimuthDegrees||a.elevationDegrees!=b.elevationDegrees||a.isLfe!=b.isLfe)return fail(error,"Tracked arrival geometry differs from the archived basis.");}
        if(field.measuredDirect&&(checked.destination!=RenderDestination::headphones||checked.learnedHrtfEnabled
            ||!checked.continuousBrir||(field.measuredDirect->formatVersion()!=2&&checked.field.directPolicy!=1)||frontPairOnly(graph)
            ||checked.stereoXtc||graph.referenceDelaySamples!=field.referenceSample()))
            return fail(error,"Measured tracked Direct does not match its headphone field or timing.");
        if(field.measuredDirect&&((field.measuredDirect->formatVersion()==2&&field.hrtf)||(field.measuredDirect->formatVersion()==1&&!field.hrtf)))
            return fail(error,"Sparse Direct representation has an inconsistent optional dense grid.");
        juce::int64 trackedBytes=(field.hrtf?field.hrtf->serializedSize():0)+(field.measuredDirect?field.measuredDirect->serializedSize():0);
        if(!validatePaths(field.room,25,24,trackedBytes,error)||!validatePaths(field.late,8,8,trackedBytes,error)
            ||!validatePaths(field.lateInjection,25,8,trackedBytes,error)||field.lfeFilter.empty()||field.lfeFilter.size()>8192)return false;
        for(const auto& path:field.lateInjection)if(path.taps.size()!=1)return fail(error,"Late injection must be a fixed matrix.");
        const bool colourRequired=checked.field.room.profile&&(checked.field.room.algorithm==2||checked.field.room.algorithm==3)&&fieldHasLate(checked.field.mode);
        if(field.lateColour.size()!=(colourRequired?25u:0u))return fail(error,"Late colour does not match its generation policy.");
        for(const auto& gains:field.lateColour)if(!validPerceptualLateColour(gains))return fail(error,"Invalid passive late source colour.");
        for(float x:field.lfeFilter)if(!std::isfinite(x))return fail(error,"Nonfinite tracked LFE filter.");
        for(int ear=0;ear<2;++ear)
        {
            const auto& endpoint=graph.outputBindings[(size_t)graph.trackedEars[(size_t)ear]];
            const bool physical=physicalTrackedRoute(graph);
            if(endpoint.role!=(physical?OutputRole::speaker:OutputRole::headphone)
                ||endpoint.speakerPosition!=(physical?(ear==0?"FL":"FR"):(ear==0?"HPL":"HPR")))
                return fail(error,"Tracked output binding differs from its headphone or physical FL/FR identity.");
        }
    }
    if (!graph.sceneGraph && (graph.matrixInputs != (usesUpmixPlugin(checked) ? checked.pluginOutputChannels : checked.inputCount)
        || graph.virtualChannels != ((checked.rendererMode==RendererMode::direct||checked.rendererMode==RendererMode::xtcOnly)
            ?std::max(2,checked.inputCount):(int) makeLayout (checked.virtualLayout).channels.size())))
        return fail (error, "Spatial archive dimensions disagree with its configuration.");
    for (const auto& output : graph.outputBindings)
        if (! isValidOutputSource (output.source) || (int) output.role < 0 || (int) output.role > (int) OutputRole::custom
            || output.speakerPosition.length() > 128)
            return fail (error, "Invalid spatial archive output binding.");
    const bool upmixOnly = checked.rawBrirPlayback && checked.upmixInstalled && !checked.enabled
        && checked.explicitOutputRouting && graph.binaural.empty() && graph.outputs.empty();
    const bool onlyFronts=frontPairOnly(graph);
    const bool absentFrontPair=onlyFronts&&std::all_of(graph.sceneSources.begin(),graph.sceneSources.end(),[](const auto& s){return s.gain==0;});
    if ((graph.upmix.empty()&&!absentFrontPair) || (!upmixOnly && ((!graph.sceneGraph&&graph.binaural.empty()) || graph.outputs.empty())))
        return fail (error, "Spatial archive must contain all three prepared matrix stages.");
    if(graph.sceneGraph)
    {
        if(outputFilters&&!sceneEndpointIdentity(checked,*outputFilters,graph.physicalOutputs))return fail(error,"Scene archives require identity endpoint publication.");
        for(const auto& path:graph.outputs)
            if(juce::isPositiveAndBelow(path.output,(int)graph.outputBindings.size())
                &&graph.outputBindings[(size_t)path.output].role==OutputRole::none)
                return fail(error,"This Scene contains audio on an unused None output. Assign Custom or a speaker role and prepare a new Project.");
        SceneSettings scene=checked.scene;scene.sources=graph.sceneSources;
        auto expected=checked.spatialBypassed?spatialBypassSources(checked):checked.scene.sources.empty()?pcmScene(checked.inputCount,checked.directPcmSideSurround):checked.scene.sources;
        if(!checked.spatialBypassed&&!bindDirectBedPorts(expected,graph.outputBindings,checked.rendererMode==RendererMode::direct&&!checked.stereoListening,error))return false;
        if(onlyFronts)expected=stereoFrontSources(expected);
        if(!checked.spatialBypassed&&!checked.stereoListening&&(checked.destination==RenderDestination::headphones||rendererUsesXtc(checked)))
            bindMeasuredBedPorts(expected,graph.sceneBasis,checked.virtualBrirs);
        if(graph.matrixInputs!=checked.inputCount||graph.virtualChannels!=(int)graph.sceneBasis.channels.size()
            ||!validateLayout(graph.sceneBasis).empty()||!validateScene(scene,graph.matrixInputs,error)
            ||(scene.sources.empty()&&!absentFrontPair)||scene.sources!=expected||!graph.binaural.empty())return fail(error,"Invalid unified Scene archive.");
        if(onlyFronts)
        {
            const auto standard=makeLayout(LayoutKind::stereo);const auto& basis=graph.sceneBasis.channels;
            if(basis.size()!=3||basis[2].id!="LFE"||!basis[2].isLfe)return fail(error,"FL/FR archive requires the fixed stereo basis.");
            for(size_t ear=0;ear<2;++ear)if(basis[ear].id!=standard.channels[ear].id||basis[ear].isLfe
                ||basis[ear].azimuthDegrees!=standard.channels[ear].azimuthDegrees
                ||basis[ear].elevationDegrees!=standard.channels[ear].elevationDegrees
                ||basis[ear].distanceMetres!=standard.channels[ear].distanceMetres)
                return fail(error,"FL/FR archive changed its named stereo basis.");
            if(!frontPairIngressMatches(graph))return fail(error,"FL/FR archive contains a non-front or inconsistent ingress path.");
        }
        if(checked.spatialBypassed)
        {
            if(graph.trackedField||graph.physicalXtc||graph.physicalXtcHash.isNotEmpty()||graph.referenceDelaySamples!=0
                ||(frontalEq.headphone.frontalReferenceEnabled&&frontalEq.headphone.enabled&&graph.trackedStereo)
                ||graph.upmix.size()!=expected.size()||graph.sceneBasis.channels.size()!=expected.size())
                return fail(error,"PCM bypass must contain identity ingress and no Renderer processing.");
            const bool headphoneEq=checked.rawHeadphoneEqEnabled&&checked.destination==RenderDestination::headphones
                &&std::any_of(graph.outputBindings.begin(),graph.outputBindings.end(),[](const auto& o){return o.role==OutputRole::headphone;});
            if(!headphoneEq&&std::any_of(graph.postEqFilters.begin(),graph.postEqFilters.end(),[](const auto& q){return !q.empty();}))
                return fail(error,"PCM bypass contains disabled headphone correction.");
            for(size_t i=0;i<expected.size();++i)
            {
                const auto& p=graph.upmix[i];const auto& b=graph.sceneBasis.channels[i];
                if(p.input!=(int)i||p.output!=(int)i||p.taps!=std::vector<float>{1}||b.id!=expected[i].id.toStdString())
                    return fail(error,"PCM bypass channel identity differs from its source.");
            }
            size_t routes=0;
            for(int out=0;out<graph.physicalOutputs;++out)
            {
                const auto id=spatialBypassOutputIdentity(graph.outputBindings[(size_t)out]);
                const int in=id.isEmpty()?-1:findChannel(graph.sceneBasis,id.toStdString());
                if(in<0)continue;++routes;
                const auto p=std::find_if(graph.outputs.begin(),graph.outputs.end(),[&](const auto& x){return x.input==in&&x.output==out&&x.taps==std::vector<float>{1};});
                if(p==graph.outputs.end())return fail(error,"PCM bypass output is not a direct named channel.");
            }
            if(routes!=graph.outputs.size())return fail(error,"PCM bypass contains additional output processing.");
        }
    }
    juce::int64 bytes = monoPayloadBytes(graph);
    return validatePaths (graph.upmix, graph.matrixInputs, graph.virtualChannels, bytes, error)
        && validatePaths (graph.binaural, graph.virtualChannels, 4, bytes, error)
        && validatePaths (graph.outputs, graph.sceneGraph||(!graph.configuration.rawBrirPlayback&&graph.configuration.destination==RenderDestination::speakers&&!graph.configuration.speakerXtcEnabled)?graph.virtualChannels:4, graph.physicalOutputs, bytes, error)
        && (!outputFilters || (PreparedOutputMatrices::validateFilters(checked, graph.physicalOutputs, *outputFilters, error)
            && validatePaths(outputFilters->c, outputRoutingWidth, outputRoutingWidth, bytes, error)
            && validatePaths(outputFilters->d, outputRoutingWidth, graph.physicalOutputs, bytes, error)))
        && validatePostEqFilters (graph.postEqFilters, error);
}
void writePaths (juce::OutputStream& out, const std::vector<MimoConvolver::Path>& paths)
{
    out.writeInt ((int) paths.size());
    for (const auto& path : paths)
    {
        out.writeInt (path.input); out.writeInt (path.output); out.writeInt ((int) path.taps.size());
        for (const auto value : path.taps) out.writeFloat (value);
    }
}
bool readPaths (juce::MemoryInputStream& input, int inputs, int outputs,
                std::vector<MimoConvolver::Path>& result, juce::String& error)
{
    const auto remaining = [&] { return input.getTotalLength() - input.getPosition(); };
    if (remaining() < 4) return fail (error, "Truncated spatial matrix header.");
    const auto count = input.readInt();
    if (count < 0 || count > (int) maximumPaths || remaining() < (juce::int64) count * 16)
        return fail (error, "Invalid spatial matrix path count.");
    std::set<std::pair<int, int>> occupied;
    result.reserve ((size_t) count);
    for (int i = 0; i < count; ++i)
    {
        if (remaining() < 12) return fail (error, "Truncated spatial matrix path.");
        MimoConvolver::Path path; path.input = input.readInt(); path.output = input.readInt();
        const auto taps = input.readInt();
        if (path.input < 0 || path.input >= inputs || path.output < 0 || path.output >= outputs
            || taps < 1 || taps > MimoConvolver::maxTapsPerPath || remaining() < (juce::int64) taps * 4
            || ! occupied.emplace (path.output, path.input).second)
            return fail (error, "Invalid spatial matrix path dimensions or length.");
        path.taps.resize ((size_t) taps);
        for (auto& value : path.taps)
        {
            value = input.readFloat();
            if (! std::isfinite (value)) return fail (error, "Spatial archive contains non-finite coefficients.");
        }
        result.push_back (std::move (path));
    }
    return true;
}
}

bool saveSpatialGraph (const juce::File& file, const SpatialGraphDesign& graph, juce::String& error)
{
    try
    {
        if (! validateGraph (graph, error)) return false;
        auto outputFilters = graph.outputFilters;
        if (graph.configuration.explicitOutputRouting && !outputFilters)
        {
            // Offline callers may supply an unprepared design. Installed graph
            // saves always carry the immutable coefficients captured at prepare.
            PreparedOutputMatrices prepared;
            if (!prepared.prepare(graph.configuration, graph.physicalOutputs, 64, error)) return false;
            outputFilters = prepared.filters();
        }
        if (!validateGraph(graph, error, outputFilters.get())) return false;
        RoutingState bindings; bindings.outputChannels = graph.outputBindings;
        auto* metadataObject = new juce::DynamicObject;
        juce::var metadata (metadataObject);
        metadataObject->setProperty ("sampleRate", 48000);
        metadataObject->setProperty ("configuration", serialise (graph.configuration));
        const int encodedPayloadVersion=payloadVersion(graph,bool(outputFilters));
        if(graph.measuredYaw)metadataObject->setProperty("measuredYawPayloadVersion",encodedPayloadVersion);
        const bool sparseDirect=graph.trackedField&&graph.trackedField->measuredDirect;
        const bool sparseWithoutGrid=sparseDirect&&graph.trackedField->measuredDirect->formatVersion()==2;
        if(sparseDirect)metadataObject->setProperty("measuredDirect",sparseWithoutGrid?"sparse-direct-v2":"sparse-direct-v1");
        if(frontPairOnly(graph))
        {
            metadataObject->setProperty("frontPairIngress",frontPairCapability);
            metadataObject->setProperty("frontPairPayloadVersion",encodedPayloadVersion);
        }
        if(physicalTrackedRoute(graph))
        {
            metadataObject->setProperty("physicalTrackedXtc",physicalTrackedCapability);
            metadataObject->setProperty("physicalTrackedPayloadVersion",encodedPayloadVersion);
        }
        if(graph.monoProfile)metadataObject->setProperty("monoCorrection",monoArchiveMetadata(*graph.monoProfile));
        if(graph.decoderReferenceFingerprint.isNotEmpty())
        {
            metadataObject->setProperty("measuredDecoderReferenceRecipe",graph.decoderReferenceFingerprint);
            metadataObject->setProperty("measuredDecoderReferenceWindowExact",exactDecoderWindow(graph.configuration.field.directWindowMs));
        }
        const auto lateFingerprint=perceptualLateRecipeFingerprint(archiveFieldRecipe(graph.configuration));
        if(lateFingerprint.isNotEmpty())metadataObject->setProperty("directionalLateRecipe",lateFingerprint);
        if(graph.sceneGraph)
        {
            SceneSettings basis,sources;sources.sources=graph.sceneSources;
            for(const auto& d:graph.sceneBasis.channels)basis.sources.push_back({d.id,0,d.isLfe?SceneSourceKind::lfe:SceneSourceKind::bed,{d.azimuthDegrees,d.elevationDegrees,d.distanceMetres},1,0});
            metadataObject->setProperty("sceneBasis",serialiseScene(basis));
            metadataObject->setProperty("sceneSources",serialiseScene(sources));
            metadataObject->setProperty("physicalXtcHash",graph.physicalXtcHash);
            if(graph.trackedField){metadataObject->setProperty("trackedLeft",graph.trackedEars[0]);metadataObject->setProperty("trackedRight",graph.trackedEars[1]);
                if(graph.trackedField->hrtf)metadataObject->setProperty("trackedHrtfInterpolation",(int)graph.trackedField->hrtf->interpolation());
                if(!graph.trackedField->lateColour.empty())
                {juce::MemoryOutputStream colours;for(const auto& g:graph.trackedField->lateColour)for(double x:g)colours.writeDouble(x);
                    metadataObject->setProperty("trackedLateColour",colours.getMemoryBlock().toBase64Encoding());}}
            if(graph.trackedStereo)
            {
                const auto& s=*graph.trackedStereo;SceneSettings speakers;
                for(const auto& d:s.speakers)speakers.sources.push_back({d.id,0,SceneSourceKind::bed,{d.azimuthDegrees,d.elevationDegrees,s.distanceMetres},1,0});
                metadataObject->setProperty("stereoSpeakers",serialiseScene(speakers));metadataObject->setProperty("stereoField",serialisePerceptualField(s.field));
                auto recipe=graph.configuration;recipe.headphoneRoom=s.xtcSettings;recipe.headphoneEtc=s.envelope;
                metadataObject->setProperty("stereoRecipe",serialise(recipe));
                metadataObject->setProperty("stereoEtcLow",s.envelope.targetMinimumHz);metadataObject->setProperty("stereoEtcHigh",s.envelope.targetMaximumHz);
                metadataObject->setProperty("stereoEffectiveWidth",s.effectiveEarSpacingCm);metadataObject->setProperty("stereoWidthEstimated",s.geometryEstimate.reliable);
                metadataObject->setProperty("trackedLeft",graph.trackedEars[0]);metadataObject->setProperty("trackedRight",graph.trackedEars[1]);
            }
        }
        metadataObject->setProperty ("outputBindings", juce::JSON::parse (persistence::serialiseRoutingState (bindings)));
        metadataObject->setProperty ("matrixInputs", graph.matrixInputs);
        metadataObject->setProperty ("virtualChannels", graph.virtualChannels);
        metadataObject->setProperty ("physicalOutputs", graph.physicalOutputs);
        metadataObject->setProperty ("referenceDelaySamples", graph.referenceDelaySamples);
        auto* timing=new juce::DynamicObject;
        timing->setProperty("brirTrim",graph.appliedBrirTrimSamples);timing->setProperty("targetTrim",graph.appliedTargetTrimSamples);
        timing->setProperty("suggestedBrirTrim",graph.suggestedBrirTrimSamples);timing->setProperty("suggestedTargetTrim",graph.suggestedTargetTrimSamples);
        timing->setProperty("targetReference",graph.targetReferenceSamples.processing);timing->setProperty("roomReference",graph.roomReferenceSamples);
        if(graph.targetReferenceSamples.brirLead>0)timing->setProperty("brirLead",graph.targetReferenceSamples.brirLead);
        metadataObject->setProperty("filterTiming",timing);
        auto* gain=new juce::DynamicObject;
        gain->setProperty("hasEstimate",graph.hasGainEstimate);
        gain->setProperty("recommendedDb",graph.recommendedGainDb);
        gain->setProperty("appliedDb",graph.appliedGainDb);
        gain->setProperty("estimatedPeakDb",graph.estimatedPeakGainDb);
        metadataObject->setProperty("spatialGain",gain);
        metadataObject->setProperty ("routingRevisionHex", juce::String::toHexString ((juce::int64) graph.routingRevision));
        metadataObject->setProperty ("report", graph.report);
        metadataObject->setProperty ("postEqFilters", postEqBanksJson(graph.postEqFilters,false));
        if(std::any_of(graph.postEqFilters.begin(),graph.postEqFilters.end(),[](const auto& bank){return !bank.empty();}))
        {
            auto* exactPostEq=new juce::DynamicObject;
            exactPostEq->setProperty("encoding",postEqExactEncoding);
            exactPostEq->setProperty("banks",postEqBanksJson(graph.postEqFilters,true));
            metadataObject->setProperty("postEqFiltersExact",exactPostEq);
        }
        juce::var roomPreview;
        if(!roomPreviewJson(graph,roomPreview,error))return false;
        if(!roomPreview.isVoid())metadataObject->setProperty("roomImpulsePreview",roomPreview);
        if (! finiteJson (metadata)) return fail (error, "Non-finite spatial archive metadata.");
        const auto json = juce::JSON::toString (metadata, true);
        if (json.getNumBytesAsUTF8() > maximumMetadataBytes) return fail (error, "Spatial archive metadata exceeds 16 MiB.");
        juce::int64 coefficientBytes = monoPayloadBytes(graph);
        for (const auto* paths : { &graph.upmix, &graph.binaural, &graph.outputs })
        {
            coefficientBytes += 4;
            for (const auto& path : *paths) coefficientBytes += 12 + (juce::int64) path.taps.size() * 4;
        }
        if (outputFilters)
            for (const auto* paths : { &outputFilters->c, &outputFilters->d })
            {
                coefficientBytes += 4;
                for (const auto& path : *paths) coefficientBytes += 12 + (juce::int64) path.taps.size() * 4;
            }
        if(graph.trackedField)
        {
            coefficientBytes+=4*4+12+(juce::int64)graph.trackedField->lfeFilter.size()*4+(graph.trackedField->hrtf?graph.trackedField->hrtf->serializedSize():0);
            if(sparseDirect)coefficientBytes+=graph.trackedField->measuredDirect->serializedSize();
            for(const auto* paths:{&graph.trackedField->room,&graph.trackedField->late,&graph.trackedField->lateInjection})for(const auto& path:*paths)coefficientBytes+=12+(juce::int64)path.taps.size()*4;
            if(physicalTrackedRoute(graph))
            {coefficientBytes+=12;for(const auto& path:physicalBankPaths(*graph.physicalXtc))coefficientBytes+=12+(juce::int64)path.taps.size()*4;}
        }
        std::vector<MimoConvolver::Path> stereoLate;
        if(graph.trackedStereo)
        {
            for(int in=0;in<2;++in)for(int out=0;out<(int)graph.trackedStereo->late[(size_t)in].size();++out)
                if(!graph.trackedStereo->late[(size_t)in][(size_t)out].empty())stereoLate.push_back({in,out,graph.trackedStereo->late[(size_t)in][(size_t)out]});
            coefficientBytes+=4+graph.trackedStereo->hrtf->serializedSize();for(const auto& p:stereoLate)coefficientBytes+=12+(juce::int64)p.taps.size()*4;
        }
        if(graph.measuredYaw)
            for(const auto& response:graph.measuredYaw->bank.responses)for(const auto& ir:response.ears)
            {
                if(ir.empty()||ir.size()>RetargetableBrirConvolver::maximumTaps
                   ||!std::all_of(ir.begin(),ir.end(),[](float v){return std::isfinite(v);}))
                    return fail(error,"Invalid measured yaw response.");
                coefficientBytes+=4+4*(juce::int64)ir.size();
            }
        if(coefficientBytes>maximumCoefficientBytes)return fail(error,"Spatial archive exceeds 128 MiB coefficient budget.");
        juce::MemoryOutputStream body;
        // Old readers must reject phase-aligned archives, rather than silently
        // applying their linear-delay interpolation to the new grid.
        body.write (magic, sizeof (magic)); body.writeInt (graph.measuredYaw?17:sparseWithoutGrid?16:sparseDirect?15:physicalTrackedRoute(graph)?14:frontPairOnly(graph)?13:encodedPayloadVersion);
        body.writeInt ((int) json.getNumBytesAsUTF8()); body.writeInt64 (coefficientBytes);
        body.write (json.toRawUTF8(), json.getNumBytesAsUTF8());
        writePaths (body, graph.upmix); writePaths (body, graph.binaural); writePaths (body, graph.outputs);
        if (outputFilters) { writePaths(body, outputFilters->c); writePaths(body, outputFilters->d); }
        if(graph.trackedField)
        {
            writePaths(body,graph.trackedField->room);writePaths(body,graph.trackedField->late);writePaths(body,graph.trackedField->lateInjection);
            writePaths(body,{{0,0,graph.trackedField->lfeFilter}});
            if(graph.trackedField->hrtf&&!graph.trackedField->hrtf->write(body))return fail(error,"Could not write exact HRTF bank.");
            if(sparseDirect&&!graph.trackedField->measuredDirect->write(body))return fail(error,"Could not write measured tracked Direct.");
            if(physicalTrackedRoute(graph))
            {body.writeInt(physicalTrackedMagic);body.writeFloat(graph.physicalXtc->trim);writePaths(body,physicalBankPaths(*graph.physicalXtc));}
        }
        if(graph.trackedStereo){writePaths(body,stereoLate);if(!graph.trackedStereo->hrtf->write(body))return fail(error,"Cannot write tracked Stereo XTC HRTF bank.");}
        if(graph.monoProfile)writeMonoPayload(body,graph);
        if(graph.measuredYaw)
            for(const auto& response:graph.measuredYaw->bank.responses)for(const auto& ir:response.ears)
            {
                body.writeInt((int)ir.size());
                for(float v:ir)body.writeFloat(v);
            }
        const auto checksum = juce::SHA256 (body.getData(), body.getDataSize()).getRawData();
        juce::TemporaryFile temporary (file);
        {
            juce::FileOutputStream stream (temporary.getFile());
            if (! stream.openedOk() || ! stream.write (body.getData(), body.getDataSize())
                || ! stream.write (checksum.getData(), checksum.getSize()))
                return fail (error, "Could not write the spatial archive temporary file.");
            stream.flush();
            if (stream.getStatus().failed()) return fail (error, stream.getStatus().getErrorMessage());
        }
        if (! temporary.overwriteTargetFileWithTemporary()) return fail (error, "Could not replace the spatial archive file.");
        error.clear(); return true;
    }
    catch (const std::exception& exception) { return fail (error, "Spatial archive save failed: " + juce::String::fromUTF8 (exception.what())); }
    catch (...) { return fail (error, "Spatial archive save failed."); }
}

bool loadSpatialGraph (const juce::File& file, SpatialGraphDesign& result, juce::String& error)
{
    try
    {
        const auto size = file.getSize();
        if (size < 68 || size > maximumFileBytes) return fail (error, "Spatial archive file size is invalid.");
        juce::FileInputStream fileInput (file);
        if (! fileInput.openedOk() || fileInput.getTotalLength() != size)
            return fail (error, "Could not open the spatial archive at its validated size.");
        juce::MemoryBlock bytes ((size_t) size);
        if (fileInput.read (bytes.getData(), (int) size) != size || fileInput.getTotalLength() != size)
            return fail (error, "Could not read the complete spatial archive.");
        const auto bodySize = bytes.getSize() - 32;
        const auto checksum = juce::SHA256 (bytes.getData(), bodySize).getRawData();
        if (std::memcmp (checksum.getData(), (const char*) bytes.getData() + bodySize, 32) != 0)
            return fail (error, "Spatial archive checksum failed.");
        juce::MemoryInputStream stream (bytes.getData(), bodySize, false);
        char header[8];
        if (stream.read (header, 8) != 8 || std::memcmp (header, magic, 8) != 0)
            return fail (error, "Unsupported spatial archive format.");
        const auto wireVersion=stream.readInt();
        if(wireVersion<1||wireVersion>17)return fail(error,"Unsupported spatial archive version.");
        int version=wireVersion;
        const auto metadataBytes = stream.readInt(); const auto coefficientBytes = stream.readInt64();
        if (metadataBytes < 2 || metadataBytes > maximumMetadataBytes || coefficientBytes < 12
            || coefficientBytes > maximumCoefficientBytes || 24 + (juce::int64) metadataBytes + coefficientBytes != (juce::int64) bodySize)
            return fail (error, "Spatial archive section sizes are inconsistent.");
        const auto* metadataData = (const char*) bytes.getData() + 24;
        if (! boundedJsonNesting (metadataData, (size_t) metadataBytes))
            return fail (error, "Spatial archive metadata nesting exceeds 32 levels or is malformed.");
        const auto json = juce::String::fromUTF8 (metadataData, metadataBytes);
        const auto metadata = juce::JSON::parse (json);
        SpatialGraphDesign candidate;
        candidate.archiveVersion = wireVersion;
        int sampleRate = 0;
        if (! metadata.isObject() || ! finiteJson (metadata)
            || ! integer (metadata["sampleRate"], 48000, 48000, sampleRate)
            || ! integer (metadata["matrixInputs"], 1, 32, candidate.matrixInputs)
            || ! integer (metadata["virtualChannels"], 1, 32, candidate.virtualChannels)
            || ! integer (metadata["physicalOutputs"], 1, 32, candidate.physicalOutputs)
            || ! integer (metadata["referenceDelaySamples"], 0, 130304, candidate.referenceDelaySamples)
            || ! deserialise (metadata["configuration"], candidate.configuration, error))
            return fail (error, "Invalid spatial archive metadata: " + error);
        if(wireVersion==17)
        {
            if(!usesMeasuredYaw(candidate.configuration)||usesModelledBrir(candidate.configuration)
                ||candidate.configuration.stereoXtcTracking||!candidate.configuration.fixedRmsGain
                ||!integer(metadata["measuredYawPayloadVersion"],4,11,version)
                ||(version!=4&&version!=7&&version!=11))
                return fail(error,"Invalid measured yaw capability.");
        }
        else if(metadata.hasProperty("measuredYawPayloadVersion")||usesMeasuredYaw(candidate.configuration))
            return fail(error,"Measured yaw playback requires archive version 17.");
        if(wireVersion==15||wireVersion==16)
        {
            if(metadata["measuredDirect"].toString()!=(wireVersion==16?"sparse-direct-v2":"sparse-direct-v1")||!candidate.configuration.continuousBrir
                ||candidate.configuration.learnedHrtfEnabled||candidate.configuration.destination!=RenderDestination::headphones)
                return fail(error,"Invalid measured tracked Direct capability.");
            version=6;
        }
        else if(metadata.hasProperty("measuredDirect"))return fail(error,"Measured tracked Direct requires version 15/16.");
        if(wireVersion==14)
        {
            if(candidate.configuration.destination!=RenderDestination::speakers||!rendererUsesXtc(candidate.configuration)
                ||candidate.configuration.stereoListening||candidate.configuration.spatialBypassed
                ||!metadata["physicalTrackedXtc"].isString()||metadata["physicalTrackedXtc"].toString()!=physicalTrackedCapability
                ||!integer(metadata["physicalTrackedPayloadVersion"],5,9,version)||(version!=5&&version!=6&&version!=9))
                return fail(error,"Version 14 requires a complete physical tracked FL/FR XTC capability.");
        }
        else if(metadata.hasProperty("physicalTrackedXtc")||metadata.hasProperty("physicalTrackedPayloadVersion"))
            return fail(error,"Physical tracked XTC capability requires version 14.");
        if(wireVersion==13||(wireVersion==17&&candidate.configuration.stereoListening))
        {
            const int underlying=version;
            if(!candidate.configuration.stereoListening||candidate.configuration.spatialBypassed
                ||!metadata["frontPairIngress"].isString()||metadata["frontPairIngress"].toString()!=frontPairCapability
                ||!integer(metadata["frontPairPayloadVersion"],4,12,version)
                ||(wireVersion==17&&underlying!=version)
                ||(version!=4&&version!=7&&version!=8&&version!=10&&version!=12))
                return fail(error,"Version 13 requires a complete named FL/FR ingress capability.");
        }
        else if(metadata.hasProperty("frontPairIngress")||metadata.hasProperty("frontPairPayloadVersion"))
            return fail(error,"FL/FR ingress capability requires version 13.");
        if(version==12)
        {
            if(!monoRequested(candidate.configuration)||!isVirtualStereoXtc(candidate.configuration)
                ||!candidate.configuration.stereoXtc||candidate.configuration.stereoXtcTracking
                ||usesModelledBrir(candidate.configuration)||!validateMonoArchiveMetadata(metadata["monoCorrection"],error))
                return fail(error,"Version 12 requires the fixed Stereo mono capability: "+error);
            for(const auto* key:{"stereoRecipe","stereoSpeakers","stereoField","trackedLeft","trackedRight","trackedHrtfInterpolation","trackedLateColour"})
                if(metadata.hasProperty(key))return fail(error,"Mono capability cannot also contain a tracked-bank policy.");
        }
        else if(monoRequested(candidate.configuration)||metadata.hasProperty("monoCorrection"))
            return fail(error,"Active mono correction requires a complete version 12 archive.");
        const bool independent=perceptualFieldPreparationPolicy(candidate.configuration).decoderContext==DecoderReferenceContext::measuredNonModelledScene;
        if((version==11)!=independent)return fail(error,"Active separate decoder reference requires its version 11 Scene archive.");
        if(independent)
        {
            if(!readExactDecoderWindow(metadata["measuredDecoderReferenceWindowExact"],candidate.configuration.field.directWindowMs,error))return false;
            if(!metadata["measuredDecoderReferenceRecipe"].isString())return fail(error,"Missing separate decoder reference identity.");
            candidate.decoderReferenceFingerprint=metadata["measuredDecoderReferenceRecipe"].toString();
        }
        else if(metadata.hasProperty("measuredDecoderReferenceRecipe")||metadata.hasProperty("measuredDecoderReferenceWindowExact"))
            return fail(error,"Unexpected inactive decoder reference metadata.");
        if(!validatePreparedDecoderReference(candidate.configuration,candidate.decoderReferenceFingerprint,error))return false;
        const auto lateFingerprint=perceptualLateRecipeFingerprint(archiveFieldRecipe(candidate.configuration));
        if(lateFingerprint.isNotEmpty())
        {
            if(!metadata["directionalLateRecipe"].isString()||metadata["directionalLateRecipe"].toString()!=lateFingerprint)
                return fail(error,"Directional Late archive recipe fingerprint is missing or mismatched.");
        }
        else if(metadata.hasProperty("directionalLateRecipe"))return fail(error,"Unexpected directional Late archive identity.");
        if((version==8||version==10)!=candidate.configuration.stereoXtcTracking)
            return fail(error,"Tracked Stereo XTC requires version 8.");
        if(version!=8&&version!=10&&version!=12&&(version==7)!=(candidate.configuration.spatialBypassed||candidate.configuration.stereoXtc))
            return fail(error,"PCM bypass / Stereo XTC requires its explicit version 7 archive policy.");
        if((version==9||version==10)&&!candidate.configuration.learnedHrtfEnabled)return fail(error,"Learned HRTF archive requires its explicit selected-model policy.");
        if(version>=4)
        {
            candidate.sceneGraph=true;SceneSettings basis,sources;
            if(!deserialiseScene(metadata["sceneBasis"],basis,error)||!deserialiseScene(metadata["sceneSources"],sources,error))return false;
            candidate.sceneBasis={"archived-scene","Archived Scene geometry",{}};
            for(const auto& source:basis.sources)candidate.sceneBasis.channels.push_back(sceneDirection(source));
            candidate.sceneSources=std::move(sources.sources);
            candidate.physicalXtcHash=metadata["physicalXtcHash"].toString();
            if(candidate.physicalXtcHash.isNotEmpty()&&(candidate.physicalXtcHash.length()!=64||!candidate.physicalXtcHash.containsOnly("0123456789abcdef")))return fail(error,"Invalid XTC fingerprint.");
        }
        if(metadata.hasProperty("roomImpulsePreview")&&!readRoomPreview(metadata["roomImpulsePreview"],candidate,error))return false;
        if(metadata.hasProperty("filterTiming"))
        {
            const auto t=metadata["filterTiming"];
            if(!t.isObject()||!integer(t["brirTrim"],0,262144,candidate.appliedBrirTrimSamples)
                ||!integer(t["targetTrim"],0,262144,candidate.appliedTargetTrimSamples)
                ||!integer(t["suggestedBrirTrim"],0,262144,candidate.suggestedBrirTrimSamples)
                ||!integer(t["suggestedTargetTrim"],0,262144,candidate.suggestedTargetTrimSamples)
                ||!integer(t["targetReference"],0,130304,candidate.targetReferenceSamples.processing)
                ||(t.hasProperty("brirLead")&&!integer(t["brirLead"],0,262143,candidate.targetReferenceSamples.brirLead))
                ||!integer(t["roomReference"],0,130304,candidate.roomReferenceSamples)
                ||candidate.targetReferenceSamples.processing+candidate.roomReferenceSamples>candidate.referenceDelaySamples)
                return fail(error,"Invalid filter timing metadata.");
        }
        if(metadata.hasProperty("spatialGain"))
        {
            const auto gain=metadata["spatialGain"];
            if(!gain.isObject()||!gain["hasEstimate"].isBool())return fail(error,"Invalid Spatializer gain metadata.");
            for(const auto* key:{"recommendedDb","appliedDb"})
                if(!gain[key].isDouble()&&!gain[key].isInt()&&!gain[key].isInt64())
                    return fail(error,"Non-numeric Spatializer gain metadata.");
            candidate.hasGainEstimate=(bool)gain["hasEstimate"];
            candidate.recommendedGainDb=(double)gain["recommendedDb"];
            candidate.appliedGainDb=(double)gain["appliedDb"];
            if(gain.hasProperty("estimatedPeakDb")&&!gain["estimatedPeakDb"].isDouble()
                &&!gain["estimatedPeakDb"].isInt()&&!gain["estimatedPeakDb"].isInt64())
                return fail(error,"Non-numeric spatial peak estimate.");
            candidate.estimatedPeakGainDb=gain.hasProperty("estimatedPeakDb")
                ?(double)gain["estimatedPeakDb"]:-3.0-candidate.recommendedGainDb;
            if(!std::isfinite(candidate.estimatedPeakGainDb)||std::abs(candidate.estimatedPeakGainDb)>2000)
                return fail(error,"Invalid spatial peak estimate.");
        }
        if(version==1)
        {
            if(candidate.configuration.postEq.enabled||!candidate.configuration.speakerXtcEnabled||metadata.hasProperty("postEqFilters")||metadata.hasProperty("postEqFiltersExact"))
                return fail(error,"Legacy spatial archive contains unsupported processing metadata.");
            candidate.configuration.postEq={};candidate.configuration.speakerXtcEnabled=true;
        }
        else
        {
            const auto* banks=metadata["postEqFilters"].getArray();
            if(!banks||banks->size()!=3)return fail(error,"Spatial archive requires three post EQ banks.");
            for(int b=0;b<3;++b){const auto* bank=(*banks)[b].getArray();
                if(!bank||bank->size()>64)return fail(error,"Invalid spatial post EQ bank.");
                for(const auto& stage:*bank){const auto* values=stage.getArray();
                    if(!values||values->size()!=5)return fail(error,"Invalid post EQ stage.");
                    for(const auto& v:*values)if((!v.isDouble()&&!v.isInt()&&!v.isInt64())||!std::isfinite((double)v))
                        return fail(error,"Non-numeric or non-finite post EQ coefficient.");
                    candidate.postEqFilters[(size_t)b].push_back({(double)(*values)[0],(double)(*values)[1],(double)(*values)[2],(double)(*values)[3],(double)(*values)[4]});}}
            // The historic numeric projection can round a valid exact pole to
            // the stability boundary. Validate the bank that will be installed.
            if(metadata.hasProperty("postEqFiltersExact"))
            {
                if(!readExactPostEq(metadata["postEqFiltersExact"],candidate.postEqFilters,error))return false;
            }
            else if(!validatePostEqFilters(candidate.postEqFilters,error))return false;
        }
        const auto revision = metadata["routingRevisionHex"].toString();
        if (revision.isEmpty() || revision.length() > 16 || ! revision.containsOnly ("0123456789abcdefABCDEF"))
            return fail (error, "Invalid spatial archive routing revision.");
        candidate.routingRevision = (std::uint64_t) revision.getHexValue64(); candidate.report = metadata["report"].toString();
        const auto bindings = metadata["outputBindings"];
        const auto* outputs = bindings["outputs"].getArray();
        if (! bindings.isObject() || outputs == nullptr || outputs->size() != candidate.physicalOutputs)
            return fail (error, "Invalid spatial archive output binding count.");
        for (const auto& output : *outputs)
        {
            int source = 0;
            if (! output.isObject() || ! integer (output["source"], 0, 0x1ffff, source)
                || ! isValidOutputSource ((OutputSourceSelect) source)
                || ! outputRoleFromPersistentString (output["outputRole"].toString()).has_value()
                || output["speakerPosition"].toString().length() > 128)
                return fail (error, "Invalid spatial archive output role/source.");
        }
        // Only output bindings belong to this archive. Never pass unrelated
        // input/link arrays from untrusted metadata to the general importer.
        auto* outputOnlyObject = new juce::DynamicObject;
        juce::var outputOnly (outputOnlyObject);
        outputOnlyObject->setProperty ("outputs", bindings["outputs"]);
        candidate.outputBindings = persistence::deserialiseRoutingState (juce::JSON::toString (outputOnly, true)).outputChannels;
        juce::MemoryInputStream coefficients ((const char*) bytes.getData() + 24 + metadataBytes, (size_t) coefficientBytes, false);
        if (! readPaths (coefficients, candidate.matrixInputs, candidate.virtualChannels, candidate.upmix, error)
            || ! readPaths (coefficients, candidate.virtualChannels, 4, candidate.binaural, error)
            || ! readPaths (coefficients, candidate.sceneGraph||(!candidate.configuration.rawBrirPlayback&&candidate.configuration.destination==RenderDestination::speakers&&!candidate.configuration.speakerXtcEnabled)?candidate.virtualChannels:4, candidate.physicalOutputs, candidate.outputs, error)) return false;
        if (version >= 3)
        {
            if (!candidate.configuration.explicitOutputRouting) return fail(error, "Exact output matrix archive requires explicit routing.");
            auto filters = std::make_shared<OutputMatrixFilters>();
            if (!readPaths(coefficients, outputRoutingWidth, outputRoutingWidth, filters->c, error)
                || !readPaths(coefficients, outputRoutingWidth, candidate.physicalOutputs, filters->d, error)) return false;
            candidate.outputFilters = std::move(filters);
        }
        if((version==8||version==10)&&!candidate.configuration.spatialBypassed)
        {
            auto s=std::make_shared<TrackedStereoXtcDesign>();SpatialConfiguration recipe;SceneSettings speakers;
            if(!deserialise(metadata["stereoRecipe"],recipe,error)||!deserialiseScene(metadata["stereoSpeakers"],speakers,error)
                ||speakers.sources.size()!=2||!deserialisePerceptualField(metadata["stereoField"],s->field,error)
                ||!integer(metadata["trackedLeft"],0,candidate.physicalOutputs-1,candidate.trackedEars[0])
                ||!integer(metadata["trackedRight"],0,candidate.physicalOutputs-1,candidate.trackedEars[1]))return fail(error,"Invalid tracked Stereo XTC recipe.");
            s->xtcSettings=recipe.headphoneRoom;s->envelope=recipe.headphoneEtc;s->distanceMetres=recipe.trackingDistanceMetres;
            if(!metadata.hasProperty("stereoEffectiveWidth")||!metadata["stereoWidthEstimated"].isBool())return fail(error,"Missing tracked acoustic geometry provenance.");
            s->effectiveEarSpacingCm=(double)metadata["stereoEffectiveWidth"];s->geometryEstimate.reliable=(bool)metadata["stereoWidthEstimated"];
            for(const auto* key:{"stereoEtcLow","stereoEtcHigh"})if(!metadata.hasProperty(key)||!std::isfinite((double)metadata[key])||(double)metadata[key]<0||(double)metadata[key]>24000)return fail(error,"Invalid tracked ETC band.");
            s->envelope.targetMinimumHz=(double)metadata["stereoEtcLow"];s->envelope.targetMaximumHz=(double)metadata["stereoEtcHigh"];
            for(int i=0;i<2;++i){const auto& p=speakers.sources[(size_t)i];if(p.id!=(i==0?"FL":"FR"))return fail(error,"Invalid tracked stereo speaker identity.");s->speakers[(size_t)i]={p.id,p.pose.azimuth,p.pose.elevation,s->distanceMetres,false};}
            std::vector<MimoConvolver::Path> late;if(!readPaths(coefficients,2,8,late,error))return false;
            if(fieldHasLate(s->field.mode)){for(auto& speaker:s->late)speaker.resize(8);}else if(!late.empty())return fail(error,"Unexpected tracked late field.");
            const size_t colourSupport=s->field.room.profile&&s->field.room.algorithm>=2?1023u:1u;
            for(auto& path:late){if(path.taps.size()>(size_t)s->field.taps+colourSupport)return fail(error,"Tracked late response exceeds complete colour support.");s->late[(size_t)path.input][(size_t)path.output]=std::move(path.taps);}
            const auto bank=SphericalHrtfBank::read(coefficients,version==10?SphericalHrtfBank::Interpolation::learnedNative:SphericalHrtfBank::Interpolation::phaseAligned);if(!bank)return fail(error,bank.error);s->hrtf=bank.bank;
            s->neutralTransfer.resize(2);for(int input=0;input<2;++input)for(int ear=0;ear<2;++ear)
            {const auto p=std::find_if(candidate.outputs.begin(),candidate.outputs.end(),[&](const auto& path){return path.input==input&&path.output==candidate.trackedEars[(size_t)ear];});if(p==candidate.outputs.end())return fail(error,"Missing exact tracked neutral filter.");s->neutralTransfer[(size_t)input].ears[(size_t)ear]=p->taps;}
            s->report=candidate.report;candidate.trackedStereo=std::move(s);
        }
        if(version==5||version==6||version==9)
        {
            auto tracked=std::make_shared<TrackedBrirFieldDesign>();tracked->sources=candidate.sceneBasis;
            if(tracked->sources.channels.size()!=25||!tracked->sources.channels.back().isLfe)return fail(error,"Invalid tracked source geometry size/order.");
            TrackedBrirFieldDesign::arrivalGeometry(tracked->sources,tracked->arrivals);
            if(!integer(metadata["trackedLeft"],0,candidate.physicalOutputs-1,candidate.trackedEars[0])
                ||!integer(metadata["trackedRight"],0,candidate.physicalOutputs-1,candidate.trackedEars[1])
                ||!readPaths(coefficients,25,24,tracked->room,error)||!readPaths(coefficients,8,8,tracked->late,error)
                ||!readPaths(coefficients,25,8,tracked->lateInjection,error))return fail(error,"Invalid tracked room/endpoints: "+error);
            std::vector<MimoConvolver::Path> lfe;
            if(!readPaths(coefficients,1,1,lfe,error)||lfe.size()!=1||lfe[0].taps.size()>8192)return fail(error,"Invalid tracked LFE bank.");tracked->lfeFilter=std::move(lfe[0].taps);
            int interpolation=0;
            if(wireVersion!=16&&(version==6||version==9)&&!metadata.hasProperty("trackedHrtfInterpolation"))return fail(error,"Missing tracked HRTF interpolation policy.");
            if(wireVersion==16&&metadata.hasProperty("trackedHrtfInterpolation"))return fail(error,"Sparse-only v16 must not claim a dense HRTF grid.");
            if(metadata.hasProperty("trackedHrtfInterpolation")&&!integer(metadata["trackedHrtfInterpolation"],0,2,interpolation))
                return fail(error,"Invalid tracked HRTF interpolation policy.");
            if(wireVersion!=16&&version==6&&interpolation!=1)return fail(error,"Version 6 requires phase-aligned HRTF interpolation.");
            if(version!=9&&interpolation==2)return fail(error,"Learned HRTF grids require version 9.");
            if(version==9&&interpolation!=2)return fail(error,"Version 9 requires a full-support learned HRTF model.");
            if(wireVersion!=16){const auto bank=SphericalHrtfBank::read(coefficients,(SphericalHrtfBank::Interpolation)interpolation);if(!bank)return fail(error,bank.error);tracked->hrtf=bank.bank;}
            tracked->report=candidate.report;
            if(wireVersion==15||wireVersion==16)
            {
                const auto direct=SparseDirectHrtf::read(coefficients);
                if(!direct)return fail(error,direct.error);
                if(direct.field->formatVersion()!=(wireVersion==16?2:1))return fail(error,"Sparse Direct wire representation differs from its archive capability.");
                tracked->measuredDirect=direct.field;
            }
            tracked->lateRecipeFingerprint=metadata["directionalLateRecipe"].toString();
            if(metadata.hasProperty("trackedLateColour"))
            {
                juce::MemoryBlock bytes;
                if(!metadata["trackedLateColour"].isString()||!bytes.fromBase64Encoding(metadata["trackedLateColour"].toString())||bytes.getSize()!=25u*3u*8u)
                    return fail(error,"Invalid exact late colour archive.");
                juce::MemoryInputStream colours(bytes,false);
                for(int i=0;i<25;++i){std::array<double,3> g{};for(auto& x:g)x=colours.readDouble();
                    if(!validPerceptualLateColour(g))return fail(error,"Invalid passive late colour archive.");tracked->lateColour.push_back(g);}
            }
            for(const auto& path:tracked->room)tracked->support=std::max(tracked->support,(int)path.taps.size());
            for(const auto& path:tracked->late)tracked->support=std::max(tracked->support,(int)path.taps.size());
            if(!tracked->lateColour.empty())tracked->support+=1023;
            tracked->support+=(int)tracked->lfeFilter.size()-1;
            if(wireVersion==14)
            {
                if(coefficients.getTotalLength()-coefficients.getPosition()<12||coefficients.readInt()!=physicalTrackedMagic)
                    return fail(error,"Missing physical tracked XTC neutral bank.");
                auto physical=std::make_shared<RmsFirBank>();physical->trim=coefficients.readFloat();
                std::vector<MimoConvolver::Path> paths;
                if(!readPaths(coefficients,2,2,paths,error)||paths.size()!=4)return fail(error,"Incomplete physical tracked XTC neutral bank.");
                const std::array<FilterPath,4> order{FilterPath::speakerLeftFromLeft,FilterPath::speakerLeftFromRight,
                    FilterPath::speakerRightFromLeft,FilterPath::speakerRightFromRight};
                for(auto& path:paths)physical->taps[(size_t)order[(size_t)(path.output*2+path.input)]]=std::move(path.taps);
                tracked->physicalXtc=physical;candidate.physicalXtc=std::move(physical);
            }
            candidate.trackedField=std::move(tracked);
        }
        if(version==12&&!readMonoPayload(coefficients,metadata["monoCorrection"],candidate,error))return false;
        if(wireVersion==17)
        {
            if(!measuredYawEndpoints(candidate,candidate.trackedEars))return fail(error,"Invalid measured yaw endpoints.");
            auto d=std::make_shared<MeasuredYawDesign>();
            for(const auto& p:candidate.configuration.measuredYawPoses)
            {
                if(p.targetYawDegrees==0)d->neutral=(int)d->yawDegrees.size();
                d->yawDegrees.push_back(p.yawDegrees);
            }
            d->bank.sourceStates=candidate.virtualChannels;
            d->bank.listenerStates=(int)d->yawDegrees.size();
            d->bank.responses.resize((size_t)candidate.virtualChannels*d->yawDegrees.size());
            for(auto& response:d->bank.responses)for(auto& ir:response.ears)
            {
                const auto remaining=coefficients.getTotalLength()-coefficients.getPosition();
                if(remaining<8)return fail(error,"Truncated measured yaw bank.");
                const int n=coefficients.readInt();
                if(n<1||n>RetargetableBrirConvolver::maximumTaps||4ll*n+4>remaining)
                    return fail(error,"Invalid measured yaw filter length.");
                ir.resize((size_t)n);
                for(float& v:ir)
                    if(!std::isfinite(v=coefficients.readFloat()))return fail(error,"Non-finite measured yaw filter.");
            }
            candidate.measuredYaw=std::move(d);
        }
        if (coefficients.getPosition() != coefficients.getTotalLength()) return fail (error, "Trailing spatial matrix data.");
        if(wireVersion<13&&candidate.configuration.stereoXtc&&!candidate.configuration.spatialBypassed
            &&(version==7||version==8||version==10||version==12)&&candidate.sceneSources==pcmScene(2,false))
        {
            // Legacy Stereo ignored its dormant authored Scene and always read
            // PCM lanes 0/1. Pin that actual old contract, not the dormant map.
            // Retain every archived coefficient and all timing/processing data.
            candidate.configuration.scene.sources=pcmScene(2,false);
            candidate.sceneSources=stereoFrontSources(candidate.configuration.scene.sources);
        }
        if (! validateGraph (candidate, error, candidate.outputFilters.get())) return false;
        const auto& settings = candidate.configuration;
        const auto& room = settings.headphoneRoom;
        if (room.mode != 0 && (room.mode != 1 || !room.useSpeakerGenerator
                               || !generation::publicStereoSupported (room.generator)))
            return fail(error, "Unsupported virtual XTC generator in spatial graph.");
        result = std::move (candidate); error.clear(); return true;
    }
    catch (const std::exception& exception) { return fail (error, "Spatial archive load failed: " + juce::String::fromUTF8 (exception.what())); }
    catch (...) { return fail (error, "Spatial archive load failed."); }
}
}
