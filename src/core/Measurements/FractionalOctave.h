#pragma once
#include <cmath>
#include <vector>

namespace xtc
{
enum class FractionalOctaveSmoothingMode
{
    off = 0,
    octave48,
    octave24,
    octave12,
    octave6,
    octave3
};

inline double smoothingOctaveDivisor (FractionalOctaveSmoothingMode mode) noexcept
{
    switch (mode)
    {
        case FractionalOctaveSmoothingMode::octave48: return 48.0;
        case FractionalOctaveSmoothingMode::octave24: return 24.0;
        case FractionalOctaveSmoothingMode::octave12: return 12.0;
        case FractionalOctaveSmoothingMode::octave6:  return 6.0;
        case FractionalOctaveSmoothingMode::octave3:  return 3.0;
        case FractionalOctaveSmoothingMode::off:
        default: return 0.0;
    }
}
} // namespace xtc
