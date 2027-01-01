#pragma once
#include "ListeningPlan.h"
#include "JuceIncludes.h"
#include "HeadphoneItdPolicy.h"
#include "HeadphoneRoomSimulation.h"
#include "BrirSourcePreparation.h"
#include "FilterLatency.h"
#include "PerceptualField.h"
#include "ResponseDefaults.h"
#include "SpatialLayout.h"
#include "Scene.h"
#include "SpatialPostEq.h"
#include "Persistence/GeneratorSettingsSerializer.h"
#include "Measurements/EtcEnvelope.h"
#include "Measurements/BrirVoicing.h"
#include <array>
#include <optional>

namespace xtc::spatial
{
enum class RenderDestination { speakers = 0, headphones = 1 };
enum class RendererMode { legacy = -1, direct = 0, spatial = 1, xtcOnly = 2 };
// Legacy routing is retained only for saved graphs/older callers. New UI choices
// are explicit bypass or VST3; bypass skips both matrices without erasing them.
enum class UpmixMode { legacyRouting = 0, vst3 = 1, bypass = 2, routingOnly = 3 };
inline constexpr int outputRoutingWidth = 32; // BUS2 capacity; lanes 0-1 processed L/R, 2-17 original Input 1..16.
inline bool validBrirPlaybackTaps(juce::int64 taps)
{ return taps==8192||taps==16384||taps==32768||taps==65536||taps==131072; }
struct MatrixCell
{
    int input = 0;
    std::string destinationId;
    float gain = 1.0f;
    juce::String impulseFile;
    int impulseChannel = 0;
};
struct PluginInputRoute
{
    int input = 0, output = 0;
    float gain = 1.0f;
};
struct SpatialOutputRoute
{
    int input = 0, output = 0;
    float gain = 1.0f;
    juce::String impulseFile;
    int impulseChannel = 0;
};
struct BrirAssignment
{
    std::string channelId;
    juce::String stereoFile, omniFile;
    int leftChannel = 0, rightChannel = 1, omniChannel = 0;
    double distanceMetres = 1.0;
    // Optional immutable renderer source identity; legacy user imports omit it.
    juce::String stereoSha256;
    // Physical measurement direction; channelId remains the original source/AVR role.
    // Missing in legacy Projects means the named profile's nominal direction.
    bool hasMeasuredDirection = false;
    double azimuthDegrees = 0.0, elevationDegrees = 0.0;
};
inline bool validMeasuredDirection(const BrirAssignment& b) noexcept
{
    return !b.hasMeasuredDirection || (std::isfinite(b.azimuthDegrees) && std::isfinite(b.elevationDegrees)
        && b.azimuthDegrees >= -180 && b.azimuthDegrees <= 180 && b.elevationDegrees >= -90 && b.elevationDegrees <= 90);
}
inline SpatialLayout measuredResponseLayout(SpatialLayout layout,const std::vector<BrirAssignment>& assignments)
{
    for(auto& direction:layout.channels) if(!direction.isLfe)
        for(const auto& entry:assignments) if(entry.channelId==direction.id && entry.hasMeasuredDirection)
        {direction.azimuthDegrees=entry.azimuthDegrees;direction.elevationDegrees=entry.elevationDegrees;direction.distanceMetres=entry.distanceMetres;break;}
    return layout;
}
// Each pose retains the same world-space speaker geometry. Rotation is
// already present in the measured signals, never applied again by the panner.
struct MeasuredYawPose
{
    double yawDegrees=0, targetYawDegrees=0;
    std::vector<BrirAssignment> assignments;
};
struct SpatialConfiguration
{
    static constexpr int schemaVersion = 1;
    // Named helpers avoid MSVC COMDAT collisions between member-initializer
    // lambdas whose generated ordinals differ with translation-unit context.
    static BrirSourcePreparationSettings defaultBrirPreparation()
    {BrirSourcePreparationSettings p;p.bassTargetFile=builtInBassTarget;return p;}
    static acoustic::EtcSettings defaultHeadphoneEtc()
    {acoustic::EtcSettings e;e.strength=1.0;e.limitAttenuation=false;return e;}
    bool enabled = false;
    bool upmixInstalled = false; // Independent installed Input -> BUS1 stage, including Spatializer bypass.
    bool rawBrirPlayback = false; // Missing in legacy presets/archives: retain their original DSP policy.
    bool projectWorkflow = false; // Exclusive Headphone BRIR / Speaker XTC middle stage.
    RendererMode rendererMode = RendererMode::legacy; // Missing: preserve exact legacy playback.
    int brirPlaybackTaps = 131072; // Prefix limit; shorter files retain their original support.
    bool stereoListening=false, directPcmSideSurround=false, customRoutesInitialised=false;
    std::vector<SpatialOutputRoute> customOutputRoutes; // Dormant routes survive device/input reductions.
    bool roleManagedOutputs = false; // Native Apply adopts role routing; old archives retain exact matrices.
    bool fixedRmsGain = false; // Versioned native reference-energy policy, never programme-following AGC.
    bool spatialAutoGain = false; // Explicit opt-in; old raw graphs retain unity gain.
    double spatialGainTrimDb = 0.0;
    double spatialBypassGainDb = 0.0; // Common BUS1 -> BUS2 bypass offset; old sessions retain unity.
    bool rawHeadphoneEqEnabled = false; // Dormant legacy EQ is not silently reactivated.
    PerceptualFieldSettings field; // One authored ear target, independent of output device.
    bool continuousBrir=false; // Opt-in v1 factorized full-sphere bank. Missing preserves exact old renderer.
    // Optional, self-contained learned HRIR model. Selected explicitly; the
    // measured room/late field remains a separate part of the authored recipe.
    juce::String learnedHrtfFile, learnedHrtfSha256;
    bool learnedHrtfEnabled=false;
    bool spatialBypassed=false; // Named PCM only; retain the dormant Spatial recipe, skip all Renderer DSP.
    bool stereoXtc=false; // FL/FR-only input with XTC. Other BED channels and objects do not enter the pair.
    bool stereoXtcTracking=false; // Current-pose virtual H and selected C, one atomic transfer.
    double trackingDistanceMetres=2; // Explicit synthetic range, not recovered room geometry.
    SceneSettings scene; // Common BED/object/LFE ingress and integrated bass allocation.
    HeadphoneRoomSettings headphoneRoom; // Opt-in processed-room audition; never enables physical XTC.
    BrirSourcePreparationSettings brirPreparation = defaultBrirPreparation();
    FilterLatencySettings filterLatency;
    UpmixMode upmixMode = UpmixMode::legacyRouting;
    bool upmixBypassed = false; // Retain prepared active mode while auditioning direct input.
    RenderDestination destination = RenderDestination::speakers;
    bool sharedModel = true;
    bool speakerSharedModel = true; // Remember speaker source while headphones require measured BRIR.
    bool speakerXtcEnabled = true;
    SpatialPostEqSettings postEq;
    LayoutKind virtualLayout = LayoutKind::combined;
    LayoutKind listeningLayout = LayoutKind::surround71;
    std::optional<LayoutKind> secondaryListeningLayout;
    LayoutKind speakerLayout = LayoutKind::stereo;
    ListeningPlan listening;
    int inputCount = 16;
    double earSpacingCm = 17.5;
    double speakerDistanceMetres = 1.0;
    double relativeRegularization = 0.01;
    HeadphoneItdPolicy headphoneItdPolicy = HeadphoneItdPolicy::measuredMean;
    acoustic::EtcSettings headphoneEtc = defaultHeadphoneEtc(); // Explicit opt-in; persisted legacy defaults are off.
    juce::String headphoneEtcTargetCsv=builtInAnechoicTarget; // Versioned built-in or user WAV/CSV specification.
    acoustic::BrirVoicingSettings headphoneVoicing; // Optional offline BRIR processing; legacy default off.
    juce::String headphoneVoicingDonorFile;
    bool headphoneRemovePreOnset = false, headphoneNoiseTail = false; // Opt-in, legacy identity.
    double headphoneGainDb = 0.0; // Explicit common playback gain; never auto-normalised.
    int correctionMode = 0; // 0 off, 3 native MIMO, 4 complete RC MIMO artifact; 1/2 retired source SISO
    juce::String sourceMimoFile, sourceMimoSha256;
    juce::var sourceMimoRecipe; // Authoring only; excluded from audible/cache identities.
    bool sourceMimoSharedReference = false; // Explicit capture provenance; never inferred from filenames.
    double correctionUpperHz = 200.0;
    double fdwCycles = 6.0;
    int bassReplacementMode = 0; // off; explicit policy required
    double bassReplacementHz = 100.0;
    std::vector<MatrixCell> matrix;
    bool pluginInputRoutingExplicit = false; // Legacy presets keep the first-N identity connection.
    std::vector<PluginInputRoute> pluginInputRoutes;
    bool explicitOutputRouting = false; // Missing in old archives: retain their exact routing contract.
    std::vector<SpatialOutputRoute> spatialToVirtual, virtualToHardware;
    std::vector<BrirAssignment> virtualBrirs, speakerBrirs;
    std::vector<MeasuredYawPose> measuredYawPoses;
    juce::String pluginPath, pluginIdentifier, pluginStateBase64;
    int pluginInputChannels = 2, pluginOutputChannels = 16;
};
inline std::vector<SceneSource> spatialBypassSources(const SpatialConfiguration& c)
{
    auto sources=pcmScene(c.inputCount,c.directPcmSideSurround);
    for(size_t i=0;i<sources.size();++i)if(sources[i].kind==SceneSourceKind::bed)sources[i].directPort=(int)i;
    return sources;
}
inline juce::String spatialBypassOutputIdentity(const OutputChannelConfig& o)
{
    if(o.role==OutputRole::headphone)return o.speakerPosition=="HPL"?"FL":o.speakerPosition=="HPR"?"FR":"";
    if(o.role==OutputRole::speaker)return o.speakerPosition;
    return o.role==OutputRole::lfe?juce::String("LFE"):juce::String{};
}
inline bool usesModelledBrir(const SpatialConfiguration& c)noexcept
{return !c.spatialBypassed&&c.continuousBrir&&c.rendererMode==RendererMode::spatial&&!c.stereoListening
    &&(c.destination==RenderDestination::headphones?c.headphoneRoom.mode==0:c.speakerXtcEnabled);}
struct PerceptualFieldPreparationPolicy
{
    PerceptualFieldSettings field;
    DecoderReferenceContext decoderContext=DecoderReferenceContext::inactive;
    juce::String inactiveReason;
};
// Capture the ORIGINAL public configuration, before an internal BRIR adapter
// changes rendererMode/destination. Stored authoring choices are never mutated.
inline PerceptualFieldPreparationPolicy perceptualFieldPreparationPolicy(const SpatialConfiguration& c)
{
    PerceptualFieldPreparationPolicy p;p.field=c.field;
    if(c.field.decoderReference!=1)return p;
    if(!c.field.enabled||(!fieldHasEarly(c.field.mode)&&!fieldHasLate(c.field.mode)))
        p.inactiveReason="Separate room reference is stored; inactive without Early/Late.\n";
    else if(c.spatialBypassed||c.rendererMode!=RendererMode::spatial||c.stereoListening||c.stereoXtc||c.stereoXtcTracking)
        p.inactiveReason="Separate room reference is stored; inactive outside measured Scene rendering.\n";
    else if(c.destination!=RenderDestination::headphones||c.headphoneRoom.mode!=0)
        p.inactiveReason="Separate room reference is stored; inactive for speaker or virtual-XTC playback.\n";
    else if(usesModelledBrir(c)||c.virtualBrirs.empty())
        p.inactiveReason="Separate room reference is stored; inactive for modelled or built-in HRTF rendering.\n";
    else p.decoderContext=DecoderReferenceContext::measuredNonModelledScene;
    return p;
}
inline juce::String expectedDecoderReferenceFingerprint(const SpatialConfiguration& c)
{const auto p=perceptualFieldPreparationPolicy(c);return perceptualDecoderReferenceFingerprint(p.field,p.decoderContext);}
inline bool validatePreparedDecoderReference(const SpatialConfiguration& c,const juce::String& prepared,juce::String& error)
{
    if(c.field.decoderReference!=0&&!validPerceptualField(c.field,true))
    {error="Invalid separate decoder reference recipe.";return false;}
    const auto expected=expectedDecoderReferenceFingerprint(c);
    if(prepared!=expected||(!expected.isEmpty()&&(expected.length()!=64||!expected.containsOnly("0123456789abcdef"))))
    {error="Prepared decoder reference identity is missing, stale or inactive in this playback context.";return false;}
    return true;
}
inline void clearRetiredNativeInputProcessing(SpatialConfiguration& c)
{
    if(c.rendererMode==RendererMode::legacy)return; // Internal research fixtures only.
    c.upmixMode=UpmixMode::routingOnly;c.upmixBypassed=false;
    c.pluginPath.clear();c.pluginIdentifier.clear();c.pluginStateBase64.clear();
    c.pluginInputRoutingExplicit=false;c.pluginInputRoutes.clear();
    c.pluginInputChannels=2;c.pluginOutputChannels=16;
    for(auto& cell:c.matrix){cell.impulseFile.clear();cell.impulseChannel=0;}
}
inline SpatialLayout listeningLayoutFor(const SpatialConfiguration& c)
{
    return c.secondaryListeningLayout
        ? makeLayoutUnion(c.listeningLayout,*c.secondaryListeningLayout)
        : makeLayout(c.listeningLayout);
}
inline bool isUpmixBypassed(const SpatialConfiguration& c) noexcept
{ return c.upmixMode==UpmixMode::bypass || c.upmixBypassed; }
inline bool rendererUsesXtc(const SpatialConfiguration& c) noexcept
{
    return !c.spatialBypassed&&c.destination==RenderDestination::speakers
        && (c.rendererMode==RendererMode::legacy || c.rendererMode==RendererMode::xtcOnly
            || (c.rendererMode==RendererMode::spatial && c.speakerXtcEnabled));
}
inline bool isVirtualStereoXtc(const SpatialConfiguration& c) noexcept
{return c.rendererMode==RendererMode::spatial&&c.stereoListening&&!c.field.enabled
    &&c.destination==RenderDestination::headphones&&c.headphoneRoom.mode==1&&c.headphoneRoom.useSpeakerGenerator;}
inline bool isVirtualXtc(const SpatialConfiguration& c) noexcept
{return c.rendererMode==RendererMode::spatial&&c.destination==RenderDestination::headphones
    &&c.headphoneRoom.mode==1&&c.headphoneRoom.useSpeakerGenerator;}
inline bool usesPreparedHeadphoneRoom(const SpatialConfiguration& c)
{
    return c.rawBrirPlayback&&c.destination==RenderDestination::headphones
        &&(c.headphoneRoom.mode!=0||c.headphoneRoom.decayEnabled||c.brirPreparation.bassEnabled||c.brirPreparation.alignDirectSound||c.brirPreparation.binauralMimo);
}
inline juce::var serialise(const SpatialConfiguration& c)
{
    auto* o=new juce::DynamicObject;
    o->setProperty("version",SpatialConfiguration::schemaVersion);
    o->setProperty("rawBrirPlayback",c.rawBrirPlayback);
    o->setProperty("projectWorkflow",c.projectWorkflow);
    if(c.rendererMode!=RendererMode::legacy)o->setProperty("rendererMode",(int)c.rendererMode);
    o->setProperty("brirPlaybackTaps",c.brirPlaybackTaps);
    o->setProperty("stereoListening",c.stereoListening);
    o->setProperty("directPcmSideSurround",c.directPcmSideSurround);
    o->setProperty("customRoutesInitialised",c.customRoutesInitialised);
    o->setProperty("roleManagedOutputs",c.roleManagedOutputs);
    o->setProperty("fixedRmsGain",c.fixedRmsGain);
    if(c.rendererMode!=RendererMode::legacy)o->setProperty("scene",serialiseScene(c.scene));
    o->setProperty("spatialAutoGain",c.spatialAutoGain);
    o->setProperty("spatialGainTrimDb",c.spatialGainTrimDb);
    o->setProperty("spatialBypassGainDb",c.spatialBypassGainDb);
    o->setProperty("rawHeadphoneEqEnabled",c.rawHeadphoneEqEnabled);
    if(c.continuousBrir)o->setProperty("continuousBrir",true);
    if(c.learnedHrtfEnabled&&c.learnedHrtfFile.isEmpty())return {};
    if(c.learnedHrtfFile.isNotEmpty())
    {
        auto model=juce::var(new juce::DynamicObject());
        model.getDynamicObject()->setProperty("file",c.learnedHrtfFile);
        model.getDynamicObject()->setProperty("sha256",c.learnedHrtfSha256);
        model.getDynamicObject()->setProperty("enabled",c.learnedHrtfEnabled);
        o->setProperty("learnedHrtf",model);
    }
    if(c.spatialBypassed)o->setProperty("spatialBypassed",true);
    if(c.stereoXtc)o->setProperty("stereoXtc",true);
    if(c.stereoXtcTracking)o->setProperty("stereoXtcTracking",true);
    if(c.trackingDistanceMetres!=2)o->setProperty("trackingDistanceMetres",c.trackingDistanceMetres);
    if(c.field.enabled||c.rendererMode!=RendererMode::legacy)o->setProperty("perceptualField",serialisePerceptualField(c.field));
    // Omit the identity default so existing canonical portable Projects keep
    // their exact schema representation and do not acquire an audible policy.
    if(c.headphoneRoom.mode!=0||c.headphoneRoom.decayEnabled||c.headphoneRoom.relativeRegularization!=.01
        ||c.headphoneRoom.designDelayMs!=32||!c.headphoneRoom.automaticDelay||c.headphoneRoom.matchReferenceLevel
        ||c.headphoneRoom.designPreparation!=0||c.headphoneRoom.designWindowMs!=2.5
        ||c.headphoneRoom.physicalReferencePlayback||c.headphoneRoom.useSpeakerGenerator||c.headphoneRoom.generator!=generation::Settings{})
    {
        auto* room=new juce::DynamicObject;
        room->setProperty("mode",c.headphoneRoom.mode);
        room->setProperty("decayEnabled",c.headphoneRoom.decayEnabled);
        room->setProperty("relativeRegularization",c.headphoneRoom.relativeRegularization);
        room->setProperty("designDelayMs",c.headphoneRoom.designDelayMs);
        room->setProperty("automaticDelay",c.headphoneRoom.automaticDelay);
        room->setProperty("matchReferenceLevel",c.headphoneRoom.matchReferenceLevel);
        if(c.headphoneRoom.physicalReferencePlayback)room->setProperty("physicalReferencePlayback",true);
        if(c.headphoneRoom.useSpeakerGenerator||c.headphoneRoom.generator!=generation::Settings{})
        {
            room->setProperty("useSpeakerGenerator",c.headphoneRoom.useSpeakerGenerator);
            room->setProperty("generator",persistence::serialiseGeneratorSettings(c.headphoneRoom.generator));
        }
        if(c.headphoneRoom.designPreparation!=0||c.headphoneRoom.designWindowMs!=2.5)
        {room->setProperty("designPreparation",c.headphoneRoom.designPreparation);room->setProperty("designWindowMs",c.headphoneRoom.designWindowMs);}
        o->setProperty("headphoneRoom",room);
    }
    const auto& prep=c.brirPreparation;
    const auto& timing=c.filterLatency;
    if(usesPreparedHeadphoneRoom(c)||timing.targetPrefixPolicy!=0||timing.mode!=2||timing.brirPrePeakMs!=5||timing.targetPrePeakMs!=20
        ||timing.manualBrirTrimMs!=0||timing.manualTargetTrimMs!=0)
    {
        auto* t=new juce::DynamicObject;
        t->setProperty("targetPrefixPolicy",timing.targetPrefixPolicy);
        t->setProperty("mode",timing.mode);t->setProperty("brirPrePeakMs",timing.brirPrePeakMs);
        t->setProperty("targetPrePeakMs",timing.targetPrePeakMs);t->setProperty("manualBrirTrimMs",timing.manualBrirTrimMs);
        t->setProperty("manualTargetTrimMs",timing.manualTargetTrimMs);o->setProperty("filterLatency",t);
    }
    if(prep.binauralMimo||prep.bassEnabled||prep.alignDirectSound||prep.crossoverLowHz!=180||prep.crossoverHighHz!=360
        ||prep.bassTargetFile.isNotEmpty()||prep.bassTargetChannel!=0)
    {
        auto* p=new juce::DynamicObject;
        p->setProperty("bassEnabled",prep.bassEnabled);
        p->setProperty("alignDirectSound",prep.alignDirectSound);
        if(prep.binauralMimo)p->setProperty("binauralMimo",true);
        p->setProperty("crossoverLowHz",prep.crossoverLowHz);
        p->setProperty("crossoverHighHz",prep.crossoverHighHz);p->setProperty("bassTargetFile",prep.bassTargetFile);
        p->setProperty("bassTargetChannel",prep.bassTargetChannel);o->setProperty("brirPreparation",p);
    }
    if(c.secondaryListeningLayout)o->setProperty("secondaryListeningLayout",(int)*c.secondaryListeningLayout);
    const auto& plan=c.listening;
    if(plan.output!=ListeningPlan::inherited || plan.room || plan.calibrated || plan.preset!=1 || plan.content || plan.immersive || !plan.measuredTail || plan.targetActive() || plan.sendPercent!=100)
    {
        auto* p=new juce::DynamicObject;
        o->setProperty("listeningPlan",juce::var(p));
        p->setProperty("version",1);
        p->setProperty("room",plan.room);
        p->setProperty("preset",plan.preset);
        p->setProperty("output",plan.output);
        p->setProperty("content",plan.content);
        p->setProperty("sendPercent",plan.sendPercent);
        if(plan.targetActive())
        {
            p->setProperty("phoneTarget",plan.phoneTarget);
            p->setProperty("phoneCompareOriginal",plan.phoneCompareOriginal);
            p->setProperty("speakerRepair",plan.speakerRepair);
            p->setProperty("cleanBass",plan.cleanBass);
        }
        p->setProperty("immersive",plan.immersive);
        p->setProperty("measuredTail",plan.measuredTail);
        if(plan.calibrated)
        {
            juce::Array<juce::var> bands;
            for(auto level:plan.omniDb)bands.add(double(level));
            p->setProperty("omniDb",bands);
        }
    }
    o->setProperty("upmixMode",(int)c.upmixMode);
    if(c.upmixBypassed)o->setProperty("upmixBypassed",true);
    o->setProperty("upmixInstalled",c.upmixInstalled);
    o->setProperty("enabled",c.enabled);o->setProperty("destination",(int)c.destination);o->setProperty("sharedModel",c.sharedModel);
    o->setProperty("speakerSharedModel",c.destination==RenderDestination::speakers?c.sharedModel:c.speakerSharedModel);
    o->setProperty("virtualLayout",(int)c.virtualLayout);o->setProperty("listeningLayout",(int)c.listeningLayout);o->setProperty("speakerLayout",(int)c.speakerLayout);
    o->setProperty("inputCount",c.inputCount);o->setProperty("earSpacingCm",c.earSpacingCm);o->setProperty("speakerDistanceMetres",c.speakerDistanceMetres);o->setProperty("relativeRegularization",c.relativeRegularization);
    o->setProperty("headphoneGainDb",c.headphoneGainDb);
    o->setProperty("headphoneItdPolicy",(int)c.headphoneItdPolicy);
    o->setProperty("headphoneRemovePreOnset",c.headphoneRemovePreOnset);
    o->setProperty("headphoneNoiseTail",c.headphoneNoiseTail);
    auto* etc=new juce::DynamicObject;
    etc->setProperty("enabled",c.headphoneEtc.enabled);etc->setProperty("strength",c.headphoneEtc.strength);
    etc->setProperty("protectMs",c.headphoneEtc.protectMs);etc->setProperty("transitionMs",c.headphoneEtc.transitionMs);
    etc->setProperty("limitAttenuation",c.headphoneEtc.limitAttenuation);etc->setProperty("maximumCutDb",c.headphoneEtc.maximumCutDb);etc->setProperty("targetCsv",c.headphoneEtcTargetCsv);
    o->setProperty("headphoneEtc",etc);
    auto* voice=new juce::DynamicObject;const auto& vs=c.headphoneVoicing;
    voice->setProperty("mode",vs.mode);voice->setProperty("directMinimumPhase",vs.directMinimumPhase);
    voice->setProperty("bassHz",vs.bassHz);voice->setProperty("directWindowMs",vs.directWindowMs);
    voice->setProperty("bassGainDb",vs.bassGainDb);voice->setProperty("ambienceGainDb",vs.ambienceGainDb);
    voice->setProperty("decayMs",vs.decayMs);voice->setProperty("donorFile",c.headphoneVoicingDonorFile);
    o->setProperty("headphoneVoicing",voice);
    o->setProperty("speakerXtcEnabled",c.speakerXtcEnabled);
    o->setProperty("postEq",serialisePostEq(c.postEq));
    if(c.sourceMimoRecipe.isObject())o->setProperty("sourceMimoRecipe",c.sourceMimoRecipe);
    o->setProperty("sourceMimoSharedReference",c.sourceMimoSharedReference);
    o->setProperty("sourceMimoFile",c.sourceMimoFile);o->setProperty("sourceMimoSha256",c.sourceMimoSha256);
    o->setProperty("correctionMode",c.correctionMode);o->setProperty("correctionUpperHz",c.correctionUpperHz);o->setProperty("fdwCycles",c.fdwCycles);o->setProperty("bassReplacementMode",c.bassReplacementMode);o->setProperty("bassReplacementHz",c.bassReplacementHz);
    o->setProperty("pluginPath",c.pluginPath);o->setProperty("pluginIdentifier",c.pluginIdentifier);o->setProperty("pluginStateBase64",c.pluginStateBase64);o->setProperty("pluginInputChannels",c.pluginInputChannels);o->setProperty("pluginOutputChannels",c.pluginOutputChannels);
    o->setProperty("pluginInputRoutingExplicit",c.pluginInputRoutingExplicit);
    juce::Array<juce::var> inputRoutes;
    for(const auto& route:c.pluginInputRoutes){auto* x=new juce::DynamicObject;x->setProperty("input",route.input);x->setProperty("output",route.output);x->setProperty("gain",route.gain);inputRoutes.add(x);}
    o->setProperty("pluginInputRoutes",inputRoutes);
    o->setProperty("explicitOutputRouting",c.explicitOutputRouting);
    auto outputRoutes=[](const std::vector<SpatialOutputRoute>& entries)
    {
        juce::Array<juce::var> routes;
        for(const auto& route:entries)
        {
            auto* x=new juce::DynamicObject;
            x->setProperty("input",route.input);x->setProperty("output",route.output);
            x->setProperty("gain",route.gain);
            if(route.impulseFile.isNotEmpty())
            { x->setProperty("file",route.impulseFile);x->setProperty("channel",route.impulseChannel); }
            routes.add(x);
        }
        return routes;
    };
    o->setProperty("spatialToVirtual",outputRoutes(c.spatialToVirtual));
    o->setProperty("virtualToHardware",outputRoutes(c.virtualToHardware));
    o->setProperty("customOutputRoutes",outputRoutes(c.customOutputRoutes));
    juce::Array<juce::var> cells;
    for(const auto& cell:c.matrix){auto* x=new juce::DynamicObject;x->setProperty("input",cell.input);x->setProperty("destination",juce::String(cell.destinationId));x->setProperty("gain",cell.gain);x->setProperty("file",cell.impulseFile);x->setProperty("channel",cell.impulseChannel);cells.add(x);}o->setProperty("matrix",cells);
    auto brirs=[](const auto& entries){juce::Array<juce::var>a;for(const auto& b:entries){auto* x=new juce::DynamicObject;x->setProperty("id",juce::String(b.channelId));x->setProperty("stereoFile",b.stereoFile);x->setProperty("omniFile",b.omniFile);x->setProperty("left",b.leftChannel);x->setProperty("right",b.rightChannel);x->setProperty("omni",b.omniChannel);x->setProperty("distance",b.distanceMetres);if(b.stereoSha256.isNotEmpty())x->setProperty("stereoSha256",b.stereoSha256);if(b.hasMeasuredDirection){x->setProperty("azimuthDegrees",b.azimuthDegrees);x->setProperty("elevationDegrees",b.elevationDegrees);}a.add(x);}return a;};
    if(!c.measuredYawPoses.empty())
    {
        juce::Array<juce::var> poses;
        for(const auto& p:c.measuredYawPoses)
        {
            auto* x=new juce::DynamicObject;
            x->setProperty("yawDegrees",p.yawDegrees);
            x->setProperty("targetYawDegrees",p.targetYawDegrees);
            x->setProperty("assignments",brirs(p.assignments));
            poses.add(x);
        }
        o->setProperty("measuredYawPoses",poses);
    }
    o->setProperty("virtualBrirs",brirs(c.virtualBrirs));o->setProperty("speakerBrirs",brirs(c.speakerBrirs));return o;
}
inline bool deserialise(const juce::var& v,SpatialConfiguration& result,juce::String& error)
{
    if(!v.isObject()||(int)v["version"]!=1){error="Unsupported spatial configuration version.";return false;}
    SpatialConfiguration c;
    c.filterLatency.targetPrefixPolicy=0; // Missing legacy field must retain the previous audible policy.
    if(v.hasProperty("perceptualField") && !deserialisePerceptualField(v["perceptualField"],c.field,error))return false;
    if(v.hasProperty("scene") && !deserialiseScene(v["scene"],c.scene,error))return false;
    // Missing legacy source fields keep the historical analytic/file defaults.
    c.brirPreparation=BrirSourcePreparationSettings{};c.brirPreparation.alignDirectSound=false;c.headphoneEtcTargetCsv.clear();
    if(v.hasProperty("explicitOutputRouting")&&!v["explicitOutputRouting"].isBool())
    {error="Invalid explicit output routing switch.";return false;}
    c.explicitOutputRouting=v.hasProperty("explicitOutputRouting")&&(bool)v["explicitOutputRouting"];
    auto parseOutputRoutes=[&](const char* key,int outputs,std::vector<SpatialOutputRoute>& target)
    {
        if(!v.hasProperty(key))
        {
            if(!c.explicitOutputRouting)return true;
            error="Missing output routing matrix: "+juce::String(key);return false;
        }
        const auto* routes=v[key].getArray();
        if(!routes||routes->size()>outputRoutingWidth*outputs)
        {error="Invalid output routing matrix: "+juce::String(key);return false;}
        std::array<bool,outputRoutingWidth*32> seen{};
        for(const auto& x:*routes)
        {
            if(!x.isObject()||!x.hasProperty("input")||!x.hasProperty("output")||!x.hasProperty("gain"))
            {error="Incomplete output route: "+juce::String(key);return false;}
            const auto input=x["input"],output=x["output"],gain=x["gain"];
            if((!input.isInt()&&!input.isInt64())||(!output.isInt()&&!output.isInt64())
                ||(!gain.isInt()&&!gain.isInt64()&&!gain.isDouble()))
            {error="Invalid output route value type: "+juce::String(key);return false;}
            const auto in=(juce::int64)input,out=(juce::int64)output;
            const double level=(double)gain;
            if(in<0||in>=outputRoutingWidth||out<0||out>=outputs
                ||!std::isfinite(level)||std::abs(level)>4.0)
            {error="Output route is outside its supported range: "+juce::String(key);return false;}
            const auto file=x.hasProperty("file")?x["file"]:juce::var();
            const auto channel=x.hasProperty("channel")?x["channel"]:juce::var(0);
            if((!file.isVoid()&&!file.isString())||(!channel.isInt()&&!channel.isInt64())
                ||(juce::int64)channel<0||(juce::int64)channel>63
                ||file.toString().length()>32768)
            {error="Invalid output route FIR assignment: "+juce::String(key);return false;}
            const auto index=(size_t)(out*outputRoutingWidth+in);
            if(seen[index]){error="Duplicate output route: "+juce::String(key);return false;}
            seen[index]=true;target.push_back({(int)in,(int)out,(float)level,file.toString(),(int)channel});
        }
        return true;
    };
    if(!parseOutputRoutes("spatialToVirtual",outputRoutingWidth,c.spatialToVirtual)
        ||!parseOutputRoutes("virtualToHardware",32,c.virtualToHardware))return false;
    if(v.hasProperty("customOutputRoutes")&&!parseOutputRoutes("customOutputRoutes",32,c.customOutputRoutes))return false;
    if(v.hasProperty("rawBrirPlayback")&&!v["rawBrirPlayback"].isBool())
    {error="Invalid raw BRIR playback mode.";return false;}
    c.rawBrirPlayback=v.hasProperty("rawBrirPlayback")&&(bool)v["rawBrirPlayback"];
    if(v.hasProperty("projectWorkflow")&&!v["projectWorkflow"].isBool())
    {error="Invalid Project workflow flag.";return false;}
    c.projectWorkflow=v.hasProperty("projectWorkflow")&&(bool)v["projectWorkflow"];
    if(v.hasProperty("rendererMode"))
    {
        const auto value=v["rendererMode"];
        if(!value.isInt() || (int)value<0 || (int)value>2)
        {error="Invalid Renderer mode.";return false;}
        c.rendererMode=(RendererMode)(int)value;
    }
    for(const char* key:{"stereoXtcTracking","stereoXtc","spatialBypassed","continuousBrir","spatialAutoGain","rawHeadphoneEqEnabled","roleManagedOutputs","fixedRmsGain","stereoListening","directPcmSideSurround","customRoutesInitialised"})
        if(v.hasProperty(key)&&!v[key].isBool()){error="Invalid Spatializer gain/EQ switch.";return false;}
    c.stereoListening=v.hasProperty("stereoListening")&&(bool)v["stereoListening"];
    c.directPcmSideSurround=v.hasProperty("directPcmSideSurround")&&(bool)v["directPcmSideSurround"];
    c.customRoutesInitialised=v.hasProperty("customRoutesInitialised")&&(bool)v["customRoutesInitialised"];
    c.roleManagedOutputs=v.hasProperty("roleManagedOutputs")&&(bool)v["roleManagedOutputs"];
    c.fixedRmsGain=v.hasProperty("fixedRmsGain")&&(bool)v["fixedRmsGain"];
    c.spatialAutoGain=v.hasProperty("spatialAutoGain")&&(bool)v["spatialAutoGain"];
    c.rawHeadphoneEqEnabled=v.hasProperty("rawHeadphoneEqEnabled")&&(bool)v["rawHeadphoneEqEnabled"];
    c.continuousBrir=v.hasProperty("continuousBrir")&&(bool)v["continuousBrir"];
    if(v.hasProperty("learnedHrtf"))
    {
        const auto model=v["learnedHrtf"];
        if(!model.isObject()||!model["file"].isString()||model["file"].toString().isEmpty()
            ||!model["sha256"].isString()||model["sha256"].toString().length()!=64
            ||!model["sha256"].toString().containsOnly("0123456789abcdef")||!model["enabled"].isBool())
        {error="Invalid learned HRTF model reference.";return false;}
        c.learnedHrtfFile=model["file"].toString();c.learnedHrtfSha256=model["sha256"].toString();
        c.learnedHrtfEnabled=(bool)model["enabled"];
    }
    c.spatialBypassed=v.hasProperty("spatialBypassed")&&(bool)v["spatialBypassed"];
    c.stereoXtc=v.hasProperty("stereoXtc")&&(bool)v["stereoXtc"];
    c.stereoXtcTracking=v.hasProperty("stereoXtcTracking")&&(bool)v["stereoXtcTracking"];
    if(v.hasProperty("trackingDistanceMetres"))
    {const auto d=v["trackingDistanceMetres"];if(!(d.isDouble()||d.isInt()||d.isInt64())||!std::isfinite((double)d)||(double)d<1.5||(double)d>3){error="Tracked source range must be 1.5..3 m.";return false;}c.trackingDistanceMetres=(double)d;}
    if(c.spatialBypassed&&c.rendererMode==RendererMode::legacy){error="Spatial bypass requires a native Renderer.";return false;}
    if(v.hasProperty("headphoneRoom"))
    {
        const auto room=v["headphoneRoom"];
        if(!room.isObject()||(!room["mode"].isInt()&&!room["mode"].isInt64())
            ||(juce::int64)room["mode"]<0||(juce::int64)room["mode"]>2
            ||!room["decayEnabled"].isBool()
            ||(!room["relativeRegularization"].isDouble()&&!room["relativeRegularization"].isInt()&&!room["relativeRegularization"].isInt64())
            ||!std::isfinite((double)room["relativeRegularization"])
            ||(double)room["relativeRegularization"]<1e-8||(double)room["relativeRegularization"]>1.0)
        {error="Invalid headphone room simulation settings.";return false;}
        c.headphoneRoom.mode=(int)room["mode"];
        c.headphoneRoom.decayEnabled=(bool)room["decayEnabled"];
        c.headphoneRoom.relativeRegularization=(double)room["relativeRegularization"];
        if(room.hasProperty("designDelayMs"))
        {
            const auto d=room["designDelayMs"];
            if((!d.isInt()&&!d.isInt64()&&!d.isDouble())||!std::isfinite((double)d)||(double)d<0||(double)d>64)
            {error="Room modelling delay must be 0..64 ms.";return false;}
            c.headphoneRoom.designDelayMs=(double)d;
        }
        for(const char* key:{"automaticDelay","matchReferenceLevel","physicalReferencePlayback"})
            if(room.hasProperty(key)&&!room[key].isBool())
            {error="Invalid room delay/reference switch.";return false;}
        if(room.hasProperty("automaticDelay"))c.headphoneRoom.automaticDelay=(bool)room["automaticDelay"];
        if(room.hasProperty("matchReferenceLevel"))c.headphoneRoom.matchReferenceLevel=(bool)room["matchReferenceLevel"];
        if(room.hasProperty("physicalReferencePlayback"))c.headphoneRoom.physicalReferencePlayback=(bool)room["physicalReferencePlayback"];
        if(room.hasProperty("useSpeakerGenerator"))
        {
            if(!room["useSpeakerGenerator"].isBool() || !room.hasProperty("generator"))
            {error="Invalid headphone XTC solver selection.";return false;}
            c.headphoneRoom.useSpeakerGenerator=(bool)room["useSpeakerGenerator"];
        }
        if(room.hasProperty("generator")&&!persistence::deserialiseGeneratorSettings(room["generator"],c.headphoneRoom.generator))
        {error="Invalid headphone XTC generator settings.";return false;}
        if(room.hasProperty("designPreparation"))
        {
            if(!room["designPreparation"].isInt()||(!room["designWindowMs"].isDouble()&&!room["designWindowMs"].isInt()))
            {error="Invalid virtual XTC direct extraction.";return false;}
            c.headphoneRoom.designPreparation=(int)room["designPreparation"];c.headphoneRoom.designWindowMs=(double)room["designWindowMs"];
        }
        if(c.headphoneRoom.physicalReferencePlayback
            &&(!c.headphoneRoom.useSpeakerGenerator||(c.headphoneRoom.mode!=0&&c.headphoneRoom.mode!=1)))
        {error="Headphone generator-reference playback requires the selected Speaker generator in retained or stereo mode.";return false;}
        if(c.headphoneRoom.generator.positionRange!=generation::PositionRange::point||c.headphoneRoom.generator.positionPenalty)
        {error="Headphone XTC supports a single measured FL/FR position.";return false;}
        if(!validHeadphoneRoomSettings(c.headphoneRoom))
        {error="Invalid headphone XTC mode, generator, regularization, design window or modelling delay.";return false;}
    }
    if(v.hasProperty("filterLatency"))
    {
        const auto t=v["filterLatency"];auto& timing=c.filterLatency;
        if(t.hasProperty("targetPrefixPolicy"))
        {
            if((!t["targetPrefixPolicy"].isInt()&&!t["targetPrefixPolicy"].isInt64())
                ||(juce::int64)t["targetPrefixPolicy"]<0||(juce::int64)t["targetPrefixPolicy"]>1)
            {error="Invalid bass response prefix policy.";return false;}
            timing.targetPrefixPolicy=(int)t["targetPrefixPolicy"];
        }
        if(!t.isObject()||(!t["mode"].isInt()&&!t["mode"].isInt64())||(juce::int64)t["mode"]<0||(juce::int64)t["mode"]>3)
        {error="Invalid filter latency mode.";return false;}
        for(const char* key:{"brirPrePeakMs","targetPrePeakMs","manualBrirTrimMs","manualTargetTrimMs"})
            if((!t[key].isInt()&&!t[key].isInt64()&&!t[key].isDouble())||!std::isfinite((double)t[key]))
            {error="Invalid filter latency value.";return false;}
        timing.mode=(int)t["mode"];timing.brirPrePeakMs=(double)t["brirPrePeakMs"];
        timing.targetPrePeakMs=(double)t["targetPrePeakMs"];timing.manualBrirTrimMs=(double)t["manualBrirTrimMs"];
        timing.manualTargetTrimMs=(double)t["manualTargetTrimMs"];
        if(!validFilterLatencySettings(timing)){error="Filter latency values exceed supported bounds.";return false;}
    }
    if(v.hasProperty("brirPreparation"))
    {
        const auto p=v["brirPreparation"];auto& prep=c.brirPreparation;
        if(p.hasProperty("systemEqEnabled")&&(bool)p["systemEqEnabled"]){error="The retired ORIR system PEQ recipe must be replaced with source ORIR direct-response correction.";return false;}
        if(!p.isObject()||!p["bassEnabled"].isBool()
            ||(p.hasProperty("binauralMimo")&&!p["binauralMimo"].isBool())
            ||(p.hasProperty("alignDirectSound")&&!p["alignDirectSound"].isBool())
            ||(!p["bassTargetChannel"].isInt()&&!p["bassTargetChannel"].isInt64())||!p["bassTargetFile"].isString()
            ||(juce::int64)p["bassTargetChannel"]<0||(juce::int64)p["bassTargetChannel"]>=1024)
        {error="Invalid BRIR source preparation settings.";return false;}
        for(const char* key:{"crossoverLowHz","crossoverHighHz"})
            if((!p[key].isInt()&&!p[key].isInt64()&&!p[key].isDouble())||!std::isfinite((double)p[key]))
            {error="Invalid BRIR preparation number.";return false;}
        prep.bassEnabled=(bool)p["bassEnabled"];
        prep.binauralMimo=p.hasProperty("binauralMimo")&&(bool)p["binauralMimo"];
        prep.alignDirectSound=p.hasProperty("alignDirectSound")&&(bool)p["alignDirectSound"];
        prep.crossoverLowHz=(double)p["crossoverLowHz"];
        prep.crossoverHighHz=(double)p["crossoverHighHz"];prep.bassTargetFile=p["bassTargetFile"].toString();
        prep.bassTargetChannel=(int)p["bassTargetChannel"];
        if(!validBrirSourcePreparationSettings(prep))
        {error="BRIR preparation settings are outside supported bounds.";return false;}
    }
    if(v.hasProperty("spatialGainTrimDb"))
    {
        const auto trim=v["spatialGainTrimDb"];
        if((!trim.isDouble()&&!trim.isInt()&&!trim.isInt64())||!std::isfinite((double)trim)
            ||(double)trim< -24.0||(double)trim>24.0)
        {error="Spatializer manual trim must be -24 to +24 dB.";return false;}
        c.spatialGainTrimDb=(double)trim;
    }
    if(v.hasProperty("spatialBypassGainDb"))
    {
        const auto gain=v["spatialBypassGainDb"];
        if((!gain.isDouble()&&!gain.isInt()&&!gain.isInt64())||!std::isfinite((double)gain)
            ||(double)gain< -24.0||(double)gain>12.0)
        {error="Bypass gain offset must be -24 to +12 dB.";return false;}
        c.spatialBypassGainDb=(double)gain;
    }
    if(v.hasProperty("brirPlaybackTaps"))
    {
        const auto taps=v["brirPlaybackTaps"];
        if((!taps.isInt()&&!taps.isInt64())||!validBrirPlaybackTaps((juce::int64)taps))
        {error="Invalid BRIR playback length.";return false;}
        c.brirPlaybackTaps=(int)taps;
    }
    if(v.hasProperty("secondaryListeningLayout"))
    {
        const auto secondary=v["secondaryListeningLayout"];
        if((!secondary.isInt()&&!secondary.isInt64())
            ||(juce::int64)secondary<0||(juce::int64)secondary>(int)LayoutKind::monoRight)
        {error="Invalid second listening layout.";return false;}
        c.secondaryListeningLayout=(LayoutKind)(int)secondary;
    }
    if(v.hasProperty("upmixBypassed")&&!v["upmixBypassed"].isBool())
    {error="Invalid Upmix bypass switch.";return false;}
    c.upmixBypassed=v.hasProperty("upmixBypassed")&&(bool)v["upmixBypassed"];
    c.listening={};
    if(v.hasProperty("listeningPlan"))
    {
        const auto p=v["listeningPlan"];
        auto& plan=c.listening;
        plan.room=(int)p["room"];
        plan.preset=(int)p.getProperty("preset",1);
        plan.output=(int)p["output"];
        plan.content=(int)p["content"];
        plan.phoneTarget=(int)p.getProperty("phoneTarget",0);
        plan.phoneCompareOriginal=(bool)p.getProperty("phoneCompareOriginal",false);
        plan.speakerRepair=(bool)p.getProperty("speakerRepair",false);
        plan.cleanBass=(bool)p.getProperty("cleanBass",false);
        plan.sendPercent=(int)p.getProperty("sendPercent",100);
        plan.immersive=(bool)p["immersive"];
        plan.measuredTail=(bool)p.getProperty("measuredTail",true);
        if(p.hasProperty("omniDb"))
        {
            const auto bands=p["omniDb"];
            if(bands.size()!=7){error="Expected seven Omni bands.";return false;}
            for(int i=0;i<7;++i)plan.omniDb[(size_t)i]=(float)bands[i];
            plan.calibrated=true;
        }
        if((int)p["version"]!=1||!plan.valid()){error="Invalid listening plan.";return false;}
    }
    c.upmixMode=v.hasProperty("upmixMode")?(UpmixMode)(int)v["upmixMode"]:UpmixMode::legacyRouting;
    if(v.hasProperty("upmixInstalled")&&!v["upmixInstalled"].isBool())
    {error="Invalid installed Upmix state.";return false;}
    c.upmixInstalled=v.hasProperty("upmixInstalled")&&(bool)v["upmixInstalled"];
    if((int)c.upmixMode<0||(int)c.upmixMode>3){error="Invalid Upmix mode.";return false;}
    c.enabled=(bool)v["enabled"];c.destination=(RenderDestination)(int)v["destination"];c.sharedModel=(bool)v["sharedModel"];
    c.speakerSharedModel=v.hasProperty("speakerSharedModel")?(bool)v["speakerSharedModel"]:c.sharedModel;
    if(c.destination==RenderDestination::speakers)c.speakerSharedModel=c.sharedModel;
    c.virtualLayout=(LayoutKind)(int)v["virtualLayout"];c.listeningLayout=(LayoutKind)(int)v["listeningLayout"];c.speakerLayout=(LayoutKind)(int)v["speakerLayout"];
    c.inputCount=(int)v["inputCount"];c.earSpacingCm=(double)v["earSpacingCm"];c.speakerDistanceMetres=(double)v["speakerDistanceMetres"];c.relativeRegularization=(double)v["relativeRegularization"];
    if(!validateScene(c.scene,c.inputCount,error))return false;
    c.headphoneItdPolicy=v.hasProperty("headphoneItdPolicy")?(HeadphoneItdPolicy)(int)v["headphoneItdPolicy"]:HeadphoneItdPolicy::measuredMean;
    c.headphoneRemovePreOnset=v.hasProperty("headphoneRemovePreOnset")?(bool)v["headphoneRemovePreOnset"]:false;
    c.headphoneNoiseTail=v.hasProperty("headphoneNoiseTail")?(bool)v["headphoneNoiseTail"]:false;
    if(v.hasProperty("headphoneEtc"))
    {
        const auto e=v["headphoneEtc"];if(!e.isObject()){error="Invalid headphone ETC settings.";return false;}
        c.headphoneEtc.enabled=(bool)e["enabled"];c.headphoneEtc.strength=(double)e["strength"];
        c.headphoneEtc.protectMs=(double)e["protectMs"];c.headphoneEtc.transitionMs=(double)e["transitionMs"];
        if(e.hasProperty("limitAttenuation")&&!e["limitAttenuation"].isBool()){error="Invalid ETC attenuation limit policy.";return false;}
        c.headphoneEtc.limitAttenuation=e.hasProperty("limitAttenuation")?(bool)e["limitAttenuation"]:true; // Preserve legacy capped recipes.
        c.headphoneEtc.maximumCutDb=(double)e["maximumCutDb"];c.headphoneEtcTargetCsv=e["targetCsv"].toString();
    }
    if(v.hasProperty("headphoneVoicing"))
    {
        const auto a=v["headphoneVoicing"];auto& s=c.headphoneVoicing;
        if(!a.isObject()){error="Invalid BRIR voicing settings.";return false;}
        for(const char* key:{"mode","directMinimumPhase","bassHz","directWindowMs","bassGainDb","ambienceGainDb","decayMs"})
            if(!a.hasProperty(key)){error="Incomplete BRIR voicing settings.";return false;}
        if(!a["mode"].isInt()&&!a["mode"].isInt64()){error="BRIR voicing profile must be an integer.";return false;}
        s.mode=(int)a["mode"];s.directMinimumPhase=(bool)a["directMinimumPhase"];s.bassHz=(double)a["bassHz"];
        s.directWindowMs=(double)a["directWindowMs"];s.bassGainDb=(double)a["bassGainDb"];
        s.ambienceGainDb=(double)a["ambienceGainDb"];s.decayMs=(double)a["decayMs"];
        c.headphoneVoicingDonorFile=a["donorFile"].toString();std::string why;
        if(!acoustic::validBrirVoicingSettings(s,why)||c.headphoneVoicingDonorFile.length()>32768)
        {error="Invalid BRIR voicing settings: "+juce::String(why);return false;}
    }
    c.headphoneGainDb=v.hasProperty("headphoneGainDb")?(double)v["headphoneGainDb"]:0.0;
    c.speakerXtcEnabled=v.hasProperty("speakerXtcEnabled")?(bool)v["speakerXtcEnabled"]:true;
    if(!deserialisePostEq(v["postEq"],c.postEq,error))return false;
    if(v.hasProperty("sourceMimoSharedReference")&&!v["sourceMimoSharedReference"].isBool())
    {error="Invalid source MIMO capture-reference declaration.";return false;}
    if(v.hasProperty("sourceMimoFile")&&(!v["sourceMimoFile"].isString()||!v["sourceMimoSha256"].isString())){error="Invalid source MIMO asset identity.";return false;}
    if(v.hasProperty("sourceMimoRecipe")&&!v["sourceMimoRecipe"].isObject()){error="Invalid MIMO design recipe.";return false;}
    c.sourceMimoRecipe=v["sourceMimoRecipe"];
    c.sourceMimoFile=v["sourceMimoFile"].toString();c.sourceMimoSha256=v["sourceMimoSha256"].toString();
    if(c.sourceMimoFile.isNotEmpty()&&(c.sourceMimoSha256.length()!=64||c.sourceMimoSha256.containsOnly("0123456789abcdef")==false)){error="Missing source MIMO SHA256.";return false;}
    if(c.sourceMimoFile.isEmpty()&&c.sourceMimoSha256.isNotEmpty()){error="Source MIMO hash without an asset.";return false;}
    c.sourceMimoSharedReference=v.hasProperty("sourceMimoSharedReference")?(bool)v["sourceMimoSharedReference"]:false;
    c.correctionMode=(int)v["correctionMode"];c.correctionUpperHz=(double)v["correctionUpperHz"];c.fdwCycles=(double)v["fdwCycles"];c.bassReplacementMode=(int)v["bassReplacementMode"];c.bassReplacementHz=(double)v["bassReplacementHz"];
    c.pluginPath=v["pluginPath"].toString();c.pluginIdentifier=v["pluginIdentifier"].toString();c.pluginStateBase64=v["pluginStateBase64"].toString();c.pluginInputChannels=(int)v["pluginInputChannels"];c.pluginOutputChannels=(int)v["pluginOutputChannels"];
    auto within=[](double x,double lo,double hi){return std::isfinite(x)&&x>=lo&&x<=hi;};
    if(!validHeadphoneItdPolicy(c.headphoneItdPolicy)||(int)c.destination<0||(int)c.destination>1||c.inputCount<1||c.inputCount>16
        ||!validLayoutKind(c.virtualLayout)||!validLayoutKind(c.listeningLayout)||!validLayoutKind(c.speakerLayout)
        ||!within(c.earSpacingCm,8,30)||!within(c.speakerDistanceMetres,.4,7)||!within(c.relativeRegularization,.0001,1)
        ||!within(c.headphoneGainDb,-60,72)
        ||!within(c.headphoneEtc.strength,0,1)||!within(c.headphoneEtc.protectMs,1,80)
        ||!within(c.headphoneEtc.transitionMs,1,100)||!within(c.headphoneEtc.maximumCutDb,0,60)
        ||c.headphoneEtcTargetCsv.length()>32768
        ||c.correctionMode<0||c.correctionMode>4||!within(c.correctionUpperHz,20,20000)||!within(c.fdwCycles,2,24)
        ||c.bassReplacementMode<0||c.bassReplacementMode>2||!within(c.bassReplacementHz,20,500)
        ||c.pluginInputChannels<1||c.pluginInputChannels>32||c.pluginOutputChannels<1||c.pluginOutputChannels>32)
    {error="Invalid spatial configuration parameters.";return false;}
    if(c.field.enabled&&(!c.rawBrirPlayback||!c.projectWorkflow))
    {error="The common field requires the explicit Scene/output-adapter workflow.";return false;}
    if(c.stereoXtc&&(c.inputCount<2||!c.stereoListening||c.field.enabled
        ||(c.destination==RenderDestination::headphones?!isVirtualStereoXtc(c):c.rendererMode!=RendererMode::xtcOnly)))
    {error="Stereo XTC requires the explicit FL/FR presentation and an XTC output adapter.";return false;}
    if(c.stereoXtcTracking&&(!c.stereoXtc||c.destination!=RenderDestination::headphones))
    {error="Pose-adaptive XTC is a headphone Stereo XTC policy.";return false;}
    if(c.rendererMode!=RendererMode::legacy
        && (!c.rawBrirPlayback || !c.projectWorkflow
            || c.upmixMode!=UpmixMode::routingOnly || c.upmixBypassed
            || (c.rendererMode==RendererMode::xtcOnly && c.destination!=RenderDestination::speakers)
            || (c.rendererMode!=RendererMode::spatial && c.field.enabled)))
    {error="Renderer mode has inconsistent input or output processing.";return false;}
    // Older VST graphs passed every available source to the plugin irrespective of inputCount.
    if(!v.hasProperty("pluginInputRoutingExplicit") && c.pluginPath.isNotEmpty())
        c.inputCount=std::max(c.inputCount,std::min(16,c.pluginInputChannels));
    c.pluginInputRoutingExplicit=v.hasProperty("pluginInputRoutingExplicit")&&(bool)v["pluginInputRoutingExplicit"];
    if(v.hasProperty("pluginInputRoutes"))
    {
        const auto* routes=v["pluginInputRoutes"].getArray();
        if(!routes||routes->size()>512){error="Invalid VST input routes.";return false;}
        std::vector<std::pair<int,int>> seenRoutes;
        for(const auto& x:*routes)
        {
            if(!x.isObject()||!x.hasProperty("input")||!x.hasProperty("output")||!x.hasProperty("gain")){error="Incomplete VST input route.";return false;}
            PluginInputRoute r{(int)x["input"],(int)x["output"],(float)x["gain"]};const auto key=std::make_pair(r.input,r.output);
            if(r.input<0||r.input>=16||r.output<0||r.output>=32||!within(r.gain,-4,4)||std::find(seenRoutes.begin(),seenRoutes.end(),key)!=seenRoutes.end()){error="Invalid or duplicate VST input route.";return false;}
            seenRoutes.push_back(key);c.pluginInputRoutes.push_back(r);
        }
    }
    else if(c.pluginInputRoutingExplicit){error="Missing VST input routes.";return false;}
    const auto layout=channelCatalogue();std::vector<std::pair<int,std::string>>seen;
    const auto* cells=v["matrix"].getArray();if(!cells||cells->size()>1024){error="Invalid Upmix matrix.";return false;}
    for(const auto&x:*cells){MatrixCell cell;cell.input=(int)x["input"];cell.destinationId=x["destination"].toString().toStdString();cell.gain=(float)x["gain"];cell.impulseFile=x["file"].toString();cell.impulseChannel=(int)x["channel"];
        const auto id=std::make_pair(cell.input,cell.destinationId);
        if(cell.input<0||cell.input>=32||findChannel(layout,cell.destinationId)<0||!within(cell.gain,-4,4)||cell.impulseChannel<0||cell.impulseChannel>=1024||std::find(seen.begin(),seen.end(),id)!=seen.end()){error="Invalid or duplicate Upmix cell.";return false;}
        seen.push_back(id);c.matrix.push_back(std::move(cell));}
    auto parseBrirs=[&](const juce::var& entries,auto& target){const auto*a=entries.getArray();if(!a||a->size()>32)return false;std::vector<std::string>ids;for(const auto&x:*a){BrirAssignment b;b.channelId=x["id"].toString().toStdString();b.stereoFile=x["stereoFile"].toString();b.omniFile=x["omniFile"].toString();b.leftChannel=(int)x["left"];b.rightChannel=(int)x["right"];b.omniChannel=(int)x["omni"];b.distanceMetres=(double)x["distance"];
        if(x.hasProperty("azimuthDegrees")||x.hasProperty("elevationDegrees")){const auto az=x["azimuthDegrees"],el=x["elevationDegrees"];if(!(az.isInt()||az.isInt64()||az.isDouble())||!(el.isInt()||el.isInt64()||el.isDouble()))return false;b.hasMeasuredDirection=true;b.azimuthDegrees=(double)az;b.elevationDegrees=(double)el;if(!validMeasuredDirection(b))return false;}
        if(x.hasProperty("stereoSha256")){b.stereoSha256=x["stereoSha256"].toString();if(!x["stereoSha256"].isString()||b.stereoSha256.length()!=64||!b.stereoSha256.containsOnly("0123456789abcdef"))return false;}
        if(b.channelId.empty()||std::find(ids.begin(),ids.end(),b.channelId)!=ids.end()||b.leftChannel<0||b.rightChannel<0||b.leftChannel==b.rightChannel||b.leftChannel>1023||b.rightChannel>1023||b.omniChannel<0||b.omniChannel>1023||!within(b.distanceMetres,.1,20))return false;
        ids.push_back(b.channelId);target.push_back(std::move(b));}return true;};
    if(!parseBrirs(v["virtualBrirs"],c.virtualBrirs)||!parseBrirs(v["speakerBrirs"],c.speakerBrirs)){error="Invalid BRIR assignments.";return false;}
    if(v.hasProperty("measuredYawPoses"))
    {
        const auto* poses=v["measuredYawPoses"].getArray();
        auto invalid=[&]{error="Invalid measured yaw BRIR set. Review the original measurement folder.";return false;};
        if(!poses||poses->size()<2||poses->size()>13||c.virtualBrirs.size()<2)return invalid();
        int centreCount=0;
        const auto angle=[](const juce::var& a)
        {return (a.isDouble()||a.isInt()||a.isInt64())&&std::abs(double(a))<=180;};
        for(const auto& row:*poses)
        {
            MeasuredYawPose pose;
            if(!angle(row["yawDegrees"])||!angle(row["targetYawDegrees"])
               ||!parseBrirs(row["assignments"],pose.assignments)||pose.assignments.size()!=c.virtualBrirs.size())return invalid();
            pose.yawDegrees=double(row["yawDegrees"]);pose.targetYawDegrees=double(row["targetYawDegrees"]);
            if(std::abs(pose.yawDegrees-pose.targetYawDegrees)>2.0001
               ||(!c.measuredYawPoses.empty()&&(pose.yawDegrees<=c.measuredYawPoses.back().yawDegrees
                    ||pose.targetYawDegrees<=c.measuredYawPoses.back().targetYawDegrees)))return invalid();
            const bool centre=pose.targetYawDegrees==0;
            if(!c.measuredYawPoses.empty()&&(pose.yawDegrees-c.measuredYawPoses.back().yawDegrees<1
                ||pose.targetYawDegrees-c.measuredYawPoses.back().targetYawDegrees<1))return invalid();
            if(centre)++centreCount;
            bool left=false,right=false;
            std::array<bool,64> used{};
            for(const auto& a:pose.assignments)
            {
                const auto ref=std::find_if(c.virtualBrirs.begin(),c.virtualBrirs.end(),[&](const auto& b){return b.channelId==a.channelId;});
                if(ref==c.virtualBrirs.end()||!a.hasMeasuredDirection||!ref->hasMeasuredDirection
                   ||a.omniFile!=ref->omniFile||a.omniChannel!=ref->omniChannel
                   ||a.stereoFile.isEmpty()||a.stereoSha256.isEmpty()||a.stereoFile!=pose.assignments.front().stereoFile
                   ||a.stereoSha256!=pose.assignments.front().stereoSha256||a.leftChannel>=64||a.rightChannel>=64
                   ||used[(size_t)a.leftChannel]||used[(size_t)a.rightChannel]
                   ||std::abs(a.distanceMetres-ref->distanceMetres)>.001||std::abs(a.azimuthDegrees-ref->azimuthDegrees)>.001
                   ||std::abs(a.elevationDegrees-ref->elevationDegrees)>.001
                   ||(centre&&(ref->stereoFile!=a.stereoFile||ref->stereoSha256!=a.stereoSha256
                        ||ref->leftChannel!=a.leftChannel||ref->rightChannel!=a.rightChannel)))return invalid();
                used[(size_t)a.leftChannel]=used[(size_t)a.rightChannel]=true;
                left|=a.channelId=="FL";right|=a.channelId=="FR";
            }
            if(!left||!right)return invalid();
            for(const auto& prior:c.measuredYawPoses)
                if(prior.assignments.front().stereoSha256==pose.assignments.front().stereoSha256)return invalid();
            c.measuredYawPoses.push_back(std::move(pose));
        }
        if(centreCount!=1||360+c.measuredYawPoses.front().yawDegrees-c.measuredYawPoses.back().yawDegrees<1
            ||360+c.measuredYawPoses.front().targetYawDegrees-c.measuredYawPoses.back().targetYawDegrees<1)return invalid();
    }
    result=std::move(c);error.clear();return true;
}
inline bool usesUpmixPlugin(const SpatialConfiguration& c) noexcept
{ return c.rendererMode==RendererMode::legacy && (c.upmixMode == UpmixMode::vst3 || c.upmixMode == UpmixMode::legacyRouting)
    && c.pluginPath.isNotEmpty(); }
}
