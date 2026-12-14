#include "Measurements/SweepAlignment.h"
#include <iostream>

int main()
{
    using namespace xtc::measurements;
    int errors = 0;
    auto check = [&](bool ok, const char* why) {
        if (!ok) { ++errors; std::cerr << why << '\n'; }
    };
    const GainInterval spans[] {{10, 8, .2}, {18, 9, .7}, {UINT64_MAX - 1, 4, .5}};
    check(excitationGainAt(spans, 15) == .2 && excitationGainAt(spans, 18) == .7
        && excitationGainAt(spans, 27) == 0 && excitationGainAt(spans, UINT64_MAX) == .5, "gain bounds");
    using R = OutputRole;
    MeasurementOutput outputs[] {{2, R::speaker, "SL", -90, 0, true},
        {4, R::tactile, "TR", 0, 0, true}, {6, R::headphones, "L", 0, 0, true},
        {8, R::speaker, "TFR", 45, 40, true}, {9, R::subwoofer, "SUB", 0, 0, true},
        {10, R::speaker, "BR", 150, 0, false}};
    const auto layout = speakerOutputs(outputs);
    check(layout.size() == 3 && layout[0].position == "SL" && layout[1].channel == 8
        && layout[1].elevationDegrees == 40 && layout[2].position == "SUB", "physical mapping");
    outputs[3].channel = 2;
    check(speakerOutputs(outputs).empty(), "ambiguous channel");
    const MarkerPair markers[] {{100, 101200, 10}, {100, 100060, .9}, {105, 100110, .25}};
    auto clock = findSweepClock(markers, 100000, 101);
    if (!clock || clock->channel != 1) return 1;
    check(std::abs(clock->expectedPeak(100000, 228100) - 214060) < 1e-6
        && clock->expectedPeak(100000, 228101) == clock->expectedPeak(100000, 228100), "fixed offset");
    std::vector<std::vector<float>> x(2, std::vector<float>(8000));
    x[0][5050] = 1; x[1][5055] = .5f;
    check(alignSweepClock(x, {50, 1, 0}) == x, "unity");
    const auto y = alignSweepClock(x, *clock);
    if (y.size() != 2) return 1;
    auto peak = [](const auto& v) { return std::max_element(v.begin(), v.end()) - v.begin(); };
    check(peak(y[0]) == 5052 && peak(y[1]) == 5057, "drift and ITD");
    check(y[0].front() == 0 && y[1].back() == 0, "finite support");
    check(alignSweepClock(x, {50, 1.002, 0}).empty(), "excess drift");
    x[0][0] = std::numeric_limits<float>::quiet_NaN();
    check(alignSweepClock(x, *clock).empty(), "nonfinite samples");
    return errors ? 1 : 0;
}
