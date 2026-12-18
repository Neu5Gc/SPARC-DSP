#pragma once

#include <vector>

namespace xtc
{
struct BetaBand
{
    double centreHz = 0.0;
    double offsetDb = 0.0;
};

class BetaCurve
{
public:
    BetaCurve();

    void reset();
    const std::vector<BetaBand>& getBands() const noexcept;
    void setBandOffsetDb (size_t bandIndex, double offsetDb);
    double getBandOffsetDb (size_t bandIndex) const;
    double getInterpolatedOffsetDb (double frequencyHz) const;
    double getInterpolatedScale (double frequencyHz) const;

    static std::vector<BetaBand> createDefaultBands();

private:
    std::vector<BetaBand> bands;
};
} // namespace xtc
