#include "SpatialLayout.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <set>

namespace xtc::spatial
{
namespace
{
constexpr double pi = 3.14159265358979323846;
using Vec = std::array<double, 3>;

double dot (const Vec& a, const Vec& b) noexcept
{
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

Vec subtract (const Vec& a, const Vec& b) noexcept
{
    return { a[0] - b[0], a[1] - b[1], a[2] - b[2] };
}

Vec cross (const Vec& a, const Vec& b) noexcept
{
    return { a[1] * b[2] - a[2] * b[1],
             a[2] * b[0] - a[0] * b[2],
             a[0] * b[1] - a[1] * b[0] };
}

SpeakerDirection channel (const char* id, const char* label, double azimuth,
                          double elevation = 0.0, bool lfe = false)
{
    return { id, label, azimuth, elevation, 1.0, lfe };
}

const std::vector<SpeakerDirection>& catalogue()
{
    // Common ground positions are selected within both installation guides.
    // Dolby overhead directions are a representative spherical profile, not a
    // conversion of the guide's sagittal-view angles into spherical elevation.
    static const std::vector<SpeakerDirection> channels {
        channel ("FL", "Front Left", 30.0),
        channel ("FR", "Front Right", -30.0),
        channel ("FC", "Front Centre", 0.0),
        channel ("LFE", "LFE", 0.0, 0.0, true),
        channel ("SL", "Surround Left", 110.0),
        channel ("SR", "Surround Right", -110.0),
        channel ("BL", "Back Left", 150.0),
        channel ("BR", "Back Right", -150.0),
        channel ("FWL", "Front Wide Left", 60.0),
        channel ("FWR", "Front Wide Right", -60.0),
        channel ("TFL", "Top Front Left", 45.0, 45.0),
        channel ("TFR", "Top Front Right", -45.0, 45.0),
        channel ("TML", "Top Middle Left", 90.0, 45.0),
        channel ("TMR", "Top Middle Right", -90.0, 45.0),
        channel ("TBL", "Top Back Left", 135.0, 45.0),
        channel ("TBR", "Top Back Right", -135.0, 45.0),
        channel ("HFL", "Height Front Left", 30.0, 30.0),
        channel ("HFC", "Height Front Centre", 0.0, 30.0),
        channel ("HFR", "Height Front Right", -30.0, 30.0),
        channel ("HSL", "Height Surround Left", 110.0, 30.0),
        channel ("HSR", "Height Surround Right", -110.0, 30.0),
        channel ("TC", "Top Centre", 0.0, 90.0),
        channel ("BC", "Back Centre", 180.0)
    };
    return channels;
}

SpatialLayout select (const char* id, const char* label, std::initializer_list<const char*> ids)
{
    SpatialLayout result { id, label, {} };
    for (const auto* wanted : ids)
        for (const auto& value : catalogue())
            if (value.id == wanted)
            {
                result.channels.push_back (value);
                break;
            }
    return result;
}

bool normaliseEnergy (std::vector<double>& gains)
{
    double energy = 0.0;
    for (auto& gain : gains)
    {
        gain = std::max (0.0, gain);
        energy += gain * gain;
    }
    if (! std::isfinite (energy) || energy <= 1.0e-20)
        return false;
    const auto scale = 1.0 / std::sqrt (energy);
    for (auto& gain : gains)
        gain *= scale;
    return true;
}

// Consider only supporting convex-hull faces. Enumerating arbitrary triples
// would permit distant/overlapping bases and destroy the intended locality.
bool supportingFace (const std::vector<Vec>& speakers, int i, int j, int k)
{
    auto normal = cross (subtract (speakers[j], speakers[i]),
                         subtract (speakers[k], speakers[i]));
    const auto norm = std::sqrt (dot (normal, normal));
    if (norm < 1.0e-10)
        return false;
    for (auto& value : normal)
        value /= norm;
    auto distance = dot (normal, speakers[i]);
    if (distance < 0.0)
    {
        for (auto& value : normal)
            value = -value;
        distance = -distance;
    }
    if (distance < 1.0e-8)
        return false;
    for (const auto& speaker : speakers)
        if (dot (normal, speaker) > distance + 1.0e-8)
            return false;
    return true;
}

bool pan3d (const std::vector<Vec>& speakers, const Vec& source, std::vector<double>& gains)
{
    double bestSize = std::numeric_limits<double>::infinity();
    bool found = false;
    const auto count = (int) speakers.size();
    for (int i = 0; i < count; ++i)
        for (int j = i + 1; j < count; ++j)
            for (int k = j + 1; k < count; ++k)
            {
                const auto determinant = dot (speakers[i], cross (speakers[j], speakers[k]));
                if (std::abs (determinant) < 1.0e-8 || ! supportingFace (speakers, i, j, k))
                    continue;
                const std::array<double, 3> solved {
                    dot (source, cross (speakers[j], speakers[k])) / determinant,
                    dot (speakers[i], cross (source, speakers[k])) / determinant,
                    dot (speakers[i], cross (speakers[j], source)) / determinant
                };
                if (*std::min_element (solved.begin(), solved.end()) < -1.0e-8)
                    continue;
                const auto size = 3.0 - dot (speakers[i], speakers[j])
                                      - dot (speakers[j], speakers[k])
                                      - dot (speakers[k], speakers[i]);
                if (size > bestSize + 1.0e-12)
                    continue;
                if (size < bestSize - 1.0e-12)
                {
                    std::fill (gains.begin(), gains.end(), 0.0);
                    bestSize = size;
                }
                // A coplanar polygon has equally valid triangulations. Blend
                // equal-size valid bases before power normalisation so a
                // zenith/centre source cannot acquire an arbitrary left/right
                // bias from channel enumeration or a selected diagonal.
                gains[(size_t) i] += std::max (0.0, solved[0]);
                gains[(size_t) j] += std::max (0.0, solved[1]);
                gains[(size_t) k] += std::max (0.0, solved[2]);
                found = true;
            }
    return found && normaliseEnergy (gains);
}

bool panHorizontal (const std::vector<Vec>& speakers, const Vec& source,
                    std::vector<double>& gains)
{
    const auto horizontalNorm = std::hypot (source[0], source[1]);
    if (horizontalNorm < 1.0e-10)
    {
        // Zenith has no unique azimuth after collapsing a height layer. A
        // symmetric equal-energy spread avoids an arbitrary left/front choice.
        std::fill (gains.begin(), gains.end(), 1.0);
        return normaliseEnergy (gains);
    }
    const Vec projected { source[0] / horizontalNorm, source[1] / horizontalNorm, 0.0 };
    std::vector<int> sorted;
    for (int i = 0; i < (int) speakers.size(); ++i)
        sorted.push_back (i);
    std::sort (sorted.begin(), sorted.end(), [&] (int a, int b)
    {
        return std::atan2 (speakers[a][1], speakers[a][0])
             < std::atan2 (speakers[b][1], speakers[b][0]);
    });
    for (size_t pair = 0; pair < sorted.size(); ++pair)
    {
        const auto a = sorted[pair];
        const auto b = sorted[(pair + 1) % sorted.size()];
        // Positive determinant restricts adjacent arcs to (0, pi). In
        // particular, stereo cannot synthesize the rear using negative gains.
        const auto determinant = speakers[a][0] * speakers[b][1]
                               - speakers[b][0] * speakers[a][1];
        if (determinant < 1.0e-8)
            continue;
        const auto ga = (projected[0] * speakers[b][1] - speakers[b][0] * projected[1]) / determinant;
        const auto gb = (speakers[a][0] * projected[1] - projected[0] * speakers[a][1]) / determinant;
        if (ga < -1.0e-8 || gb < -1.0e-8)
            continue;
        std::fill (gains.begin(), gains.end(), 0.0);
        gains[(size_t) a] = ga;
        gains[(size_t) b] = gb;
        return normaliseEnergy (gains);
    }
    return false;
}

void nearest (const std::vector<Vec>& speakers, const Vec& source, std::vector<double>& gains)
{
    auto bestDot = -2.0;
    for (const auto& speaker : speakers)
        bestDot = std::max (bestDot, dot (source, speaker));
    for (size_t i = 0; i < speakers.size(); ++i)
        gains[i] = dot (source, speakers[i]) >= bestDot - 1.0e-8 ? 1.0 : 0.0;
    normaliseEnergy (gains);
}
}

SpatialLayout makeLayout (LayoutKind kind)
{
    switch (kind)
    {
        case LayoutKind::stereo:
            return select ("stereo", "Stereo", { "FL", "FR" });
        case LayoutKind::surround51:
            return select ("surround-5.1", "5.1", { "FL", "FR", "FC", "LFE", "SL", "SR" });
        case LayoutKind::surround71:
            return select ("surround-7.1", "7.1", { "FL", "FR", "FC", "LFE", "SL", "SR", "BL", "BR" });
        case LayoutKind::atmos514:
            return select ("atmos-5.1.4", "5.1.4", { "FL", "FR", "FC", "LFE", "SL", "SR", "TFL", "TFR", "TBL", "TBR" });
        case LayoutKind::atmos714:
            return select ("atmos-7.1.4", "7.1.4", { "FL", "FR", "FC", "LFE", "SL", "SR", "BL", "BR", "TFL", "TFR", "TBL", "TBR" });
        case LayoutKind::atmos916:
            return select ("atmos-9.1.6", "9.1.6", { "FL", "FR", "FC", "LFE", "SL", "SR", "BL", "BR", "FWL", "FWR", "TFL", "TFR", "TML", "TMR", "TBL", "TBR" });
        case LayoutKind::auro91:
            return select ("auro-9.1", "Auro 9.1 directions", { "FL", "FR", "FC", "LFE", "SL", "SR", "HFL", "HFR", "HSL", "HSR" });
        case LayoutKind::auro101:
            return select ("auro-10.1", "Auro 10.1 directions", { "FL", "FR", "FC", "LFE", "SL", "SR", "HFL", "HFR", "HSL", "HSR", "TC" });
        case LayoutKind::auro111:
            return select ("auro-11.1", "Auro 11.1 directions (5+5+1)", { "FL", "FR", "FC", "LFE", "SL", "SR", "HFL", "HFC", "HFR", "HSL", "HSR", "TC" });
        case LayoutKind::auro131:
            return select ("auro-13.1", "Auro 13.1", { "FL", "FR", "FC", "LFE", "SL", "SR", "BL", "BR", "HFL", "HFC", "HFR", "HSL", "HSR", "TC" });
        case LayoutKind::combined:
            // Its serialized identity and exact 22-channel order predate BC.
            return select ("atmos-auro-union", "Atmos 9.1.6 + Auro 13.1 directions",
                { "FL", "FR", "FC", "LFE", "SL", "SR", "BL", "BR", "FWL", "FWR",
                  "TFL", "TFR", "TML", "TMR", "TBL", "TBR", "HFL", "HFC", "HFR", "HSL", "HSR", "TC" });
        case LayoutKind::quad:
            return select ("quad", "Quad", { "FL", "FR", "BL", "BR" });
        case LayoutKind::lrc:
            return select ("lrc", "LRC", { "FL", "FR", "FC" });
        case LayoutKind::atmos512:
            return select ("atmos-5.1.2", "5.1.2", { "FL", "FR", "FC", "LFE", "SL", "SR", "TML", "TMR" });
        case LayoutKind::atmos712:
            return select ("atmos-7.1.2", "7.1.2", { "FL", "FR", "FC", "LFE", "SL", "SR", "BL", "BR", "TML", "TMR" });
        case LayoutKind::atmos716:
            return select ("atmos-7.1.6", "7.1.6", { "FL", "FR", "FC", "LFE", "SL", "SR", "BL", "BR", "TFL", "TFR", "TML", "TMR", "TBL", "TBR" });
        case LayoutKind::surround91:
            return select ("surround-9.1", "9.1", { "FL", "FR", "FC", "LFE", "SL", "SR", "BL", "BR", "FWL", "FWR" });
        case LayoutKind::atmos912:
            return select ("atmos-9.1.2", "9.1.2", { "FL", "FR", "FC", "LFE", "SL", "SR", "BL", "BR", "FWL", "FWR", "TML", "TMR" });
        case LayoutKind::atmos914:
            return select ("atmos-9.1.4", "9.1.4", { "FL", "FR", "FC", "LFE", "SL", "SR", "BL", "BR", "FWL", "FWR", "TFL", "TFR", "TBL", "TBR" });
        case LayoutKind::mono:
            return select ("mono", "Mono", { "FC" });
        case LayoutKind::stereoRear:
            return select ("stereo-rear", "Stereo Rear", { "BL", "BR" });
        // Side-pair profiles use the corresponding front/rear pair of Quad.
        case LayoutKind::stereoLeft:
            return select ("stereo-left", "Stereo Left", { "FL", "BL" });
        case LayoutKind::stereoRight:
            return select ("stereo-right", "Stereo Right", { "FR", "BR" });
        case LayoutKind::monoRear:
            return select ("mono-rear", "Mono Rear", { "BC" });
        case LayoutKind::monoLeft:
            return select ("mono-left", "Mono Left", { "FL" });
        case LayoutKind::monoRight:
            return select ("mono-right", "Mono Right", { "FR" });
    }
    return {};
}

bool validLayoutKind (LayoutKind kind) noexcept
{
    return (int) kind >= (int) LayoutKind::stereo && (int) kind <= (int) LayoutKind::monoRight;
}

std::vector<LayoutKind> selectableLayouts()
{
    return { LayoutKind::stereo, LayoutKind::quad, LayoutKind::lrc,
        LayoutKind::surround51, LayoutKind::atmos512, LayoutKind::atmos514,
        LayoutKind::surround71, LayoutKind::atmos712, LayoutKind::atmos714, LayoutKind::atmos716,
        LayoutKind::surround91, LayoutKind::atmos912, LayoutKind::atmos914, LayoutKind::atmos916 };
}

SpatialLayout channelCatalogue()
{
    return { "all-directions", "All supported directions", catalogue() };
}

std::vector<LayoutKind> measurementLayouts()
{
    auto profiles=selectableLayouts();
    for(auto kind:{LayoutKind::auro91,LayoutKind::auro101,LayoutKind::auro111,LayoutKind::auro131})profiles.push_back(kind);
    return profiles;
}

SpatialLayout makeLayoutUnion (LayoutKind first, LayoutKind second)
{
    if (! validLayoutKind (first) || ! validLayoutKind (second)) return {};
    auto result = makeLayout (first);
    if (first == second) return result;
    const auto other = makeLayout (second);
    result.id += "+" + other.id;
    result.label += " + " + other.label;
    for (const auto& direction : other.channels)
        if (findChannel (result, direction.id) < 0)
            result.channels.push_back (direction);
    return result;
}

std::vector<SpatialLayout> standardLayouts()
{
    std::vector<SpatialLayout> layouts;
    for (int kind = (int) LayoutKind::stereo; kind <= (int) LayoutKind::combined; ++kind)
        layouts.push_back (makeLayout ((LayoutKind) kind));
    return layouts;
}

int findChannel (const SpatialLayout& layout, const std::string& id) noexcept
{
    for (size_t i = 0; i < layout.channels.size(); ++i)
        if (layout.channels[i].id == id)
            return (int) i;
    return -1;
}

std::string validateLayout (const SpatialLayout& layout)
{
    if (layout.channels.empty() || layout.channels.size() > (size_t) maximumVirtualChannels)
        return "A layout must contain 1 to 32 explicitly identified channels.";
    std::set<std::string> ids;
    for (const auto& channel : layout.channels)
    {
        if (channel.id.empty() || ! ids.insert (channel.id).second)
            return "Layout channel IDs must be non-empty and unique.";
        if (! std::isfinite (channel.azimuthDegrees) || ! std::isfinite (channel.elevationDegrees)
            || ! std::isfinite (channel.distanceMetres) || channel.distanceMetres <= 0.0
            || channel.elevationDegrees < -90.0 || channel.elevationDegrees > 90.0
            || channel.azimuthDegrees < -180.0 || channel.azimuthDegrees > 180.0)
            return "Layout directions and distances must be finite and within their physical ranges.";
    }
    return {};
}

std::array<double, 3> directionUnitVector (const SpeakerDirection& channel) noexcept
{
    const auto azimuth = channel.azimuthDegrees * pi / 180.0;
    const auto elevation = channel.elevationDegrees * pi / 180.0;
    // Cartesian order: front, left, up.
    return { std::cos (elevation) * std::cos (azimuth),
             std::cos (elevation) * std::sin (azimuth), std::sin (elevation) };
}

float DownmixResult::gain (int target, int source) const noexcept
{
    if (target < 0 || source < 0 || target >= targetCount || source >= sourceCount)
        return 0.0f;
    const auto index = (size_t) target * (size_t) sourceCount + (size_t) source;
    return index < gains.size() ? gains[index] : 0.0f;
}

DownmixResult makeDownmix (const SpatialLayout& source, const SpatialLayout& target,
                          const DownmixOptions& options)
{
    DownmixResult result;
    result.sourceCount = (int) source.channels.size();
    result.targetCount = (int) target.channels.size();
    result.error = validateLayout (source);
    if (result.error.empty())
        result.error = validateLayout (target);
    if (! result.error.empty())
        return result;
    if (options.mode != DownmixMode::directionalEqualPower && options.mode != DownmixMode::stereoCompatible)
        result.error = "Unsupported downmix policy.";
    if (options.missingLfe != MissingLfePolicy::reject && options.missingLfe != MissingLfePolicy::retainSeparately)
        result.error = "Unsupported missing-LFE policy.";
    if (! result.error.empty())
        return result;

    std::vector<int> directionalIndices, lfeIndices;
    std::vector<Vec> directions;
    bool horizontal = true;
    for (int i = 0; i < result.targetCount; ++i)
    {
        if (target.channels[(size_t) i].isLfe)
            lfeIndices.push_back (i);
        else
        {
            directionalIndices.push_back (i);
            directions.push_back (directionUnitVector (target.channels[(size_t) i]));
            horizontal = horizontal && std::abs (directions.back()[2]) < 1.0e-8;
        }
    }
    const auto left = findChannel (target, "FL"), right = findChannel (target, "FR");
    const auto stereoTarget = directionalIndices.size() == 2 && left >= 0 && right >= 0
                           && ! target.channels[(size_t) left].isLfe && ! target.channels[(size_t) right].isLfe;
    if (options.mode == DownmixMode::stereoCompatible && ! stereoTarget)
    {
        result.error = "Stereo-compatible downmix requires FL/FR targets with only optional LFE channels.";
        return result;
    }

    result.gains.assign ((size_t) result.targetCount * (size_t) result.sourceCount, 0.0f);
    result.sourceMapping.resize ((size_t) result.sourceCount, ChannelMappingKind::identity);
    const auto setGain = [&] (int targetIndex, int sourceIndex, double value)
    {
        result.gains[(size_t) targetIndex * (size_t) result.sourceCount + (size_t) sourceIndex] = (float) value;
    };
    for (int input = 0; input < result.sourceCount; ++input)
    {
        const auto& from = source.channels[(size_t) input];
        const auto same = findChannel (target, from.id);
        if (same >= 0)
        {
            if (from.isLfe != target.channels[(size_t) same].isLfe)
            {
                result.error = "A shared channel ID cannot change between LFE and a directional channel: " + from.id;
                break;
            }
            setGain (same, input, 1.0);
            continue;
        }
        if (from.isLfe)
        {
            if (! lfeIndices.empty())
            {
                const auto scale = 1.0 / std::sqrt ((double) lfeIndices.size());
                for (const auto output : lfeIndices)
                    setGain (output, input, scale);
                result.sourceMapping[(size_t) input] = ChannelMappingKind::panned;
            }
            else if (options.missingLfe == MissingLfePolicy::retainSeparately)
            {
                result.sourceMapping[(size_t) input] = ChannelMappingKind::separateLfe;
                result.separateLfeSourceIds.push_back (from.id);
                result.warnings.push_back (from.id + " must be routed separately; it is absent from the directional downmix.");
            }
            else
            {
                result.error = "No LFE target exists for " + from.id + "; choose an LFE target or retain LFE separately.";
                break;
            }
            continue;
        }
        if (directions.empty())
        {
            result.error = "No directional target exists for " + from.id + ".";
            break;
        }
        if (options.mode == DownmixMode::stereoCompatible)
        {
            const auto centre = from.id == "FC";
            const auto leftSurround = from.id == "SL" || from.id == "BL";
            const auto rightSurround = from.id == "SR" || from.id == "BR";
            if (centre || leftSurround || rightSurround)
            {
                if (centre || leftSurround) setGain (left, input, std::sqrt (0.5));
                if (centre || rightSurround) setGain (right, input, std::sqrt (0.5));
                result.sourceMapping[(size_t) input] = ChannelMappingKind::stereoFold;
                continue;
            }
        }

        const auto vector = directionUnitVector (from);
        std::vector<double> weights (directions.size(), 0.0);
        bool coincident = false;
        for (size_t i = 0; i < directions.size(); ++i)
            if (dot (vector, directions[i]) > 1.0 - 1.0e-10)
            {
                weights[i] = 1.0;
                coincident = true;
            }
        if (coincident)
        {
            normaliseEnergy (weights);
            result.sourceMapping[(size_t) input] = ChannelMappingKind::panned;
        }
        else if (horizontal && panHorizontal (directions, vector, weights))
        {
            result.sourceMapping[(size_t) input] = std::abs (vector[2]) > 1.0e-8
                ? ChannelMappingKind::horizontalProjection : ChannelMappingKind::panned;
            if (std::abs (vector[2]) > 1.0e-8)
                result.warnings.push_back (from.id + " height is projected onto the horizontal target layout.");
        }
        else if (! horizontal && pan3d (directions, vector, weights))
            result.sourceMapping[(size_t) input] = ChannelMappingKind::panned;
        else
        {
            nearest (directions, vector, weights);
            result.sourceMapping[(size_t) input] = ChannelMappingKind::nearestDirection;
            result.warnings.push_back (from.id + " is outside target angular coverage; nearest-direction equal-power fallback is used.");
        }
        for (size_t i = 0; i < weights.size(); ++i)
            setGain (directionalIndices[i], input, weights[i]);
    }
    if (! result.error.empty())
    {
        result.gains.clear();
        result.sourceMapping.clear();
        result.separateLfeSourceIds.clear();
        result.warnings.clear();
        return result;
    }
    for (int output = 0; output < result.targetCount; ++output)
    {
        double sum = 0.0;
        for (int input = 0; input < result.sourceCount; ++input)
            sum += std::abs ((double) result.gain (output, input));
        result.coherentPeakGain = std::max (result.coherentPeakGain, sum);
    }
    return result;
}
}
