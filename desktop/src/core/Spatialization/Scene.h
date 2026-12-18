#pragma once
#include "SpatialLayout.h"
#include "JuceIncludes.h"
#include <array>
#include <span>

namespace xtc::spatial
{
enum class SceneSourceKind { bed=0, object=1, lfe=2 };
struct ScenePose
{
    double azimuth=0, elevation=0, distance=1;
    bool operator==(const ScenePose&) const = default;
};
struct SceneSource
{
    juce::String id;
    int input=0;
    SceneSourceKind kind=SceneSourceKind::bed;
    ScenePose pose;
    float gain=1, spread=0;
    int directPort=-1; // Prepared AVR BED-to-basis identity; never used for moving objects.
    bool operator==(const SceneSource&) const = default;
};
struct SceneSettings
{
    // Empty sources: conventional PCM channel order, explicitly reported as
    // assumed until the input adapter supplies a channel mask/descriptor.
    std::vector<SceneSource> sources;
    bool redirectBass=true;
    double crossoverHz=80, lfeLowpassHz=120;
    double headphoneBassMix=1; // Explicit overlap with SUB, not an automatic HP crossover.
};
bool validScenePose(const ScenePose&) noexcept;
bool validateScene(const SceneSettings&,int inputCapacity,juce::String& error);
juce::var serialiseScene(const SceneSettings&);
bool deserialiseScene(const juce::var&,SceneSettings&,juce::String&);
std::vector<SceneSource> pcmScene(int channels,bool sideFirst);
// Retain actual named BED input lanes; objects with these labels are not BED.
// The stereo target basis is fixed FL, FR, LFE. Missing fronts remain silent.
std::vector<SceneSource> stereoFrontSources(const std::vector<SceneSource>&);
SpeakerDirection sceneDirection(const SceneSource&);

// Continuous angular interpolation, with fixed scratch storage. It avoids
// switching between overlapping triangles in irregular speaker layouts. It
// does not claim exact phantom localization outside the available geometry.
class ScenePanner
{
public:
    using Gains=std::array<float,maximumVirtualChannels>;
    bool prepare(const SpatialLayout&,juce::String&);
    bool weights(const ScenePose&,float spread,Gains&) const noexcept;
    int size() const noexcept{return count;}
private:
    using Vec=std::array<double,3>;
    std::array<Vec,maximumVirtualChannels> directions{};
    int count=0;
    bool horizontal=true;
};

struct ScenePoseEvent
{
    int source=0;
    // Current Scene graph sample epoch at 48 kHz; reset/install starts at zero.
    // A negative timestamp means next block. Input adapters translate timestamps.
    std::int64_t sample=-1;
    ScenePose pose;
    float gain=1,spread=0;
};
}
