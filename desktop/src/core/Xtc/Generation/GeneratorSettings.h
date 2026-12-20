#pragma once
#include "JuceIncludes.h"
#include <array>
#include <cmath>

namespace xtc::generation
{
enum class GeneratorKind { fdrpLegacy = 0, fdrpImproved = 1, race = 2, regularized = 3,
    researchCutOnly = 4, researchRestore = 5 };
enum class RaceModel { basic = 0, smooth = 1, manual = 2 };
enum class RegularizationPolicy { constant = 0, spectralEnergy = 1, positionCovariance = 2 };
enum class PositionRange { point = 0, narrow = 1, medium = 2, wide = 3 };
enum class CentreMode { legacySplit = 0, commonPhaseFir = 1, nativeCoherentFir = 2 };
enum class MonoCorrectionMode { off = 0, level = 1, toneAndLevel = 2 };
enum class MonoCorrectionQuality { legacy = 0, lowLatency = 1, normal = 2, quality = 3 };
// Keep serialized IDs stable. Only new designs use the public default.
inline constexpr GeneratorKind newDefaultGenerator() noexcept
{ return GeneratorKind::regularized; }
struct Settings
{
    GeneratorKind kind = newDefaultGenerator();
    RaceModel raceModel = RaceModel::basic;
    RegularizationPolicy regularization = RegularizationPolicy::constant;
    PositionRange positionRange = PositionRange::point;
    double relativeRegularization = 0.01;
    std::array<double, 2> raceAttenuationDb { -3.0, -3.0 };
    std::array<double, 2> raceDelayUs { 80.0, 80.0 };
    bool weakShaping = false;
    bool positionPenalty = false;
    double centreAmount = 0.0;
    CentreMode centreMode = CentreMode::nativeCoherentFir;
    MonoCorrectionMode monoCorrection = MonoCorrectionMode::off;
    // Legacy is retained on load; an explicit new activation chooses a v2 tier.
    MonoCorrectionQuality monoQuality = MonoCorrectionQuality::legacy;
    // Legacy mono-stage allowance; v2 tiers have fixed additional latency at 48 kHz.
    double monoLatencyBudgetMs = 100.0;
    bool operator== (const Settings&) const noexcept = default;
};
// Resolve a retired choice only at public stereo editing/generation boundaries.
// Never use this in lossless serializers or to relabel an already stored FIR.
inline Settings forStereoPlayback (Settings settings) noexcept
{
    if (settings.kind == GeneratorKind::fdrpImproved)
        settings.kind = GeneratorKind::fdrpLegacy;
    return settings;
}
inline bool isFdrp (GeneratorKind k) noexcept
{ return k == GeneratorKind::fdrpLegacy || k == GeneratorKind::fdrpImproved; }
inline bool isResearchXtc (GeneratorKind k) noexcept
{ return k == GeneratorKind::researchCutOnly || k == GeneratorKind::researchRestore; }
inline bool usesCommonPhaseCentre (const Settings& s) noexcept
{ return s.centreAmount > 0.0 && s.centreMode != CentreMode::legacySplit && isFdrp(s.kind); }
inline bool usesLegacyCentre (const Settings& s) noexcept
{ return s.centreAmount > 0.0 && s.centreMode == CentreMode::legacySplit; }
inline const char* name (GeneratorKind k) noexcept
{
    switch (k) { case GeneratorKind::fdrpImproved: return "FDRP Improved";
        case GeneratorKind::race: return "RACE"; case GeneratorKind::regularized: return "Regularized Inverse";
        case GeneratorKind::researchCutOnly: return "연구 XTC · 감쇠 전용";
        case GeneratorKind::researchRestore: return "연구 XTC · 감쇠·복원";
        default: return "FDRP Original"; }
}
inline double rangeFraction (PositionRange r) noexcept
{ switch (r) { case PositionRange::narrow: return 0.25; case PositionRange::medium: return 0.5;
    case PositionRange::wide: return 1.0; default: return 0.0; } }
inline bool valid (const Settings& s) noexcept
{
    if (isResearchXtc(s.kind) && (s.centreAmount != 0.0 || s.monoCorrection != MonoCorrectionMode::off)) return false;
    if ((int)s.monoCorrection < 0 || (int)s.monoCorrection > 2
        || (int)s.monoQuality < 0 || (int)s.monoQuality > 3
        || !std::isfinite(s.monoLatencyBudgetMs) || s.monoLatencyBudgetMs < 5 || s.monoLatencyBudgetMs > 250
        || (s.monoCorrection != MonoCorrectionMode::off && (!isFdrp(s.kind) || s.centreAmount != 0))) return false;
    if (!std::isfinite(s.centreAmount) || s.centreAmount < 0 || s.centreAmount > 1
        || (int)s.centreMode < 0 || (int)s.centreMode > 2
        || (s.centreAmount > 0 && s.centreMode != CentreMode::legacySplit && !isFdrp(s.kind))) return false;
    if ((int)s.kind < 0 || (int)s.kind > 5 || (int)s.raceModel < 0 || (int)s.raceModel > 2
        || (int)s.regularization < 0 || (int)s.regularization > 2 || (int)s.positionRange < 0 || (int)s.positionRange > 3
        || !std::isfinite(s.relativeRegularization) || s.relativeRegularization <= 0.0 || s.relativeRegularization > 1.0) return false;
    for (int p=0;p<2;++p) if (!std::isfinite(s.raceAttenuationDb[p]) || s.raceAttenuationDb[p] > -0.4455278942
        || s.raceAttenuationDb[p] < -60.0 || !std::isfinite(s.raceDelayUs[p]) || s.raceDelayUs[p] < 0.0 || s.raceDelayUs[p] > 900.0) return false;
    return true;
}
// Data validity and public playback eligibility are deliberately separate.
// Reading a legacy preset must never silently translate its generator or FIR.
inline bool publicStereoSupported (const Settings& s) noexcept
{
    if (!valid(s) || s.positionRange != PositionRange::point || s.positionPenalty
        || s.weakShaping || s.centreAmount != 0.0 || s.monoCorrection != MonoCorrectionMode::off)
        return false;
    if (s.kind == GeneratorKind::race)
        return s.raceModel == RaceModel::basic || s.raceModel == RaceModel::manual;
    return s.kind == GeneratorKind::regularized && s.regularization == RegularizationPolicy::constant;
}
} // namespace xtc::generation
