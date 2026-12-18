// SPDX-License-Identifier: AGPL-3.0-only
#pragma once

#include <array>
#include <cmath>
#include <cstdint>
#include <numbers>

namespace sparc::objects
{
// Positions are normalized panning controls. Height zero is the listener plane.
struct Point
{
    float right = .5f, back = .5f, height = 0;
    bool operator==(const Point&) const = default;
};
inline constexpr unsigned slots = 20;
using Positions = std::array<Point, slots>;
using Samples = std::array<float, slots>;
using Bed = std::array<float, 12>;
enum Speaker : unsigned { FL, FR, C, LFE, SL, SR, BL, BR, TFL, TFR, TBL, TBR };

// One target per interval. Slots have stable identities until deactivated.
// Do not restart a ramp just because the host splits its audio callback.
class Motion
{
public:
    void reset() noexcept { *this = {}; }
    bool begin(std::uint32_t active, const Positions& targets, unsigned samples) noexcept
    {
        if (!samples || active >> slots || remaining) return false;
        for (unsigned i = 0; i < slots; ++i)
            if (active & (1u << i))
            {
                const auto& p = targets[i];
                if (!(p.right >= 0 && p.right <= 1 && p.back >= 0 && p.back <= 1
                      && p.height >= 0 && p.height <= 1)) return false;
            }
        for (unsigned i = 0; i < slots; ++i)
        {
            const unsigned bit = 1u << i;
            from[i] = (active & mask & bit) ? to[i] : targets[i];
            to[i] = (active & bit) ? targets[i] : Point{};
        }
        mask = active;
        remaining = length = samples;
        return true;
    }
    bool next(Positions& points) noexcept
    {
        if (!remaining) return false;
        --remaining;
        const float k = float(length - remaining) / float(length);
        for (unsigned i = 0; i < slots; ++i)
        {
            const auto& a = from[i];
            const auto& b = to[i];
            points[i] = !remaining || !(mask & (1u << i)) || a == b ? b :
                Point{std::lerp(a.right, b.right, k), std::lerp(a.back, b.back, k),
                      std::lerp(a.height, b.height, k)};
        }
        return true;
    }
    std::uint32_t activeMask() const noexcept { return mask; }

private:
    Positions from{}, to{};
    std::uint32_t mask = 0;
    unsigned remaining = 0, length = 0;
};

// Direction is undefined at the listener. Blend to front centre over the
// inner fifth of the room radius instead of flipping sides in one sample.
inline float directionalWeight(Point p) noexcept
{
    const float x = 2 * p.right - 1, y = 2 * p.back - 1;
    const float r = 5 * std::sqrt(x*x + y*y + p.height*p.height);
    return r < 1 ? r : 1.f;
}

// Constant power within each layer and between layers. No automatic attenuation,
// clipping, bass management or additional LFE signal. The centre defaults to C.
inline Bed gains(Point p) noexcept
{
    Bed result{};
    if (!(p.right >= 0 && p.right <= 1 && p.back >= 0 && p.back <= 1
          && p.height >= 0 && p.height <= 1)) return result;
    const auto pair = [](float t) {
        constexpr float halfPi = std::numbers::pi_v<float> / 2;
        return std::array<float,2>{t == 1 ? 0.f : std::cos(t * halfPi), std::sin(t * halfPi)};
    };
    const auto layer = pair(p.height);
    const float x = p.right * 2 - 1, y = 1 - p.back * 2;
    const float angle = x == 0 && y == 0 ? 0.f :
        std::atan2(std::abs(x), y) * (180.f / std::numbers::pi_v<float>);
    const bool left = x < 0;
    const Speaker ring[]{C, left ? FL : FR, left ? SL : SR, left ? BL : BR, left ? BR : BL};
    constexpr float at[]{0, 30, 90, 150, 210};
    unsigned j = 0;
    while (j < 3 && angle > at[j + 1]) ++j;
    const auto floor = pair((angle - at[j]) / (at[j + 1] - at[j]));
    result[ring[j]] = layer[0] * floor[0];
    result[ring[j + 1]] = layer[0] * floor[1];
    const auto lr = pair(p.right), fb = pair(p.back);
    result[TFL] = layer[1] * fb[0] * lr[0];
    result[TFR] = layer[1] * fb[0] * lr[1];
    result[TBL] = layer[1] * fb[1] * lr[0];
    result[TBR] = layer[1] * fb[1] * lr[1];
    const float directional = directionalWeight(p);
    if (directional < 1)
    {
        for (auto& g : result) g *= directional;
        result[C] += 1 - directional;
        float power = 0;
        for (float g : result) power += g*g;
        const float scale = 1 / std::sqrt(power);
        for (auto& g : result) g *= scale;
    }
    return result;
}

class Renderer
{
public:
    void reset() noexcept { motion.reset(); known = 0; }
    bool begin(std::uint32_t mask, const Positions& targets, unsigned samples) noexcept
    {
        return motion.begin(mask, targets, samples);
    }
    // The caller supplies one sample of each source and the existing bed.
    // No output or timeline advance on invalid input.
    bool mix(const Samples& input, Bed& bed) noexcept
    {
        const auto mask = motion.activeMask();
        for (float v : bed) if (!std::isfinite(v)) return false;
        for (unsigned i = 0; i < slots; ++i)
            if ((mask & (1u << i)) && !std::isfinite(input[i])) return false;
        Positions points;
        const auto previous = motion;
        if (!motion.next(points)) return false;
        Bed mixed = bed;
        for (unsigned i = 0; i < slots; ++i)
        {
            const auto bit = 1u << i;
            if (!(mask & bit) || input[i] == 0) continue;
            if (!(known & bit) || !(last[i] == points[i]))
            {
                last[i] = points[i];
                weights[i] = gains(points[i]);
                known |= bit;
            }
            for (unsigned c = 0; c < mixed.size(); ++c)
                mixed[c] += weights[i][c] * input[i];
        }
        for (float v : mixed)
            if (!std::isfinite(v)) { motion = previous; return false; }
        bed = mixed;
        return true;
    }

private:
    Motion motion;
    Positions last{};
    std::array<Bed, slots> weights{};
    std::uint32_t known = 0;
};
} // namespace sparc::objects
