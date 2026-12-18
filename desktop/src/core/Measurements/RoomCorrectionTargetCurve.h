#pragma once

#include <string>
#include <vector>

namespace xtc::measurements
{
struct RoomCorrectionTargetCurvePoint
{
    double frequencyHz = 1000.0;
    double offsetDb = 0.0;

    bool operator== (const RoomCorrectionTargetCurvePoint&) const = default;
};

struct RoomCorrectionBassShelf
{
    bool enabled = false;
    double cornerHz = 100.0;
    double gainDb = 0.0;
    double q = 0.80;

    bool operator== (const RoomCorrectionBassShelf&) const = default;
};

/** A target is level plus a slope around the fixed 1000 Hz pivot, an optional
    RBJ low shelf, and local manual offsets. */
struct TargetCurveModel
{
    static constexpr double tiltMinimumDbPerOctave = -3.0;
    static constexpr double tiltMaximumDbPerOctave = 3.0;
    static constexpr double shelfMinimumHz = 20.0;
    static constexpr double shelfMaximumHz = 500.0;
    static constexpr double shelfMinimumGainDb = -12.0;
    static constexpr double shelfMaximumGainDb = 12.0;
    static constexpr double fixedShelfQ = 0.80;
    static constexpr double tiltPivotHz = 1000.0;

    double targetLevelDb = 0.0;
    double tiltDbPerOctave = 0.0;
    RoomCorrectionBassShelf bassShelf;
    std::vector<RoomCorrectionTargetCurvePoint> manualOffsets;

    static TargetCurveModel makeFlat() noexcept;

    /** Validates every value and sorts manual points by frequency. This is the
        only API that normalizes the model; evaluation never modifies it. */
    static bool validateAndNormalize (TargetCurveModel& model, std::string& error);

    [[nodiscard]] bool isValid() const;

    /** Returns NaN for invalid model or evaluation arguments. Manual offsets
        are linearly interpolated in log-frequency and are pinned to zero at
        the supplied correction range boundaries. */
    [[nodiscard]] double evaluateDb (double frequencyHz,
                                     double sampleRate,
                                     double correctionLowHz,
                                     double correctionHighHz) const noexcept;

    bool operator== (const TargetCurveModel&) const = default;
};
} // namespace xtc::measurements
