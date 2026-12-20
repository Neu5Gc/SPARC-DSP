#pragma once

#include <array>
#include <complex>
#include <cstddef>
#include <functional>
#include <vector>

namespace xtc::generation
{
struct Settings;

namespace math
{
// Row-major 2 x 2 matrices. Plant rows are ears, filter rows are speakers.
using Complex = std::complex<double>;
using Matrix = std::array<Complex, 4>;
using Spectrum = std::vector<Matrix>;
using Impulses = std::array<std::vector<double>, 4>;
Spectrum spectrumFromImpulses (const Impulses&, std::size_t fftSize);

inline constexpr int sampleRate = 48000;
inline constexpr int matrixTaps = 3840;
inline constexpr int finalTaps = 4096;

struct RacePath
{
    double gain = 0.0;
    double delayUs = 0.0;
};

struct PointSolution
{
    // Only keep taps that can contribute for a legal delay. Time zero is at
    // matrixTaps-1. This keeps a tracking bank independent of the BRIR length.
    Impulses support;
    double lambda = 0.0;
    std::array<RacePath, 2> paths;
};

PointSolution solvePoint (const Spectrum& plant, const Settings&, const std::function<bool()>& cancelled);
int suggestedDelay (const PointSolution&, int minimum, int maximum);
Impulses renderPoint (const PointSolution&, int delay);
std::vector<Complex> lowPassSpectrum (std::size_t fftSize);
} // namespace math
} // namespace xtc::generation
