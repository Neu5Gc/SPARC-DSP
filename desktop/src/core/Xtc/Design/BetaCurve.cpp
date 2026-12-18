#include "BetaCurve.h"

#include <algorithm>
#include <cmath>

namespace xtc
{
namespace
{
double clampFrequency (double frequencyHz)
{
    return std::max (1.0, frequencyHz);
}
}

BetaCurve::BetaCurve()
{
    reset();
}

void BetaCurve::reset()
{
    bands = createDefaultBands();
}

const std::vector<BetaBand>& BetaCurve::getBands() const noexcept
{
    return bands;
}

void BetaCurve::setBandOffsetDb (size_t bandIndex, double offsetDb)
{
    if (bandIndex >= bands.size())
        return;

    bands[bandIndex].offsetDb = offsetDb;
}

double BetaCurve::getBandOffsetDb (size_t bandIndex) const
{
    return bandIndex < bands.size() ? bands[bandIndex].offsetDb : 0.0;
}

double BetaCurve::getInterpolatedOffsetDb (double frequencyHz) const
{
    if (bands.empty())
        return 0.0;

    const auto clampedFrequency = clampFrequency (frequencyHz);

    if (clampedFrequency <= bands.front().centreHz)
        return bands.front().offsetDb;

    if (clampedFrequency >= bands.back().centreHz)
        return bands.back().offsetDb;

    const auto upper = std::upper_bound (bands.begin(), bands.end(), clampedFrequency,
                                         [] (double value, const BetaBand& band)
                                         {
                                             return value < band.centreHz;
                                         });

    const auto upperIndex = static_cast<size_t> (std::distance (bands.begin(), upper));
    const auto lowerIndex = upperIndex - 1;

    const auto lowFrequencyLog = std::log10 (bands[lowerIndex].centreHz);
    const auto highFrequencyLog = std::log10 (bands[upperIndex].centreHz);
    const auto frequencyLog = std::log10 (clampedFrequency);
    const auto position = (frequencyLog - lowFrequencyLog) / std::max (1.0e-9, highFrequencyLog - lowFrequencyLog);

    return bands[lowerIndex].offsetDb + position * (bands[upperIndex].offsetDb - bands[lowerIndex].offsetDb);
}

double BetaCurve::getInterpolatedScale (double frequencyHz) const
{
    return std::pow (10.0, getInterpolatedOffsetDb (frequencyHz) / 20.0);
}

std::vector<BetaBand> BetaCurve::createDefaultBands()
{
    constexpr double centres[] = {
        20.0, 25.0, 31.5, 40.0, 50.0, 63.0, 80.0, 100.0, 125.0, 160.0,
        200.0, 250.0, 315.0, 400.0, 500.0, 630.0, 800.0, 1000.0, 1250.0, 1600.0,
        2000.0, 2500.0, 3150.0, 4000.0, 5000.0, 6300.0, 8000.0, 10000.0, 12500.0, 16000.0,
        20000.0
    };

    std::vector<BetaBand> defaultBands;
    defaultBands.reserve (std::size (centres));

    for (const auto centre : centres)
        defaultBands.push_back ({ centre, 0.0 });

    return defaultBands;
}
} // namespace xtc
