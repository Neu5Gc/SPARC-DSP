#pragma once
#include "Measurements/RoomCorrectionSmoothing.h"
#include <array>
#include <cmath>
#include <limits>

namespace xtc::measurements
{
/** Offline RC conditioning on uniform log-frequency quadrature. The returned
    axis is unchanged; complex phase is deliberately outside this operation.
    Unlike smoothRoomCorrectionSpectrum, dense linear FFT bins do not receive
    proportionally greater weight. directReference changes only kernel accuracy,
    not the quadrature, bandwidth or audible conditioning policy. */
inline std::vector<double> smoothRoomCorrectionLogSpectrum (
    const std::vector<double>& frequencies, const std::vector<double>& values,
    FractionalOctaveSmoothingMode mode, double minimumFrequency, bool adaptive,
    const std::function<bool()>& cancel = {}, bool directReference = false,
    size_t outputEnd = (size_t) -1)
{
    if (frequencies.size() != values.size() || ! std::isfinite (minimumFrequency)
        || minimumFrequency < 0 || (int) mode < (int) FractionalOctaveSmoothingMode::off
        || (int) mode > (int) FractionalOctaveSmoothingMode::octave3) return {};
    const auto cancelled = [&] { return cancel && cancel(); };
    for (size_t i = 0; i < frequencies.size(); ++i)
    {
        if ((i & 255U) == 0 && cancelled()) return {};
        if (! std::isfinite (frequencies[i]) || frequencies[i] < 0
            || ! std::isfinite (values[i])
            || (i > 0 && frequencies[i] <= frequencies[i - 1])) return {};
    }
    auto result = values;
    const auto end = std::min (outputEnd, values.size());
    const auto requestedDivisor = smoothingOctaveDivisor (mode);
    if (cancelled()) return {};
    if (end == 0 || frequencies.size() < 2 || frequencies.back() <= 1.0
        || (! adaptive && requestedDivisor == 0)) return result;

    constexpr double pointsPerOctave = 1536.0;
    constexpr double fwhm = 2.3548200450309493;
    // A finite lower support is necessary for DC. The existing minimum-frequency
    // policy clamps the output centre, not the source support of the kernel.
    const auto lowLog = std::log2 (std::max (1.0, frequencies.front()));
    const auto highLog = std::log2 (frequencies.back());
    const auto origin = std::floor (lowLog * pointsPerOctave) / pointsPerOctave;
    const auto cells = std::ceil ((highLog - origin) * pointsPerOctave);
    if (! std::isfinite (cells) || cells < 0 || cells > 131070) return {};
    const auto size = (size_t) cells + 1;
    std::vector<double> source (size), filtered (size);
    size_t right = 1;
    for (size_t i = 0; i < size; ++i)
    {
        if ((i & 255U) == 0 && cancelled()) return {};
        const auto f = std::exp2 (std::min (highLog, origin + i / pointsPerOctave));
        while (right + 1 < frequencies.size() && frequencies[right] < f) ++right;
        const auto left = right - 1;
        const auto alpha = std::clamp ((f - frequencies[left])
            / (frequencies[right] - frequencies[left]), 0.0, 1.0);
        source[i] = values[left] * (1.0 - alpha) + values[right] * alpha;
    }
    const auto centerPosition = [&] (double f)
    {
        const auto center = std::clamp (std::max ({ 1.0, minimumFrequency, f }),
                                       std::exp2 (lowLog), frequencies.back());
        return std::clamp ((std::log2 (center) - origin) * pointsPerOctave,
                           0.0, (double) size - 1.0);
    };
    const auto first = (size_t) std::floor (centerPosition (frequencies.front()));
    const auto last = std::min (size - 1, (size_t) std::ceil (centerPosition (frequencies[end - 1])));
    constexpr size_t tableSize = 4096;
    std::array<double, tableSize + 1> kernel {};
    if (! directReference)
        for (size_t i = 0; i <= tableSize; ++i)
        { const auto u = 3.0 * i / tableSize; kernel[i] = std::exp (-0.5 * u * u); }
    for (size_t i = first; i <= last; ++i)
    {
        if ((i & 31U) == 0 && cancelled()) return {};
        const auto center = std::exp2 (origin + i / pointsPerOctave);
        const auto divisor = adaptive
            ? std::min (requestedDivisor > 0 ? requestedDivisor : 12.0,
                        rcStableSmoothingDivisor (center)) : requestedDivisor;
        const auto sigma = pointsPerOctave / (fwhm * divisor);
        const auto radius = (size_t) std::floor (3.0 * sigma);
        double sum = 0, weights = 0;
        for (size_t j = i > radius ? i - radius : 0; j <= std::min (size - 1, i + radius); ++j)
        {
            const auto u = std::abs ((double) j - i) / sigma;
            double w;
            if (directReference) w = std::exp (-0.5 * u * u);
            else
            {
                const auto position = u * (tableSize / 3.0);
                const auto k = std::min (tableSize - 1, (size_t) position);
                w = kernel[k] + (kernel[k + 1] - kernel[k]) * (position - k);
            }
            sum += source[j] * w; weights += w;
        }
        filtered[i] = weights > 0 ? sum / weights : source[i];
        if (! std::isfinite (filtered[i])) return {};
    }
    for (size_t i = 0; i < end; ++i)
    {
        if ((i & 255U) == 0 && cancelled()) return {};
        const auto position = centerPosition (frequencies[i]);
        const auto left = std::min (last, (size_t) position);
        const auto rightGrid = std::min (last, left + 1);
        const auto alpha = position - left;
        result[i] = filtered[left] * (1.0 - alpha) + filtered[rightGrid] * alpha;
    }
    if (cancelled()) return {};
    return result;
}
} // namespace xtc::measurements
