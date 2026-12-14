#include "Measurements/RoomCorrectionTargetCurve.h"
#include <algorithm>
#include <charconv>
#include <cmath>
#include <iomanip>
#include <iostream>
#include <string_view>

static bool parse(std::string_view text, double& value)
{
    const auto end = text.data() + text.size();
    const auto result = std::from_chars(text.data(), end, value);
    return result.ec == std::errc{} && result.ptr == end && std::isfinite(value);
}

int main(int argc, char** argv)
{
    using xtc::measurements::TargetCurveModel;
    auto model = TargetCurveModel::makeFlat();
    if (argc != 3 || !parse(argv[1], model.tiltDbPerOctave)
        || !parse(argv[2], model.bassShelf.gainDb))
    {
        std::cerr << "Usage: sparc_curve tilt_dB_per_octave bass_dB\n";
        return 2;
    }
    model.bassShelf.enabled = true;
    std::string error;
    if (!TargetCurveModel::validateAndNormalize(model, error))
    {
        std::cerr << error << '\n';
        return 2;
    }
    std::cout << "frequency_hz,target_db\n" << std::setprecision(10);
    for (int step = -68; step <= 52; ++step)
    {
        const double hz = std::clamp(1000.0 * std::exp2(step / 12.0), 20.0, 20000.0);
        const double db = model.evaluateDb(hz, 48000.0, 20.0, 20000.0);
        if (!std::isfinite(db)) return 1;
        std::cout << hz << ',' << db << '\n';
    }
    return std::cout.flush() ? 0 : 1;
}
