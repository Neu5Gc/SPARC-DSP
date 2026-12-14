#pragma once
#include <bit>
#include <cmath>
#include <stdexcept>
#include <complex>
#include <vector>

namespace acoustic::offline
{
using Complex = std::complex<double>;
constexpr double pi = 3.14159265358979323846;
// Internal helpers. Call with bounded lengths and a power-of-two transform size.
inline std::size_t nextPower(std::size_t n)
{
    if (n > (std::size_t{1} << 24)) throw std::length_error("Offline FFT exceeds size limit");
    return std::bit_ceil(n);
}

inline void fft(std::vector<Complex>& x, bool inverse = false)
{
    const auto n = x.size();
    if (!std::has_single_bit(n)) throw std::invalid_argument("Expected power-of-two FFT length");
    for (std::size_t i = 1, j = 0; i < n; ++i)
    {
        std::size_t b = n >> 1;
        for (; j & b; b >>= 1) j ^= b;
        j ^= b;
        if (i < j) std::swap(x[i], x[j]);
    }
    for (std::size_t m = 2; m <= n; m *= 2)
    {
        const auto step = std::polar(1., (inverse ? 2 : -2) * pi / m);
        for (std::size_t offset = 0; offset < n; offset += m)
        {
            Complex w = 1;
            for (std::size_t k = 0; k < m/2; ++k)
            {
                const auto a = x[offset+k], b = x[offset+k+m/2] * w;
                x[offset+k] = a + b;
                x[offset+k+m/2] = a - b;
                w *= step;
            }
        }
    }
    if (inverse) for (auto& value : x) value /= double(n);
}
}
