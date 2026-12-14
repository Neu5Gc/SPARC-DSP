#pragma once
#include "FractionalOctave.h"
#include <algorithm>
#include <array>
#include <functional>
#include <limits>

namespace xtc::measurements
{
// Offline RC only. Preserve the existing linear-FFT-bin weighted, 3-sigma
// Gaussian. Log-grid cells accumulate both numerator and sample count; simply
// resampling dB on a log axis would change this weighting. All phase stays on
// the original FFT axis. Direct evaluation remains the numerical oracle.
inline double rcStableSmoothingDivisor (double f)
{
    if (f <= 200) return 24;
    if (f < 2000) return 24 - 12 * std::log2 (f / 200) / std::log2 (10.0);
    if (f < 8000) return 12 - 6 * std::log2 (f / 2000) / 2;
    return 6;
}
inline std::vector<double> smoothRoomCorrectionSpectrum (
    const std::vector<double>& frequencies, const std::vector<double>& values,
    FractionalOctaveSmoothingMode mode, double minimumFrequency, bool stable,
    const std::function<bool()>& cancel = {}, bool directReference = false,
    size_t outputEnd = (size_t) -1)
{
    if (frequencies.size() != values.size()
        || mode < FractionalOctaveSmoothingMode::off
        || mode > FractionalOctaveSmoothingMode::octave3) return {};
    auto result = values;
    const auto end = std::min (outputEnd, values.size());
    const auto fixedDivisor = smoothingOctaveDivisor (mode);
    if (end == 0 || (! stable && fixedDivisor == 0)) return result;
    bool cancellationLatched = false;
    const auto cancelled = [&] { cancellationLatched = cancellationLatched || (cancel && cancel()); return cancellationLatched; };
    if (! std::isfinite (minimumFrequency) || minimumFrequency < 0) return {};
    for (size_t i = 0; i < frequencies.size(); ++i)
    {
        if ((i & 255U) == 0 && cancelled()) return {};
        if (! std::isfinite (frequencies[i]) || frequencies[i] < 0 || ! std::isfinite (values[i])
            || (i > 0 && frequencies[i] <= frequencies[i - 1])) return {};
    }
    constexpr double fwhm = 2.3548200450309493;
    const auto divisorAt = [&] (double f) { return stable ? rcStableSmoothingDivisor (f) : fixedDivisor; };
    const auto exact = [&] (double center, double fallback)
    {
        const auto sigma = 1.0 / (fwhm * divisorAt (center));
        const auto first = std::lower_bound (frequencies.begin(), frequencies.end(), center * std::exp2 (-3 * sigma));
        const auto last = std::upper_bound (frequencies.begin(), frequencies.end(), center * std::exp2 (3 * sigma));
        double sum = 0, count = 0;
        for (auto it = first; it != last; ++it)
        {
            const auto i = (size_t) (it - frequencies.begin());
            if ((i & 255U) == 0 && cancelled()) return fallback;
            const auto u = std::log2 (std::max ({ 1.0, minimumFrequency, *it }) / center) / sigma;
            const auto w = std::exp (-.5 * u * u);
            sum += w * values[i]; count += w;
        }
        return count > 0 ? sum / count : std::numeric_limits<double>::quiet_NaN();
    };
    // Critical bass/null protection and the minimum-frequency clamp are direct.
    // Small spectra also stay direct; there is no advantage in building a grid.
    const auto exactLimit = directReference || frequencies.size() <= 8193
        ? frequencies.back() : std::max (700.0, minimumFrequency * 1.5);
    size_t next = 0;
    double previousCenter = -1, previousValue = 0;
    for (; next < end && frequencies[next] <= exactLimit; ++next)
    {
        if ((next & 31U) == 0 && cancelled()) return {};
        const auto center = std::max ({ 1.0, minimumFrequency, frequencies[next] });
        if (center != previousCenter) { previousValue = exact (center, values[next]); previousCenter = center; }
        // A narrow window on a short FFT may contain no source bin. The
        // original algorithm then keeps EACH output's own unsmoothed value.
        result[next] = std::isfinite (previousValue) ? previousValue : values[next];
    }
    if (cancelled()) return {};
    if (next == end) return result;
    constexpr double pointsPerOctave = 1536;
    const auto gridSize = (size_t) std::ceil (std::log2 (std::max (1.0, frequencies.back())) * pointsPerOctave) + 2;
    std::vector<double> sums (gridSize), counts (gridSize), smoothed (gridSize);
    for (size_t i = 0; i < values.size(); ++i)
    {
        if ((i & 255U) == 0 && cancelled()) return {};
        const auto position = std::log2 (std::max (1.0, frequencies[i])) * pointsPerOctave;
        const auto left = (size_t) position; const auto alpha = position - left;
        sums[left] += values[i] * (1 - alpha); counts[left] += 1 - alpha;
        sums[left + 1] += values[i] * alpha; counts[left + 1] += alpha;
    }
    // Linear interpolation of exp(-u^2/2), u in [0,3], avoids millions of exp
    // evaluations. This table affects weights only, never phase or FFT size.
    constexpr size_t tableSize = 4096;
    std::array<double, tableSize + 1> kernel;
    for (size_t i = 0; i <= tableSize; ++i) { const auto u = 3.0 * i / tableSize; kernel[i] = std::exp (-.5 * u * u); }
    const auto firstGrid = (size_t) std::floor (std::log2 (frequencies[next]) * pointsPerOctave);
    const auto lastGrid = std::min (gridSize - 1, (size_t) std::ceil (std::log2 (frequencies[end - 1]) * pointsPerOctave));
    for (size_t i = firstGrid; i <= lastGrid; ++i)
    {
        if ((i & 31U) == 0 && cancelled()) return {};
        const auto sigma = pointsPerOctave / (fwhm * divisorAt (std::exp2 (i / pointsPerOctave)));
        const auto radius = (size_t) std::floor (3 * sigma);
        double sum = 0, count = 0;
        for (size_t j = i > radius ? i - radius : 0; j <= std::min (gridSize - 1, i + radius); ++j)
        {
            const auto position = std::abs ((double) j - i) / sigma * (tableSize / 3.0);
            const auto k = std::min (tableSize - 1, (size_t) position);
            const auto w = kernel[k] + (kernel[k + 1] - kernel[k]) * (position - k);
            sum += w * sums[j]; count += w * counts[j];
        }
        smoothed[i] = count > 0 ? sum / count : values[next];
    }
    for (size_t i = next; i < end; ++i)
    {
        if ((i & 255U) == 0 && cancelled()) return {};
        const auto position = std::log2 (frequencies[i]) * pointsPerOctave;
        const auto left = (size_t) position; const auto alpha = position - left;
        result[i] = smoothed[left] * (1 - alpha) + smoothed[left + 1] * alpha;
    }
    return result;
}
} // namespace xtc::measurements
