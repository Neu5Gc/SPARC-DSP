#include "PerceptualField.h"
#include "FftPlanCache.h"
#include "DirectionalField.h"
#include "DirectDecoderReference.h"
#include <juce_cryptography/juce_cryptography.h>
#include <algorithm>
#include <cmath>
#include <complex>
#include <stdexcept>

namespace xtc::spatial
{
namespace
{
constexpr double rate=48000, pi=juce::MathConstants<double>::pi;
using Stereo=std::array<std::vector<float>,2>;
void check(bool ok,const char* why){if(!ok)throw std::runtime_error(why);}
void checkpoint(const std::function<bool()>& c){check(!c||!c(),"Field preparation superseded.");}
bool range(double x,double lo,double hi){return std::isfinite(x)&&x>=lo&&x<=hi;}
double energy(const Stereo& a){double sum=0;for(const auto& e:a)for(float v:e)sum+=(double)v*v;return sum;}
double gain(double db){return std::pow(10.0,db/20.0);}
std::array<double,3> unit(double az,double el)
{az*=pi/180;el*=pi/180;return {std::cos(az)*std::cos(el),std::sin(az)*std::cos(el),std::sin(el)};}
double dot(const std::array<double,3>& a,const std::array<double,3>& b)
{return a[0]*b[0]+a[1]*b[1]+a[2]*b[2];}
void addShifted(Stereo& to,const Stereo& from,double delay,double scale)
{
    // Causal two-tap fractional delay with zero extension (no circular/FFT shift).
    for(int ear=0;ear<2;++ear)for(size_t i=0;i<from[ear].size();++i)
    {
        const double at=(double)i+delay;const auto n=(int)std::floor(at);const double f=at-n;
        if(n>=0&&n<(int)to[ear].size())to[ear][(size_t)n]+=(float)(from[ear][i]*scale*(1-f));
        if(n+1>=0&&n+1<(int)to[ear].size())to[ear][(size_t)n+1]+=(float)(from[ear][i]*scale*f);
    }
}
Stereo emptyStereo(int n){return {std::vector<float>((size_t)n),std::vector<float>((size_t)n)};}
void relativeEnergy(Stereo& x,double directEnergy,double db)
{const auto e=energy(x);if(e>1.e-24){const double scale=std::sqrt(directEnergy/e)*gain(db);for(auto& ear:x)for(float& v:ear)v=(float)(v*scale);}}
int nearest(const std::vector<StereoBrir>& bank,double az,double el)
{auto u=unit(az,el);int best=0;double score=-2;for(int i=0;i<(int)bank.size();++i){const auto& d=bank[(size_t)i].direction;const auto s=dot(u,unit(d.azimuthDegrees,d.elevationDegrees));if(s>score){score=s;best=i;}}return best;}
void filterEarly(Stereo& x,double cutoff,double allpass)
{
    const double alpha=1-std::exp(-2*pi*cutoff/rate);
    for(auto& ear:x){ear.resize(ear.size()+512,0);double low=0,previousIn=0,previousOut=0;for(float& v:ear){low+=alpha*(v-low);const double out=allpass*low+previousIn-allpass*previousOut;previousIn=low;previousOut=out;v=(float)out;}}
}
std::vector<float> convolve(const std::vector<float>& a,const std::vector<float>& b,int limit,const std::function<bool()>& cancel)
{
    checkpoint(cancel);int order=0,n=1;const auto full=a.size()+b.size()-1;while((size_t)n<full){n*=2;++order;}
    const auto firstA=std::find_if(a.begin(),a.end(),[](float x){return x!=0;});
    const auto firstB=std::find_if(b.begin(),b.end(),[](float x){return x!=0;});
    if(firstA==a.end()||firstB==b.end())return std::vector<float>((size_t)std::min<int>(limit,(int)full),0);
    const size_t causalStart=(size_t)(firstA-a.begin())+(size_t)(firstB-b.begin());
    const FftPlanCache::Lease fftPlan(order);const auto& fft=fftPlan.fft();std::vector<std::complex<float>> x((size_t)n),y((size_t)n),z((size_t)n);
    for(size_t i=0;i<a.size();++i)x[i]=a[i];for(size_t i=0;i<b.size();++i)y[i]=b[i];
    fft.perform(x.data(),z.data(),false);fft.perform(y.data(),x.data(),false);
    for(int i=0;i<n;++i)z[(size_t)i]*=x[(size_t)i];fft.perform(z.data(),y.data(),true);
    // FFT roundoff must not create coefficients before the exact input support.
    // This restores mathematical zeros, with no threshold/noise gate, no crop
    // and no change to the complete causal response or its sample origin.
    std::vector<float> out((size_t)std::min<int>(limit,(int)full));for(size_t i=causalStart;i<out.size();++i)out[i]=y[i].real();checkpoint(cancel);return out;
}
}
bool validPerceptualField(const PerceptualFieldSettings& s,bool allowArchived) noexcept
{
    if(s.archivedRecipe.isObject())
    {
        if(!s.archivedRecipe.getDynamicObject()||s.lateModel!=0||s.hasDirectionalLateRecipe||s.decoderReference!=0)return false;
        if((fieldHasEarly(s.mode)||fieldHasLate(s.mode))&&!allowArchived)return false;
        auto checked=s;checked.archivedRecipe=juce::var{};checked.room=perceptualRoomPreset(1);
        return validPerceptualField(checked);
    }
    if(s.lateModel<0||s.lateModel>1||s.decoderReference<0||s.decoderReference>1)return false;
    if(s.lateModel==1||s.hasDirectionalLateRecipe)for(const auto& bands:s.directionalRtSeconds)for(double rt:bands)if(!range(rt,.05,3))return false;
    if(!validPerceptualRoom(s.room)||s.mode<0||s.mode>4||s.directPolicy<0||s.directPolicy>1||s.seed<0||s.seed>1000000||s.taps<1024||s.taps>131072
       ||!range(s.directDb,-60,12)||!range(s.earlyDb,-60,6)||!range(s.lateDb,-60,6)
       ||!range(s.directWindowMs,.5,10)||!range(s.earlyLowpassHz,500,20000)||!range(s.earlyAllpass,-.8,.8)
       ||!range(s.latePredelayMs,0,200)||!range(s.rtLowSeconds,.1,3)||!range(s.rtHighSeconds,.05,3)
       ||s.rtHighSeconds>s.rtLowSeconds||!range(s.dampingHz,200,12000)||!range(s.lateWidth,.05,2))return false;
    return true;
}
juce::var serialisePerceptualField(const PerceptualFieldSettings& s)
{
    // Never normalise an impossible new in-memory identity into an old recipe.
    if(s.lateModel<0||s.lateModel>1||s.decoderReference<0||s.decoderReference>1
        ||(s.archivedRecipe.isObject()&&(!s.archivedRecipe.getDynamicObject()||s.lateModel!=0||s.hasDirectionalLateRecipe||s.decoderReference!=0)))return {};
    if(s.archivedRecipe.isObject())
    {auto stored=s.archivedRecipe.clone();stored.getDynamicObject()->setProperty("enabled",s.enabled);stored.getDynamicObject()->setProperty("mode",s.mode);return stored;}
    const bool directional=s.lateModel==1||s.hasDirectionalLateRecipe;
    auto* o=new juce::DynamicObject;o->setProperty("version",s.decoderReference==1?7:directional?6:5);o->setProperty("enabled",s.enabled);
    auto* room=new juce::DynamicObject;
    room->setProperty("algorithm",s.room.algorithm);room->setProperty("profile",s.room.profile);room->setProperty("size",s.room.size);
    room->setProperty("scattering",s.room.scattering);room->setProperty("audience",s.room.audience);
    room->setProperty("earlyBuildMs",s.room.earlyBuildMs);room->setProperty("wallSplayDegrees",s.room.wallSplayDegrees);
    room->setProperty("horizontalBeamDegrees",s.room.horizontalBeamDegrees);room->setProperty("verticalBeamDegrees",s.room.verticalBeamDegrees);
    room->setProperty("earlyCeilingDb",s.room.earlyCeilingDb);
    juce::Array<juce::var> surfaces;for(const auto& surface:s.room.absorption){juce::Array<juce::var> bands;for(double x:surface)bands.add(x);surfaces.add(juce::var(bands));}
    room->setProperty("absorption",surfaces);o->setProperty("room",room);
    o->setProperty("mode",s.mode);o->setProperty("directPolicy",s.directPolicy);o->setProperty("seed",s.seed);o->setProperty("taps",s.taps);
    o->setProperty("directDb",s.directDb);o->setProperty("earlyDb",s.earlyDb);o->setProperty("lateDb",s.lateDb);
    o->setProperty("directWindowMs",s.directWindowMs);o->setProperty("earlyLowpassHz",s.earlyLowpassHz);o->setProperty("earlyAllpass",s.earlyAllpass);
    o->setProperty("latePredelayMs",s.latePredelayMs);o->setProperty("rtLowSeconds",s.rtLowSeconds);o->setProperty("rtHighSeconds",s.rtHighSeconds);
    o->setProperty("dampingHz",s.dampingHz);o->setProperty("lateWidth",s.lateWidth);
    if(directional)
    {
        o->setProperty("lateModel",s.lateModel==1?"directional-shelf-v1":"shared-v5");
        auto* late=new juce::DynamicObject;late->setProperty("scattering",s.directionalScattering);late->setProperty("meanCompensation",s.directionalMeanCompensation);
        juce::Array<juce::var> directions;for(const auto& row:s.directionalRtSeconds){juce::Array<juce::var> bands;for(double rt:row)bands.add(rt);directions.add(juce::var(bands));}
        late->setProperty("rtSeconds",directions);o->setProperty("directionalLate",late);
    }
    if(s.decoderReference==1)o->setProperty("decoderReference","linked-short-v1");
    return o;
}
juce::String perceptualLateRecipeFingerprint(const PerceptualFieldSettings& s)
{
    if(s.lateModel!=1||!s.enabled||!fieldHasLate(s.mode))return {};
    if(!validPerceptualField(s))return {};
    auto late=s;late.decoderReference=0; // C is bound independently, including when Late is inactive.
    const auto json=juce::JSON::toString(serialisePerceptualField(late));
    return juce::SHA256(json.toRawUTF8(),json.getNumBytesAsUTF8()).toHexString();
}
juce::String perceptualDecoderReferenceFingerprint(const PerceptualFieldSettings& s,DecoderReferenceContext context)
{
    if(!usesIndependentDecoderReference(s,context)||!validPerceptualField(s))return {};
    const auto json=juce::String("SPARC measured decoder pre-room-ETC-v2\nwindow-samples=")
        +juce::String((int)std::lround(s.directWindowMs*48))+"\n"+juce::JSON::toString(serialisePerceptualField(s));
    return juce::SHA256(json.toRawUTF8(),json.getNumBytesAsUTF8()).toHexString();
}
bool deserialisePerceptualField(const juce::var& v,PerceptualFieldSettings& result,juce::String& error)
{
    PerceptualFieldSettings s;auto fail=[&]{error="Invalid native field recipe (version 5/6/7).";return false;};
    // JUCE arrays and non-Dynamic reference objects may report isObject().
    // Only a DynamicObject provides the named recipe properties below.
    if(!v.getDynamicObject()||!v["version"].isInt()||!v["enabled"].isBool())return fail();
    const int version=(int)v["version"];
    if(version<2||version>7)return fail();
    if(version==7)
    {if(!v["decoderReference"].isString()||v["decoderReference"].toString()!="linked-short-v1")return fail();s.decoderReference=1;}
    for(const char* k:{"mode","directPolicy","seed","taps"})if(!v[k].isInt())return fail();
    for(const char* k:{"directDb","earlyDb","lateDb","directWindowMs","earlyLowpassHz","earlyAllpass","latePredelayMs","rtLowSeconds","rtHighSeconds","dampingHz","lateWidth"})
        if(!v[k].isDouble()&&!v[k].isInt())return fail();
    s.enabled=(bool)v["enabled"];s.mode=(int)v["mode"];s.directPolicy=(int)v["directPolicy"];s.seed=(int)v["seed"];s.taps=(int)v["taps"];
    s.directDb=(double)v["directDb"];s.earlyDb=(double)v["earlyDb"];s.lateDb=(double)v["lateDb"];
    s.directWindowMs=(double)v["directWindowMs"];s.earlyLowpassHz=(double)v["earlyLowpassHz"];s.earlyAllpass=(double)v["earlyAllpass"];
    s.latePredelayMs=(double)v["latePredelayMs"];s.rtLowSeconds=(double)v["rtLowSeconds"];s.rtHighSeconds=(double)v["rtHighSeconds"];s.dampingHz=(double)v["dampingHz"];s.lateWidth=(double)v["lateWidth"];
    if(version==6||(version==7&&(v.hasProperty("lateModel")||v.hasProperty("directionalLate"))))
    {
        if(!v["lateModel"].isString())return fail();
        const auto identity=v["lateModel"].toString();if(identity!="shared-v5"&&identity!="directional-shelf-v1")return fail();
        s.lateModel=identity=="directional-shelf-v1"?1:0;s.hasDirectionalLateRecipe=true;
        const auto late=v["directionalLate"];if(!late.getDynamicObject()||late.getDynamicObject()->getProperties().size()!=3
            ||!late["scattering"].isBool()||!late["meanCompensation"].isBool())return fail();
        s.directionalScattering=(bool)late["scattering"];s.directionalMeanCompensation=(bool)late["meanCompensation"];
        const auto* directions=late["rtSeconds"].getArray();if(!directions||directions->size()!=8)return fail();
        for(int q=0;q<8;++q){const auto* bands=(*directions)[q].getArray();if(!bands||bands->size()!=3)return fail();
            for(int b=0;b<3;++b){const auto& rt=(*bands)[b];if(!rt.isInt()&&!rt.isDouble())return fail();s.directionalRtSeconds[(size_t)q][(size_t)b]=(double)rt;}}
    }
    if(version>=5)
    {
        const auto r=v["room"];if(!r.getDynamicObject()||!r["profile"].isInt()||!r["algorithm"].isInt())return fail();
        for(const char* k:{"size","scattering","audience","earlyBuildMs","wallSplayDegrees","horizontalBeamDegrees","verticalBeamDegrees","earlyCeilingDb"})
            if(!r[k].isDouble()&&!r[k].isInt())return fail();
        s.room.profile=(int)r["profile"];s.room.algorithm=(int)r["algorithm"];s.room.size=(double)r["size"];
        s.room.scattering=(double)r["scattering"];s.room.audience=(double)r["audience"];
        s.room.earlyBuildMs=(double)r["earlyBuildMs"];s.room.wallSplayDegrees=(double)r["wallSplayDegrees"];
        s.room.horizontalBeamDegrees=(double)r["horizontalBeamDegrees"];s.room.verticalBeamDegrees=(double)r["verticalBeamDegrees"];s.room.earlyCeilingDb=(double)r["earlyCeilingDb"];
        const auto* surfaces=r["absorption"].getArray();if(!surfaces||surfaces->size()!=3)return fail();
        for(int group=0;group<3;++group)
        {const auto* bands=(*surfaces)[group].getArray();if(!bands||bands->size()!=3)return fail();
            for(int b=0;b<3;++b){const auto& x=(*bands)[b];if(!x.isDouble()&&!x.isInt())return fail();s.room.absorption[(size_t)group][(size_t)b]=(double)x;}}
        const auto expected=serialisePerceptualField(s);
        const auto sameKeys=[](const juce::var& actual,const juce::var& shape)
        {const auto* object=actual.getDynamicObject();const auto* expectedObject=shape.getDynamicObject();if(!object||!expectedObject)return false;
            const auto& keys=expectedObject->getProperties();if(object->getProperties().size()!=keys.size())return false;
            for(int i=0;i<keys.size();++i)if(!actual.hasProperty(keys.getName(i)))return false;return true;};
        if(!sameKeys(v,expected)||!sameKeys(r,expected["room"]))return fail();
    }
    if(version<5)
    {
        // Preserve metadata for exact installed coefficient replay only. None
        // of these event values is ever supplied to a synthesis implementation.
        const auto* events=v["reflections"].getArray();if(!events||events->size()!=4)return fail();
        for(const auto& event:*events)
        {if(!event.getDynamicObject()||event.getDynamicObject()->getProperties().size()!=4)return fail();
            for(const char* k:{"delayMs","azimuth","elevation","levelDb"})if((!event[k].isDouble()&&!event[k].isInt())||!std::isfinite((double)event[k]))return fail();}
        if(v.getDynamicObject()->getProperties().size()!=(version==2?18:19))return fail();
        if(version>=3)
        {
            const auto r=v["room"];if(!r.getDynamicObject()||r.getDynamicObject()->getProperties().size()!=(version==4?7:6)||!r["profile"].isInt()||(int)r["profile"]<1||(int)r["profile"]>3)return fail();
            for(const char* k:{"size","absorption","scattering","audience","clarity"})if((!r[k].isDouble()&&!r[k].isInt())||!std::isfinite((double)r[k]))return fail();
            if(!range((double)r["size"],version==4?.9:.5,2)||!range((double)r["absorption"],0,.95)||!range((double)r["scattering"],0,1)||!range((double)r["audience"],0,1)||!range((double)r["clarity"],0,1))return fail();
            if(version==4&&(!r["algorithm"].isInt()||(int)r["algorithm"]!=2))return fail();
        }
        s.archivedRecipe=v.clone();
        if(fieldHasEarly(s.mode)||fieldHasLate(s.mode))
        {s.room.profile=version==2?0:(int)v["room"]["profile"];s.room.algorithm=version==4?2:1;}
    }
    if(!validPerceptualField(s,true))return fail();result=s;error.clear();return true;
}
PerceptualFieldResult preparePerceptualField(const std::vector<StereoBrir>& bank,const PerceptualFieldSettings& s,const std::function<bool()>& cancel,const acoustic::EtcSettings& requestedDecay,DecoderReferenceContext referenceContext,const std::vector<StereoBrir>* preRoomEtcReference,bool sourceDecayAlreadyApplied)
{
    PerceptualFieldResult result;
    try
    {
        check(validPerceptualField(s),s.archivedRecipe.isObject()?"Legacy synthesis was removed; select a current room profile and generate again. Stored coefficients are unchanged.":"Invalid field parameters.");check(!bank.empty()&&bank.size()<=32,"Field requires 1..32 directions.");
        check(referenceContext==DecoderReferenceContext::inactive||referenceContext==DecoderReferenceContext::measuredNonModelledScene,"Invalid decoder reference context.");
        const bool independent=usesIndependentDecoderReference(s,referenceContext);
        const juce::String inactiveReport="Separate decoder reference is stored but inactive; an eligible measured Scene with active Early/Late is required.\n";
        checkpoint(cancel);
        for(const auto& h:bank){check(h.sampleRate==rate&&h.ears[0].size()>=64&&h.ears[0].size()==h.ears[1].size()&&h.ears[0].size()<=262144,"Invalid field source support/rate.");for(const auto& ear:h.ears)for(float v:ear)check(std::isfinite(v),"Non-finite field source.");}
        const auto& referenceBank=independent&&preRoomEtcReference?*preRoomEtcReference:bank;
        if(independent)
        {
            check(referenceBank.size()==bank.size(),"Decoder reference direction count differs from audible source.");
            for(size_t i=0;i<bank.size();++i)
            {
                checkpoint(cancel);const auto& reference=referenceBank[i];const auto& audible=bank[i];
                const auto& a=audible.direction;const auto& b=reference.direction;
                check(b.id.isNotEmpty()&&a.id==b.id&&a.azimuthDegrees==b.azimuthDegrees
                    &&a.elevationDegrees==b.elevationDegrees&&a.distanceMetres==b.distanceMetres
                    &&a.lowFrequencyEffects==b.lowFrequencyEffects&&std::isfinite(b.azimuthDegrees)
                    &&std::isfinite(b.elevationDegrees)&&std::isfinite(b.distanceMetres)&&b.distanceMetres>0,
                    "Decoder reference directions/order differ from audible source.");
                for(size_t j=0;j<i;++j)check(referenceBank[j].direction.id!=b.id,"Duplicate decoder reference direction.");
                check(reference.sampleRate==rate&&reference.sampleRate==audible.sampleRate
                    &&reference.ears[0].size()==audible.ears[0].size()&&reference.ears[1].size()==audible.ears[1].size(),
                    "Decoder reference support/rate differs from audible source.");
                for(const auto& ear:reference.ears)for(size_t n=0;n<ear.size();++n)
                {if((n&8191u)==0)checkpoint(cancel);check(std::isfinite(ear[n]),"Non-finite decoder reference source.");}
            }
        }
        if(!s.enabled||s.mode==0){result.responses=bank;result.components[0]=bank;result.report="Measured response retained; no extra early/late room is added.\n";if(s.decoderReference==1)result.report+=inactiveReport;return result;}
        if(s.decoderReference==1&&!independent)result.report+=inactiveReport;
        std::vector<Stereo> direct,templates;std::vector<double> anchor,templateAnchor,onsets;
        for(size_t index=0;index<bank.size();++index)
        {
            const auto& h=bank[index];
            checkpoint(cancel);const auto l=detectBrirDirectArrival(h.ears[0],12,cancel),r=detectBrirDirectArrival(h.ears[1],12,cancel);
            check(l&&r,"Direct extraction requires trusted arrival in both ears; inspect the response or use measured mode.");
            const int end=std::max(l.peakSample,r.peakSample)+(int)std::lround(s.directWindowMs*48);
            check(end+48<s.taps,"Field support is too short for the retained direct arrival.");
            DirectDecoderReference reference;
            if(independent)
            {
                const auto& original=referenceBank[index];
                const auto left=detectBrirDirectArrival(original.ears[0],12,cancel),right=detectBrirDirectArrival(original.ears[1],12,cancel);
                check(left&&right,"Separate decoder reference requires its own trusted arrivals in both ears.");
                reference=prepareDirectDecoderReference(original,{left,right},s.directWindowMs,cancel);
                check(bool(reference),reference.error.toRawUTF8());
            }
            auto d=h.ears;
            if(s.directPolicy==0)
                for(auto& e:d){e.resize((size_t)std::min(end+48,(int)e.size()));for(int n=end;n<(int)e.size();++n)e[(size_t)n]*=(float)(.5+.5*std::cos(pi*(n-end)/48.0));}
            else if(sourceDecayAlreadyApplied)
                result.report+=h.direction.id+": frequency-dependent direct base reuses the identical source envelope; no second application.\n";
            else
            {
                auto decay=requestedDecay;decay.enabled=true;
                auto matched=acoustic::matchEtcEnvelope({d[0],d[1]},rate,std::max(l.peakSample,r.peakSample),decay,cancel);
                check((bool)matched,"Frequency-dependent source decay failed.");
                d={std::move(matched.channels[0]),std::move(matched.channels[1])};
                result.report+=h.direction.id+": frequency-dependent direct-dominant base; residual late-energy change "
                    +juce::String(matched.lateEnergyChangeDb,2)+" dB. "+juce::String(matched.report)+"\n";
            }
            const double centre=.5*(l.peakSample+r.peakSample);
            const int crop=std::max(0,std::min(l.onsetSample,r.onsetSample)-32);
            double removed=0;
            if(independent)
            {
                removed=reference.removedPrefixEnergy;
                templates.push_back(std::move(reference.ears));templateAnchor.push_back(reference.anchorSamples);
                result.report+=h.direction.id+": separate linked-short measured decoder from pre-room-ETC source; audible Direct base retained before common output gain. This is not an anechoic HRIR estimate.\n";
            }
            else
            {
                auto decoder=d;
                for(auto& ear:decoder)
                {
                    for(int n=0;n<crop;++n)removed+=(double)ear[(size_t)n]*ear[(size_t)n];
                    ear.erase(ear.begin(),ear.begin()+crop);
                    // Start at zero without altering the trusted onset or inter-ear delay.
                    for(int n=0;n<16 && n<(int)ear.size();++n)ear[(size_t)n]*=(float)(.5-.5*std::cos(pi*n/16.));
                }
                templates.push_back(std::move(decoder));templateAnchor.push_back(centre-crop);
            }
            direct.push_back(std::move(d));anchor.push_back(centre);onsets.push_back(std::min(l.onsetSample,r.onsetSample));
            if(independent)
                result.report+=h.direction.id+": synthesis decoder removed "+juce::String(reference.commonCropSamples)+" recording-prefix samples ("
                    +juce::String(10*std::log10(std::max(1e-30,removed)/std::max(1e-30,energy(referenceBank[index].ears))),1)+" dB of reference-source energy). Audible Direct ITD "
                    +juce::String(r.peakSample-l.peakSample)+" samples. Direct-base prefix follows the selected recording policy.\n";
            else result.report+=h.direction.id+": synthesis decoder removed "+juce::String(crop)+" recording-prefix samples ("
                +juce::String(10*std::log10(std::max(1e-30,removed)/std::max(1e-30,energy(h.ears))),1)+" dB of original energy); ITD "
                +juce::String(r.peakSample-l.peakSample)+" samples. Direct-base prefix follows the selected recording policy.\n";
        }
        if(s.room.profile)
        {
            // The same source-dependent compiler is used by speakers, measured
            // decoder adapters, modelled BRIR and current-pose Stereo XTC.
            SpatialLayout basis{"perceptual-decoder","Measured directional decoders",{}};
            size_t decoderSupport=0;
            for(size_t i=0;i<bank.size();++i)
            {const auto& d=bank[i].direction;basis.channels.push_back({d.id.toStdString(),d.id.toStdString(),d.azimuthDegrees,d.elevationDegrees,1,d.lowFrequencyEffects});decoderSupport=std::max(decoderSupport,templates[i][0].size());}
            const auto field=prepareDirectionalField(basis,s,cancel);check(bool(field),field.error.toRawUTF8());
            result.maximumLoopGain=field.maximumLoopGain;
            // Preserve arbitrary retained recording lead-in. A fixed spare
            // 1024 samples rejects otherwise feasible responses with e.g.96ms
            // lead-in, although the complete convolution fits the actual cap.
            const double maximumShift=std::max(0.,*std::max_element(anchor.begin(),anchor.end())-*std::min_element(templateAnchor.begin(),templateAnchor.end()));
            size_t fieldSupport=(size_t)s.taps;for(const auto& part:field.components)for(const auto& path:part)fieldSupport=std::max(fieldSupport,path.taps.size());
            size_t support=fieldSupport+decoderSupport+(size_t)std::ceil(maximumShift)+1;
            if(independent)for(const auto& response:direct)for(const auto& ear:response)support=std::max(support,ear.size());
            check(support<=262144,"Complete perceptual field/decoder exceeds 262144 samples; choose shorter source support.");
            for(size_t source=0;source<bank.size();++source)
            {
                checkpoint(cancel);auto output=bank[source];output.ears=emptyStereo((int)support);
                auto early=emptyStereo((int)support),late=emptyStereo((int)support);
                for(int part=1;part<3;++part)for(const auto& path:field.components[(size_t)part])if(path.input==(int)source)
                {
                    Stereo decoded;for(int ear=0;ear<2;++ear)decoded[(size_t)ear]=convolve(path.taps,templates[(size_t)path.output][(size_t)ear],(int)support,cancel);
                    const double shift=anchor[source]-templateAnchor[(size_t)path.output];
                    check(shift>=0,"Perceptual decoder has insufficient causal leading support.");
                    check(shift+decoded[0].size()+1<=support,"Complete perceptual field would exceed selected response support.");
                    addShifted(part==1?early:late,decoded,shift,1);
                }
                for(int part=0;part<3;++part)
                {auto component=bank[source];component.ears=part==0?direct[source]:part==1?early:late;if(part==0)for(auto& ear:component.ears)for(auto& x:ear)x*= (float)gain(s.directDb);result.components[(size_t)part].push_back(std::move(component));}
                addShifted(output.ears,direct[source],0,gain(s.directDb));addShifted(output.ears,early,0,1);addShifted(output.ears,late,0,1);result.responses.push_back(std::move(output));
            }
            result.report+=field.report+"Measured direct decoder adapter: full linear convolution support retained, no second early/late energy matching. Directional decoding is limited by the supplied measured directions.\n";
            if(independent)
            {auto identity=perceptualDecoderReferenceFingerprint(s,referenceContext);checkpoint(cancel);result.decoderReferenceFingerprint=std::move(identity);}
            return result;
        }
        // All supported profiles return through the shared directional FDN
        // adapter above; the duplicate legacy event generator is removed.
    }
    catch(const std::exception& e){result.error=e.what();result.responses.clear();result.decoderReferenceFingerprint.clear();
        if(usesIndependentDecoderReference(s,referenceContext))for(auto& part:result.components)part.clear();}
    return result;
}
}
