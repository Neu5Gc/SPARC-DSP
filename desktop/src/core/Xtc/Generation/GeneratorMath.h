#pragma once
#include <array>
#include <complex>
#include <cstddef>
#include <vector>

namespace xtc::generation::math
{
// Analysis only. Retain the ordinary four-path FFT used for BRIR spectra.
using Complex = std::complex<double>;
using Matrix = std::array<Complex, 4>;
using Spectrum = std::vector<Matrix>;
using Impulses = std::array<std::vector<double>, 4>;
Spectrum spectrumFromImpulses (const Impulses&, std::size_t fftSize);
}
