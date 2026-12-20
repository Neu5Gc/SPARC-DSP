#pragma once

#include <cstdint>

namespace xtc::xtc_mode
{
constexpr int currentSchemaVersion = 4;

constexpr int adaptive = 1;
constexpr int personalizedStatic = 2;
// Retired preset/settings ID; never an available product mode.
constexpr int legacyPrivateStatic = 3;
constexpr int sharedDummyStatic = 4;
constexpr int measuredHeadTracking = 5;
constexpr int sharedHeadTracking = 6;

enum class DesignInputKind
{
    none = 0,
    personalized,
    sharedDummy,
    headTrackedBundle,
    sharedTracking
};

constexpr bool hasUsableDesignInput (DesignInputKind kind) noexcept
{
    return kind != DesignInputKind::none;
}

constexpr bool sourceUpdateAffectsCurrentDesign (
    DesignInputKind currentInput,
    DesignInputKind updatedInput) noexcept
{
    return hasUsableDesignInput (currentInput)
        && currentInput == updatedInput;
}

struct DesignRequestToken
{
    int generation = 0;
    int modeId = 0;
    DesignInputKind inputKind = DesignInputKind::none;
    std::uint64_t inputRevision = 0;
};

constexpr bool acceptsDesignResult (const DesignRequestToken& completed,
                                    const DesignRequestToken& current) noexcept
{
    return completed.generation == current.generation
        && completed.modeId == current.modeId
        && completed.inputKind == current.inputKind
        && completed.inputRevision == current.inputRevision;
}

constexpr bool shouldStartStaticInstallBypassed (
    bool bypassRequested) noexcept
{
    return bypassRequested;
}

constexpr bool exceedsRecommendedXtcInputGain (double currentGainDb,
                                               bool hasRecommendation,
                                               double recommendedGainDb,
                                               double toleranceDb = 0.05) noexcept
{
    return hasRecommendation
        && currentGainDb > recommendedGainDb + toleranceDb;
}

inline bool isPublicStatic (int modeId) noexcept
{
    return modeId == personalizedStatic || modeId == sharedDummyStatic;
}

inline bool isMeasuredHeadTracking (int modeId) noexcept
{
    return modeId == measuredHeadTracking;
}

inline bool isStaticLike (int modeId) noexcept
{
    // The measured head-tracking mode uses the same per-anchor static solver,
    // but selects among independently measured lateral filter sets at runtime.
    return isPublicStatic (modeId) || isMeasuredHeadTracking (modeId)
        || modeId == sharedHeadTracking;
}

inline int sanitiseCurrentModeIndex (int storedModeIndex) noexcept
{
    if (storedModeIndex == adaptive)
        return adaptive;
    if (storedModeIndex == personalizedStatic)
        return personalizedStatic;
    if (storedModeIndex == legacyPrivateStatic)
        return personalizedStatic;
    if (storedModeIndex == sharedDummyStatic)
        return sharedDummyStatic;
    if (storedModeIndex == measuredHeadTracking)
        return measuredHeadTracking;
    if (storedModeIndex == sharedHeadTracking)
        return sharedHeadTracking;

    return adaptive;
}

inline int migrateLegacyModeIndex (int storedModeIndex) noexcept
{
    if (storedModeIndex == adaptive)
        return adaptive;
    if (storedModeIndex == personalizedStatic || storedModeIndex == legacyPrivateStatic)
        return personalizedStatic;
    if (storedModeIndex == sharedDummyStatic)
        return sharedDummyStatic;
    if (storedModeIndex == measuredHeadTracking)
        return measuredHeadTracking;
    if (storedModeIndex == sharedHeadTracking)
        return sharedHeadTracking;

    return adaptive;
}

inline int defaultLegacyPresetMode() noexcept
{
    return personalizedStatic;
}
} // namespace xtc::xtc_mode
