#pragma once

#include <array>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace xtc::spatial::correspondence
{
// Offline preparation only. All coordinates are samples at 48 kHz.
using Cancel = std::function<bool()>;
struct Feature
{
    double time = 0.0;
    int polarity = 1, ordinal = 0;
    double width = 0.0, ratio = 0.0, prominence = 0.0, afterMs = 0.0;
    std::array<double, 25> patch {};
};
struct Features
{
    int onset = -1;
    double noise = 0.0, reference = 0.0;
    std::vector<Feature> peaks;
    std::string error;
};
struct Candidate
{
    Feature left, right; // Original raw coordinates, before the supplied offsets.
    int eventCount = 0;
    double meanCosine = 0.0, anchorCosine = 0.0, lagUs = 0.0, earlinessUs = 0.0;
};
struct Decision
{
    std::optional<Candidate> selected;
    bool accepted = false;
    std::string tier = "hold";
    std::vector<std::string> reasons, strictReasons;
    int consensusVotes = 0, competingVotes = 0;
};
struct EnergyResult
{
    bool accepted = false;
    double shiftSamples = 0.0, wideShiftSamples = 0.0, windowRangeUs = 0.0;
    std::array<double, 2> basinUs {};
    std::array<double, 3> windowShiftsUs {}; // 0.4, 0.75, 1.5 ms.
    bool wideRejected = false;
    std::vector<std::string> reasons;
};
// Short-prefix opt-in only removes the original 20 ms position guard; the
// sustained envelope and SNR gates remain. Caller must report this exception.
Features detectFeatures (const std::vector<float>&, const Cancel& = {}, bool allowShortPrefix = false,
                         int noiseBaselineSamples = 960);
Features extractFeatures (const std::vector<float>&, int onset, const Cancel& = {}, int noiseBaselineSamples = 960);
Decision decide (const Features& a, double offsetA, const Features& b, double offsetB,
                 const Cancel& = {});
// Both gates reference their own anchor: the matched ipsilateral peaks coincide.
// shiftSamples is the additional delay of b. A rejected result must not be applied.
EnergyResult optimiseEnergy (const std::vector<float>& a, double anchorA,
                             const std::vector<float>& b, double anchorB,
                             const Cancel& = {});
} // namespace xtc::spatial::correspondence
