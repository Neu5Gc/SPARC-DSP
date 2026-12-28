#pragma once
#include "../Spatialization/HeadphoneHpTfProcessor.h"
#include <array>
#include <string_view>
#include <vector>

namespace xtc::iem
{
struct Point { double hz, db; };
using Curve = std::vector<Point>;
struct Reference
{
    Curve personal, published;
    double prior = 1.0, variance = 0.0; // Reliability and repeat-mean variance (dB²).
};
struct Bell { double hz, gainDb, q; };
struct Design
{
    Curve common, target;
    std::array<Bell, 9> bands {};
    double gainDb = 0;
    spatial::HeadphoneHpTfProcessor::Profile profile {};
};
// Offline only. Replace output only on success.
bool parse(std::string_view text, Curve& output);
bool design(const std::vector<Reference>& references, const Curve& iem, Design& output);
}
