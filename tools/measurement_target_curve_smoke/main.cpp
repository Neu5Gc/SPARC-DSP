#include "Measurements/RoomCorrectionTargetCurve.h"

#include <cmath>
#include <iostream>
#include <limits>
#include <string>

namespace
{
bool require (bool condition, const char* message)
{
    if (! condition)
        std::cerr << "FAIL: " << message << '\n';
    return condition;
}

bool approximatelyEqual (double actual, double expected, double tolerance = 1.0e-6)
{
    return std::abs (actual - expected) <= tolerance;
}
} // namespace

int main()
{
    using namespace xtc::measurements;
    constexpr auto sampleRate = 48000.0;
    constexpr auto lowHz = 20.0;
    constexpr auto highHz = 20000.0;
    bool ok = true;

    auto flat = TargetCurveModel::makeFlat();
    std::string error;
    ok &= require (TargetCurveModel::validateAndNormalize (flat, error), "flat model must validate");
    ok &= require (approximatelyEqual (flat.evaluateDb (1000.0, sampleRate, lowHz, highHz), 0.0),
                   "flat model must evaluate to zero dB");

    auto tilt = flat;
    tilt.targetLevelDb = 4.0;
    tilt.tiltDbPerOctave = -2.0;
    ok &= require (approximatelyEqual (tilt.evaluateDb (1000.0, sampleRate, lowHz, highHz), 4.0),
                   "tilt pivot must retain target level");
    ok &= require (approximatelyEqual (tilt.evaluateDb (2000.0, sampleRate, lowHz, highHz), 2.0),
                   "negative tilt must reduce one octave above pivot");
    ok &= require (approximatelyEqual (tilt.evaluateDb (500.0, sampleRate, lowHz, highHz), 6.0),
                   "negative tilt must increase one octave below pivot");

    auto shelf = flat;
    shelf.bassShelf.enabled = true;
    shelf.bassShelf.cornerHz = 100.0;
    shelf.bassShelf.gainDb = 6.0;
    ok &= require (shelf.isValid() && std::isfinite (shelf.evaluateDb (20.0, sampleRate, lowHz, highHz)),
                   "positive shelf response must be finite");
    ok &= require (shelf.evaluateDb (20.0, sampleRate, lowHz, highHz) > 4.0,
                   "positive shelf must boost low frequencies");
    shelf.bassShelf.gainDb = -6.0;
    ok &= require (shelf.evaluateDb (20.0, sampleRate, lowHz, highHz) < -4.0,
                   "negative shelf must cut low frequencies");

    auto manual = flat;
    manual.manualOffsets = { { 1000.0, 6.0 } };
    ok &= require (TargetCurveModel::validateAndNormalize (manual, error), "single manual point must validate");
    ok &= require (approximatelyEqual (manual.evaluateDb (lowHz, sampleRate, lowHz, highHz), 0.0)
                   && approximatelyEqual (manual.evaluateDb (highHz, sampleRate, lowHz, highHz), 0.0),
                   "manual offsets must use zero anchors at correction bounds");
    ok &= require (approximatelyEqual (manual.evaluateDb (std::sqrt (lowHz * 1000.0), sampleRate, lowHz, highHz), 3.0),
                   "manual offsets must interpolate on log frequency");
    ok &= require (approximatelyEqual (manual.evaluateDb (1000.0, sampleRate, lowHz, highHz), 6.0),
                   "manual offset must reach its control point");

    const auto next = std::nextafter (1000.0, highHz);
    const auto beyond = std::nextafter (next, highHz);
    manual.manualOffsets = { { 1000.0, 2.0 }, { next, 6.0 } };
    ok &= require (manual.isValid() && manual.evaluateDb (next, sampleRate, lowHz, highHz) == 6.0,
                   "adjacent frequencies must retain distinct offsets");
    manual.manualOffsets.back().frequencyHz = beyond;
    ok &= require (approximatelyEqual (manual.evaluateDb (next, sampleRate, lowHz, highHz), 4.0),
                   "closely spaced offsets must interpolate");
    manual.manualOffsets.resize (1);
    ok &= require (approximatelyEqual (manual.evaluateDb (next, sampleRate, lowHz, beyond), 1.0),
                   "closely spaced upper anchor must interpolate to zero");

    auto unordered = flat;
    unordered.manualOffsets = { { 1000.0, 1.0 }, { 100.0, -1.0 } };
    ok &= require (TargetCurveModel::validateAndNormalize (unordered, error)
                   && unordered.manualOffsets[0].frequencyHz == 100.0,
                   "explicit normalization must sort manual points");
    unordered.manualOffsets.push_back ({ 100.0, 2.0 });
    ok &= require (! TargetCurveModel::validateAndNormalize (unordered, error)
                   && ! error.empty(), "duplicate manual frequencies must fail validation");

    auto invalid = flat;
    invalid.tiltDbPerOctave = 3.1;
    ok &= require (! invalid.isValid(), "out-of-range tilt must fail validation");
    invalid = flat;
    invalid.bassShelf.q = 0.7;
    ok &= require (! invalid.isValid(), "non-fixed shelf Q must fail validation");
    invalid = flat;
    invalid.manualOffsets = { { 0.0, 1.0 } };
    ok &= require (! invalid.isValid(), "non-positive manual frequency must fail validation");
    invalid = flat;
    invalid.targetLevelDb = std::numeric_limits<double>::infinity();
    ok &= require (! invalid.isValid(), "non-finite target level must fail validation");

    if (! ok)
        return 1;
    std::cout << "measurement_target_curve_smoke: PASS\n";
    return 0;
}
