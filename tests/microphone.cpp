#include "Measurements/MicrophoneCorrection.h"
#include <algorithm>
#include <complex>
#include <iostream>
#include <numbers>

double magnitudeDb(const std::vector<float>& x, double hz)
{
    std::complex<double> sum;
    for (std::size_t i = 0; i < x.size(); ++i)
        sum += double(x[i]) * std::polar(1., -2 * std::numbers::pi * i * hz / 48000.);
    return 20 * std::log10(std::abs(sum));
}

int main()
{
    using namespace acoustic;
    int errors = 0;
    auto check = [&](bool ok, const char* why) {
        if (!ok) { ++errors; std::cerr << why << '\n'; }
    };
    const MicCurve curve {{200, -3}, {2000, -3}, {8000, 6}, {16000, 6}};
    std::vector<std::vector<float>> x(2, std::vector<float>(48000));
    x[0][45000] = 1;
    x[1][45006] = 1;
    check(correctMicrophone(x, {}) == x, "exact bypass");
    const auto y = correctMicrophone(x, {curve});
    if (y.size() != 2 || y[0].size() != 52095 || y[1].size() != y[0].size()) return 1;
    check(std::abs(magnitudeDb(y[0], 1000) + 3) < .02 && std::abs(magnitudeDb(y[0], 12000) - 6) < .02,
          "correction direction");
    for (std::size_t n = 0; n < 45000; ++n)
        if (std::abs(y[0][n]) > 1.e-6) { check(false, "wrapped tail"); break; }
    for (std::size_t n = 0; n + 6 < y[0].size(); ++n)
        if (std::abs(y[0][n] - y[1][n+6]) > 1.e-6) { check(false, "interaural shift"); break; }
    const auto split = correctMicrophone(x, {curve, {{200, 0}, {16000, 0}}});
    check(split.size() == 2 && std::abs(magnitudeDb(split[1], 12000)) < .001
          && std::abs(magnitudeDb(split[0], 12000) - 6) < .02, "per-ear correction");
    check(correctMicrophone(x, {{{500, 0}, {500, 1}}}).empty(), "duplicate frequency");
    check(correctMicrophone(x, {{{20, 0}, {30000, 1}}}).empty(), "above Nyquist");
    check(correctMicrophone({x.front()}, {curve, curve}).empty(), "extra curve");
    check(correctMicrophone(x, {{{1, 6}, {2, 6}}}).empty(), "unresolved correction");
    return errors ? 1 : 0;
}
