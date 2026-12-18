#pragma once

#include <array>
#include <cstddef>
#include <string>
#include <vector>

namespace xtc::spatial
{
inline constexpr int maximumVirtualChannels = 32;

// Listener coordinates: +azimuth is LEFT, 0 is front, +elevation is up.
// Distances describe the model/measurement position; this routing matrix does
// not perform distance attenuation, bass management or proprietary decoding.
struct SpeakerDirection
{
    std::string id;
    std::string label;
    double azimuthDegrees = 0.0;
    double elevationDegrees = 0.0;
    double distanceMetres = 1.0;
    bool isLfe = false;
};

struct SpatialLayout
{
    std::string id;
    std::string label;
    std::vector<SpeakerDirection> channels;
};

// Values and string IDs are persistence contracts, not plugin channel indices.
enum class LayoutKind
{
    stereo = 0,
    surround51 = 1,
    surround71 = 2,
    atmos514 = 3,
    atmos714 = 4,
    atmos916 = 5,
    auro91 = 6,
    auro101 = 7,
    auro111 = 8,
    auro131 = 9,
    combined = 10,
    quad = 11,
    lrc = 12,
    atmos512 = 13,
    atmos712 = 14,
    atmos716 = 15,
    surround91 = 16,
    atmos912 = 17,
    atmos914 = 18,
    mono = 19,
    stereoRear = 20,
    stereoLeft = 21,
    stereoRight = 22,
    monoRear = 23,
    monoLeft = 24,
    monoRight = 25
};

// Atmos/Auro entries are nominal discrete PCM direction profiles. The combined
// profile shares ground identities and LFE, but retains all height/top channels.
SpatialLayout makeLayout (LayoutKind kind);
bool validLayoutKind (LayoutKind kind) noexcept;
// Current UI order is independent of persisted enum values. standardLayouts()
// retains the original eleven profiles for legacy callers and archive tests.
std::vector<LayoutKind> selectableLayouts();
std::vector<LayoutKind> measurementLayouts();
std::vector<SpatialLayout> standardLayouts();
// Includes BC for Mono Rear without changing the legacy Atmos/Auro union.
SpatialLayout channelCatalogue();
// Keep the first layout's order and append only new IDs from the second.
SpatialLayout makeLayoutUnion (LayoutKind first, LayoutKind second);
int findChannel (const SpatialLayout&, const std::string& id) noexcept;
std::string validateLayout (const SpatialLayout&);
std::array<double, 3> directionUnitVector (const SpeakerDirection&) noexcept;

enum class MissingLfePolicy
{
    reject = 0,
    retainSeparately = 1
};

enum class DownmixMode
{
    // One source has sum(gain^2)==1, except a separately retained LFE. Exact
    // identity first, then non-negative VBAP bases; explicit nearest fallback
    // when the requested direction lies outside the target's angular coverage.
    directionalEqualPower = 0,
    // Only for FL/FR (plus optional LFE) targets: centre to both at -3.01 dB,
    // surround/rear to corresponding front at -3.01 dB. Height and wide sources
    // use the directional policy; this extension is NOT a Dolby/Auro decoder.
    stereoCompatible = 1
};

struct DownmixOptions
{
    DownmixMode mode = DownmixMode::directionalEqualPower;
    MissingLfePolicy missingLfe = MissingLfePolicy::reject;
};

enum class ChannelMappingKind
{
    identity,
    panned,
    horizontalProjection,
    nearestDirection,
    stereoFold,
    separateLfe
};

struct DownmixResult
{
    int targetCount = 0;
    int sourceCount = 0;
    // Row = target, column = source. Invalid requests have no usable gains.
    std::vector<float> gains;
    std::vector<ChannelMappingKind> sourceMapping;
    std::vector<std::string> warnings;
    std::vector<std::string> separateLfeSourceIds;
    std::string error;
    // Worst coherent full-scale sum. Report this to the user; never silently
    // apply its inverse as gain compensation. >1 requires upstream headroom.
    double coherentPeakGain = 0.0;

    explicit operator bool() const noexcept { return error.empty() && ! gains.empty(); }
    float gain (int target, int source) const noexcept;
};

// Offline/control-thread operation. The resulting coefficients can be used as
// one-tap paths or composed with the input-by-virtual-channel FIR matrix.
DownmixResult makeDownmix (const SpatialLayout& source, const SpatialLayout& target,
                          const DownmixOptions& options = {});
}
