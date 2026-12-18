#pragma once

#include "Math/ComplexMatrix2x2.h"

#include <vector>

namespace xtc::evaluation
{
struct CrossDirectMetricDb
{
    double leftDb = 0.0;
    double rightDb = 0.0;
};

double crossOverDirectDb (const xtc::ComplexMatrix2x2& matrix, bool left);
CrossDirectMetricDb crossOverDirectDb (const xtc::ComplexMatrix2x2& matrix);
std::vector<double> crossOverDirectDb (const std::vector<xtc::ComplexMatrix2x2>& matrices, bool left);
double worstSideCrossOverDirectDb (const xtc::ComplexMatrix2x2& matrix);
} // namespace xtc::evaluation
