#include "Persistence/AppPaths.h"
#include "Native/Design.h"
#include "MimoAuthoring.h"
#include "Spatialization/SourceVirtualReference.h"
#include <juce_cryptography/juce_cryptography.h>
#include <thread>
#include <algorithm>
#include <set>
#include <cmath>

namespace xtc::mimo
{
juce::var copy(const juce::var& v){return v.clone();}
juce::String fingerprint(const juce::var& v)
{const auto s=juce::JSON::toString(v,true);return juce::SHA256(s.toRawUTF8(),s.getNumBytesAsUTF8()).toHexString();}
bool hasAutomaticSourceReference(const juce::var& recipe)
{return recipe["domain"].toString()=="source"&&spatial::sourceVirtualMeasurementQualified(recipe["measurement"]);}
juce::String designKey(const juce::var& recipe)
{
    auto value=copy(recipe["measurement"]);
    if(value["measurements"].isArray())for(auto& cell:*value["measurements"].getArray())if(auto* o=cell.getDynamicObject())
    {o->removeProperty("path");o->removeProperty("original_path");o->removeProperty("original_brir_path");}
    juce::var identity(new juce::DynamicObject());identity.getDynamicObject()->setProperty("measurement",value);
    identity.getDynamicObject()->setProperty("domain",recipe["domain"]);identity.getDynamicObject()->setProperty("reference_confirmed",recipe["reference_confirmed"]);
    return fingerprint(identity);
}
juce::File cacheDirectory()
{return app_paths::getSharedDataDirectory().getChildFile("MIMO");}
juce::File findRuntime()
{return juce::File::getSpecialLocation(juce::File::currentExecutableFile).getSiblingFile("mimo");}
juce::var loadSchema(const juce::File& runtime,juce::String& error)
{
    const auto file=runtime.getChildFile("app_schema.json");
    if(!file.existsAsFile()||file.getSize()>65536){error="MIMO generator resources are missing from this app build.";return {};}
    const auto schema=juce::JSON::parse(file);
    if((int)schema["version"]!=1||!schema["fields"].isArray()){error="Invalid MIMO option schema.";return {};}
    return schema;
}
juce::var emptyRecipe(bool source)
{
    juce::var r(new juce::DynamicObject()),m(new juce::DynamicObject());
    r.getDynamicObject()->setProperty("format","sparc.mimo.authoring.v1");r.getDynamicObject()->setProperty("domain",source?"source":"physical");
    auto* o=m.getDynamicObject();o->setProperty("schema_version",1);o->setProperty("sample_rate",48000);o->setProperty("timing_reference","unqualified");
    o->setProperty("settings",juce::var(new juce::DynamicObject()));
    for(auto* key:{"positions","speakers","inputs","measurements"})o->setProperty(key,juce::Array<juce::var>{});
    r.getDynamicObject()->setProperty("measurement",m);return r;
}
bool validRecipe(const juce::var& r)
{
    if(r.isVoid())return true;
    if(!r.isObject()||r["format"].toString()!="sparc.mimo.authoring.v1"||(r["domain"].toString()!="source"&&r["domain"].toString()!="physical"))return false;
    const auto m=r["measurement"];if(!m.getDynamicObject()||!m["settings"].getDynamicObject()||(int)m["schema_version"]!=1||(int)m["sample_rate"]!=48000)return false;
    for(auto* key:{"positions","speakers","inputs","measurements"})if(!m[key].isArray())return false;
    if(m["positions"].getArray()->size()>32||m["speakers"].getArray()->size()>24||m["inputs"].getArray()->size()>24||m["measurements"].getArray()->size()>768)return false;
    const auto numericOrDraft=[](const juce::var& v){return v.isString()?v.toString().length()<=256:(v.isInt()||v.isInt64()||v.isDouble())&&std::isfinite((double)v);};
    const auto id=[](const juce::var& v){return v.isString()&&v.toString().isNotEmpty()&&v.toString().length()<=80;};
    if(m.hasProperty("support_groups"))
    {
        const auto* groups=m["support_groups"].getArray();
        if(!groups || groups->size()>24)return false;
        std::set<juce::String> keys;
        for(const auto& group:*groups)
        {
            if(!id(group["id"])||!keys.insert(group["id"].toString()).second||!group["enabled"].isBool())return false;
            for(auto key:{"low","high","gain"})
                if(!numericOrDraft(group[key])||group[key].isString())return false;
            if(double(group["low"])<0 || double(group["high"])>300 || double(group["high"])<double(group["low"])+1
                || double(group["gain"]) < -36 || double(group["gain"]) > 6)return false;
        }
    }
    const auto hash=[](const juce::var& v){return v.isString()&&v.toString().length()==64&&v.toString().containsOnly("0123456789abcdef");};
    for(const auto& setting:m["settings"].getDynamicObject()->getProperties())if(!setting.value.isBool()&&!numericOrDraft(setting.value))return false;
    std::set<juce::String> positions,speakers;
    for(const auto& p:*m["positions"].getArray())
        if(!p.isObject()||!id(p["id"])||!positions.insert(p["id"].toString()).second||!p["enabled"].isBool()||!p["timing_eligible"].isBool()||!numericOrDraft(p["weight"])
           ||(p["split"].toString()!="train"&&p["split"].toString()!="validation"&&p["split"].toString()!="holdout"))return false;
    for(const auto& s:*m["speakers"].getArray())
        if(!s.isObject()||!id(s["id"])||!speakers.insert(s["id"].toString()).second||!s["enabled"].isBool()||!s["as_input"].isBool()||!numericOrDraft(s["low_hz"])||!numericOrDraft(s["high_hz"]))return false;
    std::set<std::pair<juce::String,juce::String>> cells;
    for(const auto& c:*m["measurements"].getArray())
    {
        if(!c.isObject()||!positions.count(c["position"].toString())||!speakers.count(c["speaker"].toString())||!cells.emplace(c["position"].toString(),c["speaker"].toString()).second
           ||!c["path"].isString()||c["path"].toString().isEmpty()||!hash(c["sha256"])||!c["channel"].isInt()||(int)c["channel"]<0||(int)c["channel"]>63
           ||!c["crop_start_sample"].isInt()||(int)c["crop_start_sample"]<0||!numericOrDraft(c["arrival_sample"])||!numericOrDraft(c["direct_end_sample"]))return false;
        if(r["domain"].toString()=="source"&&(!hash(c["original_sha256"])||!c["original_path"].isString()||!c["original_channel"].isInt()||(int)c["original_channel"]<0||(int)c["original_channel"]>63))return false;
        if(r["domain"].toString()=="source"&&c.hasProperty("effective_source_preparation_sha256")&&!hash(c["effective_source_preparation_sha256"]))return false;
    }
    for(const auto& input:*m["inputs"].getArray())if(!input.isObject()||!id(input["id"])||!speakers.count(input["primary_speaker"].toString()))return false;
    return true;
}
bool visitRecipeFiles(juce::var& recipe,const std::function<bool(juce::String&)>& callback)
{
    if(!validRecipe(recipe))return false;
    if(!recipe.isObject()||!recipe.hasProperty("measurement"))return true;
    recipe=copy(recipe);auto cells=recipe["measurement"]["measurements"];
    for(auto& cell:*cells.getArray())
    {
        if(!cell.isObject()||!cell["path"].isString())return false;
        auto path=cell["path"].toString();if(path.isEmpty()||!callback(path))return false;cell.getDynamicObject()->setProperty("path",path);
        if(cell.hasProperty("source_virtual_reference"))for(const auto* key:{"original_path","original_brir_path"})
        {
            auto original=cell[key].toString();if(original.isEmpty()||!callback(original))return false;
            cell.getDynamicObject()->setProperty(key,original);
        }
    }
    for(auto* key:{"candidate_file","review_file"})
        if(recipe.hasProperty(key))
        {if(!recipe[key].isString())return false;auto path=recipe[key].toString();if(path.isNotEmpty()&&!callback(path))return false;recipe.getDynamicObject()->setProperty(key,path);}
    return true;
}
juce::var mergeCaptures(const juce::var& current,const juce::var& added)
{
    auto m=copy(current);if(!m.isObject())m=copy(added);
    std::set<juce::String> replacing;for(const auto& p:*added["positions"].getArray())replacing.insert(p["id"].toString());
    for(auto* key:{"positions","measurements"})
    {
        auto& rows=*m[key].getArray();for(int i=rows.size();i-->0;)if(replacing.count(rows[i][juce::String(key)=="positions"?"id":"position"].toString()))rows.remove(i);
        for(const auto& row:*added[key].getArray())
        {
            auto replacement=copy(row);
            if(juce::String(key)=="positions")for(const auto& old:*current["positions"].getArray())if(old["id"]==row["id"])
                for(auto* userKey:{"enabled","split","weight"})if(old.hasProperty(userKey))replacement.getDynamicObject()->setProperty(userKey,old[userKey]);
            rows.add(std::move(replacement));
        }
    }
    for(const auto& s:*added["speakers"].getArray())
    {
        auto& speakers=*m["speakers"].getArray();bool found=false;
        for(auto& previous:speakers)if(previous["id"]==s["id"])
        {
            found=true;
            // Response identity is capture-derived; user option preservation
            // must not keep a stale alias after the attached data changes.
            previous.getDynamicObject()->removeProperty("shared_response_of");
            if(s.hasProperty("shared_response_of"))previous.getDynamicObject()->setProperty("shared_response_of",s["shared_response_of"]);
        }
        if(!found)speakers.add(copy(s));
    }
    // A capture owns its timing model. Never keep an older qualified token
    // when new or retained cells no longer bind to that exact digital model.
    auto* object=m.getDynamicObject();object->setProperty("timing_reference",added["timing_reference"]);
    object->removeProperty("source_virtual_reference");
    if(added.hasProperty("source_virtual_reference"))object->setProperty("source_virtual_reference",copy(added["source_virtual_reference"]));
    if(m["timing_reference"].toString()==spatial::sourceVirtualTiming&&!spatial::sourceVirtualMeasurementQualified(m))
    {object->setProperty("timing_reference","unqualified");object->removeProperty("source_virtual_reference");}
    return m;
}
struct DesignJob::State
{
    mutable std::mutex mutex;std::atomic<bool> stop{false};Status status;
};
DesignJob::DesignJob():state(std::make_shared<State>()){}
DesignJob::~DesignJob(){cancel();}
void DesignJob::cancel()noexcept{if(state)state->stop.store(true);}
DesignJob::Status DesignJob::status()const
{const std::lock_guard<std::mutex> lock(state->mutex);return state->status;}
void DesignJob::start(const juce::var& recipe,const juce::File& configuredRuntime,const juce::File& jobs)
{
    cancel();state=std::make_shared<State>();const auto shared=state;const auto request=copy(recipe);
    juce::ignoreUnused (configuredRuntime); // Legacy callers may supply the old external worker location.
    const auto directory=(jobs==juce::File()?cacheDirectory().getChildFile("jobs"):jobs).getChildFile(juce::Uuid().toString());
    {const std::lock_guard<std::mutex> lock(shared->mutex);shared->status.running=true;shared->status.detail="Preparing measurement snapshot";shared->status.inputKey=fingerprint(request["measurement"]);shared->status.directory=directory;}
    std::thread([shared,request,directory]
    {
        const auto finish=[&](juce::String message,bool cancelled=false,juce::var review={})
        {
            const std::lock_guard<std::mutex> lock (shared->mutex);
            auto& result = shared->status;
            result.running = false;
            result.cancelled = cancelled || shared->stop.load();
            result.complete = ! result.cancelled && review.getDynamicObject() != nullptr;
            result.detail = result.cancelled ? "MIMO generation cancelled; previous filters retained" : message;
            if (result.complete) result.review = std::move (review);
        };
        try
        {
            if(!validRecipe(request)||!request.isObject()||!request["measurement"].isObject())throw std::runtime_error("Invalid MIMO authoring recipe.");
            if(directory.createDirectory().failed())throw std::runtime_error("Cannot create managed MIMO job directory.");
            auto payload=copy(request);auto measurement=payload["measurement"];auto* object=measurement.getDynamicObject();
            juce::Array<juce::var> positions,speakers,inputs,cells;std::set<juce::String> pids,sids;
            if (request.hasProperty ("reference_confirmed") && ! request["reference_confirmed"].isBool())
                throw std::runtime_error ("Invalid timing confirmation.");
            if (measurement["timing_reference"].toString() == "paired_virtual_alignment"
                && request["domain"].toString() != "source")
                throw std::runtime_error ("A virtual alignment cannot qualify physical timing.");
            const bool virtualReference=hasAutomaticSourceReference(request);
            const bool digitalMetadata=measurement.hasProperty("source_virtual_reference")
                ||std::any_of(measurement["measurements"].getArray()->begin(),measurement["measurements"].getArray()->end(),
                    [](const auto& cell){return cell.hasProperty("source_virtual_reference");});
            if((measurement["timing_reference"].toString()==spatial::sourceVirtualTiming||digitalMetadata)&&!virtualReference)
                throw std::runtime_error("Digital source reference is stale, edited or not source-domain. Capture the aligned source again.");
            if(virtualReference)
            {
                // Read-only source checks stay on this worker, never on UI
                // availability/paint. Snapshot hashes are checked by the solver.
                for(const auto& cell:*measurement["measurements"].getArray())for(const auto* prefix:{"original_","original_brir_"})
                {
                    const juce::String key(prefix);const juce::File file(cell.getProperty(juce::Identifier(key+"path"),{}).toString());
                    if(!file.existsAsFile()||file.getSize()>128ll*1024*1024||juce::SHA256(file).toHexString()!=cell.getProperty(juce::Identifier(key+"sha256"),{}).toString())
                        throw std::runtime_error("Original paired source bytes changed or are unavailable. Capture the current source again.");
                }
            }
            bool clock=virtualReference||(bool)request["reference_confirmed"];
            for(const auto& p:*measurement["positions"].getArray())if(!p.hasProperty("enabled")||(bool)p["enabled"]){positions.add(p);pids.insert(p["id"].toString());clock&=(bool)p["timing_eligible"];}
            for(const auto& s:*measurement["speakers"].getArray())if(!s.hasProperty("enabled")||(bool)s["enabled"])
            {
                speakers.add(s);sids.insert(s["id"].toString());
                if(!s.hasProperty("as_input")||(bool)s["as_input"]){juce::var i(new juce::DynamicObject());i.getDynamicObject()->setProperty("id",s["id"]);i.getDynamicObject()->setProperty("primary_speaker",s["id"]);inputs.add(i);}
            }
            for(auto c:*measurement["measurements"].getArray())if(pids.count(c["position"].toString())&&sids.count(c["speaker"].toString()))
            {c=copy(c);c.getDynamicObject()->setProperty("arrival_kind",clock?"verified_direct":"unqualified");cells.add(c);}
            object->setProperty("positions",positions);object->setProperty("speakers",speakers);object->setProperty("inputs",inputs);object->setProperty("measurements",cells);const bool paired=request["domain"].toString()=="source"&&measurement["timing_reference"].toString()=="paired_virtual_alignment";
            object->setProperty("timing_reference",clock?(virtualReference?spatial::sourceVirtualTiming:paired?"paired_virtual_alignment":"shared_clock"):"unqualified");
            native::Control control;
            control.cancelled = [shared] { return shared->stop.load(); };
            control.progress = [shared] (const juce::String& message)
            {
                const std::lock_guard<std::mutex> lock (shared->mutex);
                shared->status.detail = message;
            };
            juce::Thread::setCurrentThreadName ("SPARC MIMO design");
            control.check();
            auto review = native::design (payload, directory, control);
            control.check();
            const auto file = directory.getChildFile ("review.json");
            review.getDynamicObject()->setProperty("review_file",file.getFullPathName());
            finish((bool)review["eligible"]?"Generation validated. Review the result before Apply.":"Generation completed with failed acceptance gates. Review available; Apply blocked.",false,review);
        }
        catch (const std::exception& e)
        {
            if (shared->stop.load()) finish ("MIMO generation cancelled; previous filters retained", true);
            else finish (e.what());
        }
    }).detach();
}
}
