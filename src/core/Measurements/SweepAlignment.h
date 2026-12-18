#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <vector>
#include <numbers>
#include <optional>
#include <limits>
#include <span>
#include <cstdint>
#include <string>
#include <string_view>
namespace xtc::measurements::detail
{
// Offline finite-support affine interpolation shared with Layout recovery.
class CommonClockSampler
{
public:
    explicit CommonClockSampler (double ratio) : cutoff (.96 * std::min (1.0, 1.0 / ratio))
    {
        for (int phase = 0; phase <= phases; ++phase)
        {
            double sum = 0.0;
            const double fraction = (double) phase / phases;
            for (int tap = 0; tap < taps; ++tap)
            {
                const double distance = tap - 31 - fraction;
                const double x = std::numbers::pi * distance * cutoff;
                const double window = .42 + .5 * std::cos (std::numbers::pi * distance / 32)
                    + .08 * std::cos (2 * std::numbers::pi * distance / 32);
                const double value = cutoff * (std::abs (x) < 1.0e-12 ? 1.0 : std::sin (x) / x) * window;
                kernels[(size_t) phase][(size_t) tap] = value; sum += value;
            }
            for (auto& value : kernels[(size_t) phase]) value /= sum;
        }
    }
    double sample (const std::vector<float>& channel, double position) const
    {
        const auto index = (size_t) std::floor (position);
        const double fractional = (position - index) * phases;
        const auto phase = (size_t) std::min (phases - 1, (int) fractional);
        const double blend = fractional - phase;
        double value = 0.0;
        for (int tap = 0; tap < taps; ++tap)
            value += channel[index - 31 + (size_t) tap]
                * (kernels[phase][(size_t) tap] * (1 - blend) + kernels[phase + 1][(size_t) tap] * blend);
        return value;
    }
private:
    static constexpr int phases = 1024, taps = 64;
    double cutoff;
    // Heap workspace rather than a half-megabyte thread stack object.
    std::vector<std::array<double, taps>> kernels = std::vector<std::array<double, taps>> (phases + 1);
};
}

namespace xtc::measurements
{
struct GainInterval
{
    std::uint64_t start, length;
    double gain;
};

// Half-open playback spans. Subtraction avoids overflow at the end of a recording.
inline double excitationGainAt(std::span<const GainInterval> spans, std::uint64_t sample)
{
    for (const auto& span : spans)
        if (sample >= span.start && sample - span.start < span.length)
            return span.gain;
    return 0;
}

enum class OutputRole { speaker, subwoofer, headphones, tactile, unused };
struct MeasurementOutput
{
    unsigned channel; // one-based physical output
    OutputRole role;
    std::string position;
    double azimuthDegrees, elevationDegrees;
    bool active;
};

// Keep the assigned positions and sparse physical channels. Never infer a layout from its size.
inline std::vector<MeasurementOutput> speakerOutputs(std::span<const MeasurementOutput> applied)
{
    std::vector<MeasurementOutput> selected;
    for (const auto& x : applied)
    {
        if (!x.active || (x.role != OutputRole::speaker && x.role != OutputRole::subwoofer))
            continue;
        if (!x.channel || x.position.empty() || !std::isfinite(x.azimuthDegrees)
            || !std::isfinite(x.elevationDegrees) || std::abs(x.elevationDegrees) > 90
            || std::any_of(selected.begin(), selected.end(), [&](const auto& y) {
                return x.channel == y.channel || x.position == y.position;
            }))
            return {};
        selected.push_back(x);
    }
    return selected;
}

// The control thread captures this snapshot from the applied playback
// configuration, then checks the actual device again after opening it.
// Physical numbers are one-based. Never substitute compact channel indices.
struct MeasurementRoute
{
    std::string deviceId;
    std::vector<unsigned> activeChannels;
    std::vector<MeasurementOutput> speakers;

    [[nodiscard]] static std::optional<MeasurementRoute> capture(
        std::string_view device, std::span<const unsigned> active,
        std::span<const MeasurementOutput> applied, bool playbackApplied, bool headphones)
    {
        if (!playbackApplied || headphones || device.empty() || active.empty()) return {};
        MeasurementRoute route{std::string(device), {active.begin(), active.end()}, speakerOutputs(applied)};
        auto& channels = route.activeChannels;
        std::sort(channels.begin(), channels.end());
        if (channels.front() == 0 || std::adjacent_find(channels.begin(), channels.end()) != channels.end())
            return {};
        bool hasSpeaker = false;
        for (const auto& s : route.speakers)
        {
            if (!std::binary_search(channels.begin(), channels.end(), s.channel)
                || std::abs(s.azimuthDegrees) > 180 || s.position.starts_with("SPK")
                || s.position.find_first_not_of(" \t\r\n") == std::string::npos)
                return {};
            if (std::count_if(applied.begin(), applied.end(), [&](const auto& o)
                {return o.active && o.channel == s.channel;}) != 1) return {};
            hasSpeaker |= s.role == OutputRole::speaker;
        }
        if (!hasSpeaker) return {};
        return route;
    }

    [[nodiscard]] bool matches(std::string_view device, std::span<const unsigned> active,
                               std::span<const MeasurementOutput> applied,
                               bool playbackApplied, bool headphones) const
    {
        const auto now = capture(device, active, applied, playbackApplied, headphones);
        return now && now->deviceId == deviceId && now->activeChannels == activeChannels
            && std::equal(speakers.begin(), speakers.end(), now->speakers.begin(), now->speakers.end(),
                [](const auto& a, const auto& b)
                {
                    return a.channel == b.channel && a.role == b.role && a.position == b.position
                        && a.azimuthDegrees == b.azimuthDegrees && a.elevationDegrees == b.elevationDegrees;
                });
    }
};

struct MarkerPair
{
    double first, last; // deconvolved peak positions on one captured channel
    double quality;     // positive confidence for the complete pair
};

struct SweepClock
{
    double anchor, ratio; // native samples per playback sample
    std::size_t channel;
    static bool validRatio(double r) { return std::isfinite(r) && std::abs(r - 1) <= .000400000001; }

    // Only the physical interval is scaled. The inverse-filter delay is a fixed sample count.
    double expectedPeak(double playbackInterval, std::size_t targetLength) const
    {
        return anchor + playbackInterval * ratio + double(targetLength / 2);
    }
};

inline std::optional<SweepClock> findSweepClock(std::span<const MarkerPair> pairs,
                                                double playbackInterval, std::size_t markerLength)
{
    if (!std::isfinite(playbackInterval) || playbackInterval <= 0 || !markerLength)
        return {};
    std::optional<SweepClock> best;
    double quality = 0;
    for (std::size_t i = 0; i < pairs.size(); ++i)
    {
        const auto& pair = pairs[i];
        const double ratio = (pair.last - pair.first) / playbackInterval;
        const double anchor = pair.first - double(markerLength / 2);
        if (!SweepClock::validRatio(ratio) || anchor < 0
            || !std::isfinite(pair.quality) || pair.quality <= quality)
            continue;
        best = SweepClock {anchor, ratio, i};
        quality = pair.quality;
    }
    return best;
}

// Offline only. Keep one map for every channel to avoid independently recentering the ears.
inline std::vector<std::vector<float>> alignSweepClock(
    const std::vector<std::vector<float>>& input, const SweepClock& clock)
{
    if (input.empty() || clock.channel >= input.size() || !std::isfinite(clock.anchor)
        || clock.anchor < 0 || clock.anchor >= input.front().size() || !SweepClock::validRatio(clock.ratio))
        return {};
    const auto count = input.front().size();
    for (const auto& channel : input)
        if (channel.size() != count || !std::all_of(channel.begin(), channel.end(),
                [](float v) { return std::isfinite(v); }))
            return {};
    if (clock.ratio == 1) return input;
    if (count < 64) return {};
    const detail::CommonClockSampler sampler(clock.ratio);
    std::vector<std::vector<float>> out(input.size(), std::vector<float>(count));
    for (std::size_t n = 0; n < count; ++n)
    {
        const double source = clock.anchor + (double(n) - clock.anchor) * clock.ratio;
        if (source < 31 || source >= double(count - 32)) continue;
        for (std::size_t c = 0; c < input.size(); ++c)
        {
            const double value = sampler.sample(input[c], source);
            if (std::abs(value) > std::numeric_limits<float>::max()) return {};
            out[c][n] = float(value);
        }
    }
    return out;
}
}
