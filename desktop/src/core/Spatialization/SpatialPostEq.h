#pragma once
#include "JuceIncludes.h"
#include "Routing/RoutingModel.h"
#include "FrontalHeadphoneReference.h"
#include <array>
#include <functional>
#include <optional>

namespace xtc::spatial
{
struct SpatialEqBank
{
    double gainDb = 0.0;
    std::vector<PeqBandConfig> bands;
};
struct HeadphoneInverseSettings
{
    bool enabled = false;
    juce::String impulseFile, targetCurveFile, transferCurveFile;
    int leftChannel = 0, rightChannel = 1;
    double lowHz = 20.0, highHz = 20000.0;
    double maximumBoostDb = 6.0, maximumCutDb = 18.0;
    double smoothingOctaves = 1.0/6.0;
    int maximumBands = 24;
    // Legacy numerical settings remain stored; managed policy is an explicit opt-in.
    // Managed correction uses full treble range; this option increases smoothing,
    // rather than fading correction strength. Serialized name retained for compatibility.
    bool managedPolicy = false, conservativeTreble = true;
    // Optional estimate in the personal ear-microphone domain:
    // impulseFile(site IEM) + personalReferenceFile - referenceSiteFile.
    // identity declares the SAME reference headphone/variant; site declares a
    // shared site/rig for the two site measurements. Neither is guessed.
    // targetCurveFile and legacy transferCurveFile cannot be stacked with this.
    bool referencePairEnabled = false;
    juce::String referenceIdentity, referenceSite, referenceSiteFile, personalReferenceFile;
    // Embedded imported snapshot. No automatic file reread or conversion of old profiles.
    bool frontalReferenceEnabled = false, ordinaryStereoInputConfirmed = false;
    std::optional<FrontalHeadphoneReference> frontalReference;
};
struct SpatialPostEqSettings
{
    bool enabled = false, linked = true;
    // Common, left and right are independently retained editable banks.
    std::array<SpatialEqBank, 3> manual;
    HeadphoneInverseSettings headphone;
};
struct PostEqBiquad { double b0=1, b1=0, b2=0, a1=0, a2=0; };
struct SpatialPostEqDesign
{
    // Common, left, right. Float audio, double coefficients/state.
    std::array<std::vector<PostEqBiquad>, 3> filters;
    std::array<std::vector<PeqBandConfig>, 3> automaticBands;
    std::vector<double> frequencyHz;
    std::array<std::vector<double>, 3> measuredDb, targetDb, predictedDb;
    juce::String report, error;
    explicit operator bool() const noexcept { return error.isEmpty(); }
};
juce::var serialisePostEq (const SpatialPostEqSettings&);
bool deserialisePostEq (const juce::var&, SpatialPostEqSettings&, juce::String& error);
bool validatePostEqFilters (const std::array<std::vector<PostEqBiquad>,3>&, juce::String& error);
enum class PostEqSourceContext { unknown, offlineFrontalStereoAuthoring, dryStereoHeadphones };
// Caller must pass effective enablement; a source declaration alone never admits a graph.
bool validatePostEqSourceContext (const SpatialPostEqSettings&, PostEqSourceContext, juce::String& error);
SpatialPostEqDesign designSpatialPostEq (const SpatialPostEqSettings&, bool headphones,
                                         const std::function<bool()>& shouldCancel = {},
                                         PostEqSourceContext = PostEqSourceContext::unknown);
// Fixed storage runtime; prepare and reset on lifecycle path only.
class SpatialEqCascade
{
public:
    bool prepare (const std::vector<PostEqBiquad>&, juce::String& error);
    void reset() noexcept;
    bool process (float*, int samples) noexcept;
private:
    std::array<PostEqBiquad, 64> coefficients {};
    std::array<std::array<double,2>,64> state {};
    size_t count = 0;
};
} // namespace xtc::spatial
