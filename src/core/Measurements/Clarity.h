#pragma once
#include <cmath>
#include <optional>
#include <span>

namespace xtc::measurements
{
// Broadband diagnostic over the recorded support, excluding the pre-arrival prefix.
// With 48 kHz data use 2400 samples for C50 or 3840 for C80.
inline std::optional<double> clarityDb(std::span<const float> ir, std::size_t direct,
                                       std::size_t earlySamples)
{
    if (direct >= ir.size() || earlySamples == 0 || earlySamples >= ir.size() - direct)
        return {};
    double early = 0, late = 0;
    for (std::size_t i = direct; i < ir.size(); ++i)
    {
        const double sample = ir[i];
        if (!std::isfinite(sample)) return {};
        (i - direct < earlySamples ? early : late) += sample * sample;
    }
    if (early == 0 || late == 0) return {};
    return 10 * std::log10(early / late);
}
}
