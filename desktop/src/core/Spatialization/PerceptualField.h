#pragma once
#include "SpatialBrir.h"
#include "PerceptualRoom.h"

namespace xtc::spatial
{
// Versioned native control-thread recipe. No independent room per object.
struct PerceptualFieldSettings
{
    bool enabled=false; // Absent in historical Projects: keep their exact policy.
    int mode=0; // measured / direct-dominant / direct+early / direct+early+shared FDN / direct+shared FDN
    int directPolicy=1; // 0: short linked-ear gate; 1: frequency-dependent decay suppression
    int decoderReference=0; // 0: follow Direct; 1: explicit linked-short-v1 (recipe7)
    int seed=17, taps=32768;
    double directDb=0, earlyDb=-7, lateDb=-10, directWindowMs=2.5;
    double earlyLowpassHz=20000, earlyAllpass=0, latePredelayMs=20;
    double rtLowSeconds=.55, rtHighSeconds=.28, dampingHz=3500, lateWidth=1;
    PerceptualRoomSettings room;
    int lateModel=0; // 0: exact shared-v5 policy; 1: explicit directional-shelf-v1
    bool hasDirectionalLateRecipe=false; // preserve authored dormant controls after switching back
    bool directionalScattering=false, directionalMeanCompensation=true;
    std::array<std::array<double,3>,8> directionalRtSeconds{{
        {.55,.39,.28},{.55,.39,.28},{.55,.39,.28},{.55,.39,.28},
        {.55,.39,.28},{.55,.39,.28},{.55,.39,.28},{.55,.39,.28}}};
    juce::var archivedRecipe; // Opaque retired metadata; coefficients may replay, regeneration may not.
};
inline bool fieldHasEarly(int mode) noexcept { return mode==2 || mode==3; }
inline bool fieldHasLate(int mode) noexcept { return mode==3 || mode==4; }
bool validPerceptualField(const PerceptualFieldSettings&,bool allowArchived=false) noexcept;
juce::var serialisePerceptualField(const PerceptualFieldSettings&);
bool deserialisePerceptualField(const juce::var&,PerceptualFieldSettings&,juce::String&);
// Control/worker only. Empty for old or inactive policy; never hashes on callback.
juce::String perceptualLateRecipeFingerprint(const PerceptualFieldSettings&);
enum class DecoderReferenceContext { inactive, measuredNonModelledScene };
inline bool usesIndependentDecoderReference(const PerceptualFieldSettings& s,DecoderReferenceContext context) noexcept
{return context==DecoderReferenceContext::measuredNonModelledScene&&s.decoderReference==1&&s.enabled
    &&(fieldHasEarly(s.mode)||fieldHasLate(s.mode));}
// Separate from Late identity; also covers Early-only. No source/physical provenance claim.
juce::String perceptualDecoderReferenceFingerprint(const PerceptualFieldSettings&,DecoderReferenceContext);
struct PerceptualFieldResult
{
    std::vector<StereoBrir> responses;
    std::array<std::vector<StereoBrir>,3> components; // Preparation-only Direct/Early/Late, same source IDs/timing.
    juce::String report,error;
    juce::String decoderReferenceFingerprint; // Published only after complete eligible preparation.
    double maximumLoopGain=0;
    explicit operator bool() const noexcept {return error.isEmpty()&&!responses.empty();}
};
// Prepared finite FIR equivalent of a shared linear room; no callback work.
// Inputs are never mutated. Linked-ear gates preserve ITD. Source timing policy
// (including bank-wide recording-prefix removal) is owned by the caller.
// The context defaults inactive; only a caller holding the original
// eligible public Scene snapshot may grant measuredNonModelledScene context.
// Active C may receive a matching immutable bank BEFORE outer room ETC. Null
// means the caller bank itself is the reference source. The final flag may be
// true only when that exact direct envelope is already baked into the supplied
// bank and no intervening matrix/transformation has changed it.
// Audible Direct always
// uses the first bank. Inactive/default callers do not inspect the extra bank.
PerceptualFieldResult preparePerceptualField(const std::vector<StereoBrir>&,
    const PerceptualFieldSettings&,const std::function<bool()>& cancelled={},
    const acoustic::EtcSettings& decay={},DecoderReferenceContext=DecoderReferenceContext::inactive,
    const std::vector<StereoBrir>* preRoomEtcReference=nullptr,
    bool sourceDecayAlreadyApplied=false);
}
