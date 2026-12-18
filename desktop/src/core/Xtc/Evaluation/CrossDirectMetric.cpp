#include "CrossDirectMetric.h"

#include "JuceIncludes.h"
#include "Xtc/Adaptive/AdaptiveXtcTypes.h"

#include <algorithm>
#include <cmath>

namespace xtc::evaluation
{
namespace
{
double toDb (double linear)
{
    return juce::Decibels::gainToDecibels ((float) std::max (adaptive::epsilon, linear), -180.0f);
}
} // namespace

double crossOverDirectDb (const xtc::ComplexMatrix2x2& matrix, bool left)
{
    const auto direct = left ? std::abs (matrix.m00) : std::abs (matrix.m11);
    const auto cross = left ? std::abs (matrix.m01) : std::abs (matrix.m10);
    return toDb (cross / std::max (adaptive::epsilon, direct));
}

CrossDirectMetricDb crossOverDirectDb (const xtc::ComplexMatrix2x2& matrix)
{
    return { crossOverDirectDb (matrix, true), crossOverDirectDb (matrix, false) };
}

std::vector<double> crossOverDirectDb (const std::vector<xtc::ComplexMatrix2x2>& matrices, bool left)
{
    std::vector<double> valuesDb;
    valuesDb.reserve (matrices.size());

    for (const auto& matrix : matrices)
        valuesDb.push_back (crossOverDirectDb (matrix, left));

    return valuesDb;
}

double worstSideCrossOverDirectDb (const xtc::ComplexMatrix2x2& matrix)
{
    const auto metric = crossOverDirectDb (matrix);
    return std::max (metric.leftDb, metric.rightDb);
}
} // namespace xtc::evaluation
