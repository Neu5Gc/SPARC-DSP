#pragma once
#include "SceneFrames.h"
#include <cmath>
#include <limits>
#include <span>
#include <stdexcept>

namespace xtc::avr
{
// Shared with JocDecoder's bounded C ABI; all values use the decoded source clock.
struct ObjectEvent
{
    std::uint64_t sample;
    std::uint32_t source, ramp, flags, zones;
    double x, y, z, gain, width, depth, height, divergence, priority;
};
static_assert(sizeof(ObjectEvent) == 96);

class ObjectTimeline
{
public:
    void process(std::uint64_t first, std::span<const float> pcm,
                 std::span<const ObjectEvent> events, std::span<Frame> output)
    {
        if (first != expected || output.empty() || output.size() > 1536
            || pcm.size() != output.size() * 16 || first > UINT64_MAX - output.size())
            throw std::runtime_error("Object PCM clock/count mismatch.");
        auto previous = first;
        for (const auto& e : events)
        {
            if (e.source >= 16 || e.ramp > 2048 || e.sample < previous
                || e.sample >= first + output.size() || (e.flags & ~3u)
                || bool(e.flags & 2u) != (e.source == 0) || e.zones != 63
                || e.width != 0 || e.depth != 0 || e.height != 0 || e.divergence != 0
                || !finiteFloat(e.x) || !finiteFloat(e.y) || !finiteFloat(e.z)
                || !finiteFloat(e.gain) || e.gain < 0 || !std::isfinite(e.priority))
                throw std::runtime_error("Invalid or unsupported object event.");
            previous = e.sample;
        }
        size_t event = 0;
        for (size_t n = 0; n < output.size(); ++n)
        {
            while (event < events.size() && events[event].sample == first + n)
            {
                const auto& e = events[event++];
                auto& r = ramps[e.source];
                r.target = {float(e.x), float(e.y), float(e.z), float(e.flags & 1 ? e.gain : 0)};
                if (!r.known)
                {
                    // A dynamic object's initial pose is installed immediately;
                    // its first ramp starts from silent, not from the room centre.
                    r.value = r.target;
                    if (e.source != 0 && e.ramp) r.value.gain = 0;
                    r.known = true;
                }
                r.remaining = e.ramp;
                if (!r.remaining) r.value = r.target;
                else
                {
                    const auto k = 1.f / float(r.remaining);
                    r.step = {(r.target.x-r.value.x)*k, (r.target.y-r.value.y)*k,
                              (r.target.z-r.value.z)*k, (r.target.gain-r.value.gain)*k};
                }
            }
            auto& f = output[n]; f = {}; f.objects = true;
            for (unsigned ch = 0; ch < 16; ++ch)
            {
                auto& r = ramps[ch];
                const auto sample = pcm[n * 16 + ch];
                if (!std::isfinite(sample)) throw std::runtime_error("Nonfinite object PCM.");
                f[ch] = sample;
                // Missing new metadata means retain state; before the first
                // event the default point has zero gain and is inaudible.
                f.points[ch] = r.value;
                if (r.remaining)
                {
                    r.value.x += r.step.x; r.value.y += r.step.y;
                    r.value.z += r.step.z; r.value.gain += r.step.gain;
                    if (!--r.remaining) r.value = r.target;
                }
            }
        }
        expected += output.size();
    }
private:
    static bool finiteFloat(double v) noexcept
    { return std::isfinite(v) && std::abs(v) <= std::numeric_limits<float>::max(); }
    struct Ramp { ObjectPoint value, target, step; unsigned remaining=0; bool known=false; };
    std::array<Ramp,16> ramps{};
    std::uint64_t expected=0;
};
}
