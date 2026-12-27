#pragma once

#include <cstdint>

namespace xtc::project_open
{
enum class Exit { failure, newerEdit };

constexpr bool restoreOnExit (Exit reason, bool devicesChanged, bool hasSnapshot) noexcept
{
    return reason == Exit::failure && devicesChanged && hasSnapshot;
}

struct Warmup
{
    double deadline = 0, progressDeadline = 0;
    std::uint64_t lastSamples = 0;

    void start (double now, std::uint64_t samples, double delayMs) noexcept
    {
        deadline = now + delayMs + 15000.0;
        progressDeadline = now + 3000.0;
        lastSamples = samples;
    }

    bool failed (double now, std::uint64_t samples, bool running) noexcept
    {
        if (! running || now >= deadline)
            return true;
        if (samples != lastSamples)
        {
            lastSamples = samples;
            progressDeadline = now + 3000.0;
        }
        return now >= progressDeadline;
    }
};
}
