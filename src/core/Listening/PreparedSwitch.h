#pragma once

#include "Listening.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <span>

namespace sparc::listening
{
// One owner. Feed all routes in a fixed order, aligned in time and level.
// Only the gains change here. No rendering, allocation or device access.
class PreparedSwitch
{
public:
    [[nodiscard]] bool prepare(std::size_t routes, std::size_t channels,
                               std::size_t maxFrames, std::size_t fadeFrames,
                               std::size_t initial = 0) noexcept
    {
        if (!routes || routes > gains.size() || initial >= routes || !channels
            || channels > 16 || !maxFrames || !fadeFrames)
            return false;
        routeCount = routes;
        channelCount = channels;
        capacity = maxFrames;
        duration = fadeFrames;
        first = initial;
        reset();
        return true;
    }

    void reset() noexcept
    {
        target = first;
        settle();
    }

    // Read [offset, offset + frames) of every route. Write [0, frames) of a
    // separate output. A rejected block changes neither output nor fade state.
    [[nodiscard]] bool process(std::span<const Audio> routes, Audio& output,
                               std::size_t selected, std::size_t frames,
                               std::size_t offset = 0) noexcept
    {
        if (routes.size() != routeCount || selected >= routeCount || !frames
            || frames > capacity || output.size() != channelCount)
            return false;
        for (const auto& channel : output)
            if (channel.size() < frames) return false;
        for (const auto& route : routes)
        {
            if (&route == &output || route.size() != channelCount) return false;
            for (const auto& channel : route)
            {
                if (offset > channel.size() || frames > channel.size() - offset) return false;
                for (std::size_t i = 0; i < frames; ++i)
                    if (!std::isfinite(channel[offset + i])) return false;
            }
        }

        if (selected != target)
        {
            // Retarget from the previous frame's entire mix, including any
            // earlier routes still fading out. Do not restart a repeated request.
            start = gains;
            target = selected;
            elapsed = 0;
        }
        for (std::size_t i = 0; i < frames; ++i)
        {
            if (elapsed < duration && ++elapsed == duration) settle();
            if (elapsed == duration)
            {
                for (std::size_t c = 0; c < channelCount; ++c)
                    std::copy_n(routes[target][c].data() + offset + i, frames - i,
                                output[c].data() + i);
                break;
            }
            const double fraction = double(elapsed) / double(duration);
            for (std::size_t r = 0; r < routeCount; ++r)
                gains[r] = (1. - fraction) * start[r];
            gains[target] += fraction;
            for (std::size_t c = 0; c < channelCount; ++c)
            {
                double sample = 0;
                for (std::size_t r = 0; r < routeCount; ++r)
                    sample += gains[r] * routes[r][c][offset + i];
                output[c][i] = float(sample);
            }
        }
        return true;
    }

private:
    void settle() noexcept
    {
        gains = {};
        gains[target] = 1.;
        elapsed = duration;
    }

    std::array<double, 4> gains{}, start{};
    std::size_t routeCount = 0, channelCount = 0, capacity = 0, duration = 0;
    std::size_t first = 0, target = 0, elapsed = 0;
};
}
