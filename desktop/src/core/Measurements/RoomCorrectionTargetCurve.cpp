#include "RoomCorrectionTargetCurve.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace xtc::measurements
{
namespace
{
bool isFinitePositive (double value) noexcept
{
    return std::isfinite (value) && value > 0.0;
}

bool isFiniteInRange (double value, double minimum, double maximum) noexcept
{
    return std::isfinite (value) && value >= minimum && value <= maximum;
}

double invalidValue() noexcept
{
    return std::numeric_limits<double>::quiet_NaN();
}

bool isReadyForEvaluation (const TargetCurveModel& model) noexcept
{
    if (! std::isfinite (model.targetLevelDb)
        || ! isFiniteInRange (model.tiltDbPerOctave,
                              TargetCurveModel::tiltMinimumDbPerOctave,
                              TargetCurveModel::tiltMaximumDbPerOctave)
        || ! isFiniteInRange (model.bassShelf.cornerHz,
                              TargetCurveModel::shelfMinimumHz,
                              TargetCurveModel::shelfMaximumHz)
        || ! isFiniteInRange (model.bassShelf.gainDb,
                              TargetCurveModel::shelfMinimumGainDb,
                              TargetCurveModel::shelfMaximumGainDb)
        || ! std::isfinite (model.bassShelf.q)
        || model.bassShelf.q != TargetCurveModel::fixedShelfQ)
        return false;

    auto previousFrequency = 0.0;
    for (const auto& point : model.manualOffsets)
    {
        if (! isFinitePositive (point.frequencyHz) || ! std::isfinite (point.offsetDb)
            || point.frequencyHz <= previousFrequency)
            return false;
        previousFrequency = point.frequencyHz;
    }
    return true;
}

double lowShelfMagnitudeDb (const RoomCorrectionBassShelf& shelf,
                            double frequencyHz,
                            double sampleRate) noexcept
{
    if (! shelf.enabled || shelf.gainDb == 0.0)
        return 0.0;

    if (frequencyHz > sampleRate * 0.5)
        return invalidValue();

    const auto designOmega =
        2.0 * std::acos (-1.0) * shelf.cornerHz / sampleRate;
    const auto designCosine = std::cos (designOmega);
    const auto designSine = std::sin (designOmega);
    const auto a = std::sqrt (std::pow (10.0, shelf.gainDb / 20.0));
    // Use the ordinary biquad Q interpretation rather than RBJ's separate
    // shelf-slope parameter so the user-facing fixed Q has one clear meaning.
    const auto alpha = designSine / (2.0 * shelf.q);
    const auto beta = 2.0 * std::sqrt (a) * alpha;
    const auto aPlusOne = a + 1.0;
    const auto aMinusOne = a - 1.0;

    const auto b0 = a * (aPlusOne - aMinusOne * designCosine + beta);
    const auto b1 = 2.0 * a * (aMinusOne - aPlusOne * designCosine);
    const auto b2 = a * (aPlusOne - aMinusOne * designCosine - beta);
    const auto a0 = aPlusOne + aMinusOne * designCosine + beta;
    const auto a1 = -2.0 * (aMinusOne + aPlusOne * designCosine);
    const auto a2 = aPlusOne + aMinusOne * designCosine - beta;

    const auto evaluationOmega =
        2.0 * std::acos (-1.0) * frequencyHz / sampleRate;
    const auto evaluationCosine = std::cos (evaluationOmega);
    const auto evaluationSine = std::sin (evaluationOmega);
    const auto realNumerator =
        b0 + b1 * evaluationCosine + b2 * std::cos (2.0 * evaluationOmega);
    const auto imaginaryNumerator =
        -b1 * evaluationSine - b2 * std::sin (2.0 * evaluationOmega);
    const auto realDenominator =
        a0 + a1 * evaluationCosine + a2 * std::cos (2.0 * evaluationOmega);
    const auto imaginaryDenominator =
        -a1 * evaluationSine - a2 * std::sin (2.0 * evaluationOmega);
    const auto numeratorMagnitudeSquared = realNumerator * realNumerator
                                         + imaginaryNumerator * imaginaryNumerator;
    const auto denominatorMagnitudeSquared = realDenominator * realDenominator
                                           + imaginaryDenominator * imaginaryDenominator;

    if (! std::isfinite (numeratorMagnitudeSquared)
        || ! std::isfinite (denominatorMagnitudeSquared)
        || numeratorMagnitudeSquared <= 0.0 || denominatorMagnitudeSquared <= 0.0)
        return invalidValue();

    return 10.0 * std::log10 (numeratorMagnitudeSquared / denominatorMagnitudeSquared);
}

double manualOffsetDb (const std::vector<RoomCorrectionTargetCurvePoint>& points,
                       double frequencyHz,
                       double correctionLowHz,
                       double correctionHighHz) noexcept
{
    if (frequencyHz <= correctionLowHz || frequencyHz >= correctionHighHz)
        return 0.0;

    RoomCorrectionTargetCurvePoint previous { correctionLowHz, 0.0 };
    for (const auto& point : points)
    {
        if (point.frequencyHz <= correctionLowHz || point.frequencyHz >= correctionHighHz)
            continue;
        if (frequencyHz <= point.frequencyHz)
        {
            const auto interpolation = (std::log (frequencyHz) - std::log (previous.frequencyHz))
                / (std::log (point.frequencyHz) - std::log (previous.frequencyHz));
            return previous.offsetDb + interpolation * (point.offsetDb - previous.offsetDb);
        }
        previous = point;
    }

    const RoomCorrectionTargetCurvePoint anchor { correctionHighHz, 0.0 };
    const auto interpolation = (std::log (frequencyHz) - std::log (previous.frequencyHz))
        / (std::log (anchor.frequencyHz) - std::log (previous.frequencyHz));
    return previous.offsetDb + interpolation * (anchor.offsetDb - previous.offsetDb);
}
} // namespace

TargetCurveModel TargetCurveModel::makeFlat() noexcept
{
    return {};
}

bool TargetCurveModel::validateAndNormalize (TargetCurveModel& model, std::string& error)
{
    if (! std::isfinite (model.targetLevelDb))
    {
        error = "Target level must be finite.";
        return false;
    }
    if (! isFiniteInRange (model.tiltDbPerOctave, tiltMinimumDbPerOctave, tiltMaximumDbPerOctave))
    {
        error = "Target tilt must be finite and between -3 and +3 dB/octave.";
        return false;
    }
    if (! isFiniteInRange (model.bassShelf.cornerHz, shelfMinimumHz, shelfMaximumHz))
    {
        error = "Bass shelf corner must be finite and between 20 and 500 Hz.";
        return false;
    }
    if (! isFiniteInRange (model.bassShelf.gainDb, shelfMinimumGainDb, shelfMaximumGainDb))
    {
        error = "Bass shelf gain must be finite and between -12 and +12 dB.";
        return false;
    }
    if (! std::isfinite (model.bassShelf.q) || model.bassShelf.q != fixedShelfQ)
    {
        error = "Bass shelf Q must be fixed at 0.80.";
        return false;
    }
    for (const auto& point : model.manualOffsets)
    {
        if (! isFinitePositive (point.frequencyHz) || ! std::isfinite (point.offsetDb))
        {
            error = "Manual target offsets require finite positive frequencies and finite offsets.";
            return false;
        }
    }

    std::sort (model.manualOffsets.begin(), model.manualOffsets.end(),
               [] (const auto& left, const auto& right) { return left.frequencyHz < right.frequencyHz; });
    for (size_t index = 1; index < model.manualOffsets.size(); ++index)
    {
        if (model.manualOffsets[index - 1].frequencyHz == model.manualOffsets[index].frequencyHz)
        {
            error = "Manual target offsets cannot contain duplicate frequencies.";
            return false;
        }
    }

    error.clear();
    return true;
}

bool TargetCurveModel::isValid() const
{
    return isReadyForEvaluation (*this);
}

double TargetCurveModel::evaluateDb (double frequencyHz,
                                     double sampleRate,
                                     double correctionLowHz,
                                     double correctionHighHz) const noexcept
{
    if (! isFinitePositive (frequencyHz) || ! isFinitePositive (sampleRate)
        || frequencyHz > sampleRate * 0.5
        || ! isFinitePositive (correctionLowHz) || ! isFinitePositive (correctionHighHz)
        || correctionLowHz >= correctionHighHz || ! isReadyForEvaluation (*this))
        return invalidValue();

    const auto tiltDb = tiltDbPerOctave * std::log2 (frequencyHz / tiltPivotHz);
    const auto shelfDb = lowShelfMagnitudeDb (bassShelf, frequencyHz, sampleRate);
    const auto offsetDb = manualOffsetDb (manualOffsets, frequencyHz, correctionLowHz, correctionHighHz);
    const auto result = targetLevelDb + tiltDb + shelfDb + offsetDb;
    return std::isfinite (result) ? result : invalidValue();
}
} // namespace xtc::measurements
