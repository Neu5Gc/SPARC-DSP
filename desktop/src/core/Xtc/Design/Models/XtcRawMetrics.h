#pragma once

#include <array>

namespace xtc::design
{
enum class SpeakerTestState
{
    inPhase = 0,
    antiPhase,
    uncorrelated
};

struct XtcRawMetrics
{
    std::array<double, 2> aDb {};
    std::array<std::array<double, 2>, 3> cDb {};
    std::array<double, 2> dDb {};
};
} // namespace xtc::design
