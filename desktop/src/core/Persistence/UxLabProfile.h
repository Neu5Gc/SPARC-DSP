#pragma once
#include "JuceIncludes.h"
#include <atomic>

namespace xtc::ux_lab
{
inline constexpr const char* variantId = "Open";
inline std::atomic<bool>& reviewState() { static std::atomic<bool> value { false }; return value; }
inline bool isReviewMode() noexcept { return reviewState().load (std::memory_order_relaxed); }
inline void setReviewMode (bool enabled) noexcept { reviewState().store (enabled, std::memory_order_relaxed); }
inline juce::File profileRoot()
{
    return juce::File::getSpecialLocation (juce::File::userApplicationDataDirectory)
        .getChildFile ("SPARC DSP").getChildFile ("Open");
}
inline juce::File dataRoot()
{ return isReviewMode() ? profileRoot().getChildFile ("Review") : profileRoot(); }
inline juce::File projectDirectory() { return dataRoot().getChildFile ("Projects"); }
inline juce::String instanceLockName (bool capture)
{ return juce::String ("SPARC_DSP_DESKTOP_") + variantId + (capture ? "_capture" : "_processor") + (isReviewMode() ? "_review" : ""); }
inline const char* disconnectedReason() { return "UX lab review: disconnected; hardware access is disabled."; }
// Lexical containment alone would allow a junction/symlink to overwrite an
// original Project. Refuse linked ancestors as well as paths outside this team.
inline bool projectWriteAllowed (const juce::File& file, const juce::File& root)
{
    if (file == juce::File() || ! file.isAChildOf (root)) return false;
    for (auto cursor = file; ; cursor = cursor.getParentDirectory())
    {
        if (cursor.isSymbolicLink()) return false;
        const auto parent = cursor.getParentDirectory();
        if (parent == cursor) break;
    }
    return true;
}
inline bool projectWriteAllowed (const juce::File& file)
{ return projectWriteAllowed(file,dataRoot()); }
inline juce::var profileDescription (bool capture)
{
    juce::var result (new juce::DynamicObject());
    auto* o = result.getDynamicObject();
    o->setProperty ("format", "sparc.ux-lab.profile.v1");
    o->setProperty ("variant", variantId);
    o->setProperty ("profileRoot", profileRoot().getFullPathName());
    o->setProperty ("dataRoot", dataRoot().getFullPathName());
    o->setProperty ("settingsRoot", dataRoot().getChildFile ("Settings").getFullPathName());
    o->setProperty ("projectRoot", projectDirectory().getFullPathName());
    o->setProperty ("headphonePresetRoot", dataRoot().getChildFile ("Headphone presets").getFullPathName());
    o->setProperty ("diagnosticsRoot", dataRoot().getChildFile ("Diagnostics").getFullPathName());
    o->setProperty ("instanceLock", instanceLockName (capture));
    o->setProperty ("launchMode", capture ? "capture" : "processor");
    o->setProperty ("review", isReviewMode());
    o->setProperty ("automaticLegacyMigration", false);
    o->setProperty ("hardwareConnected", false);
    return result;
}
}
