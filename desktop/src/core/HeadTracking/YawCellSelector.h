#pragma once

#include <cstdint>

namespace xtc::head_tracking
{
struct YawCellSelectorConfig
{
    // Inclusive cell-centre coverage. The span must be an integer number of steps.
    double minimumCentreDegrees = -30.0;
    double maximumCentreDegrees = 30.0;
    double stepDegrees = 15.0;
    // Extra distance beyond the active cell's half-step boundary required before
    // considering a new cell. This suppresses edge jitter.
    double hysteresisDegrees = 0.0;
    double dwellSeconds = 0.0;
    double minimumSwitchIntervalSeconds = 0.0;
    // If true, normalize raw angles to [wrapCentreDegrees - 180, +180).
    bool wrapInput = true;
    double wrapCentreDegrees = 0.0;
};

enum class YawCellStatus
{
    selected,
    held,
    pending,
    invalidInput,
    invalidConfiguration,
    outOfCoverage
};

struct YawCellSelection
{
    YawCellStatus status = YawCellStatus::invalidConfiguration;
    bool changed = false;
    bool hasCell = false;
    std::int32_t cellIndex = -1;
    double centreDegrees = 0.0;
};

class YawCellSelector
{
public:
    explicit YawCellSelector (YawCellSelectorConfig config = {}) noexcept;

    void setConfig (YawCellSelectorConfig config) noexcept;
    [[nodiscard]] const YawCellSelectorConfig& getConfig() const noexcept { return config; }
    void reset() noexcept;

    [[nodiscard]] YawCellSelection update (double rawYawDegrees, double nowSeconds) noexcept;
    /** Like update(), but advances pending/dwell state only for a strictly new
        source sample. A duplicate sequence holds state; a backwards sequence
        is rejected. This prevents a UI timer from turning one pose into many. */
    [[nodiscard]] YawCellSelection update (double rawYawDegrees,
                                           double nowSeconds,
                                           std::uint64_t sampleSequence) noexcept;
    // Returns the equivalent absolute angle nearest referenceDegrees. This is
    // useful internally where an unwrapped value around an active cell is needed.
    [[nodiscard]] static double unwrapAround (double angleDegrees, double referenceDegrees) noexcept;
    // Returns the signed angle relative to referenceDegrees in [-180, 180).
    [[nodiscard]] static double recenterToZero (double angleDegrees, double referenceDegrees) noexcept;

private:
    [[nodiscard]] bool hasValidConfig() const noexcept;
    [[nodiscard]] bool normalize (double rawYawDegrees, double& normalizedYawDegrees) const noexcept;
    [[nodiscard]] YawCellSelection activeResult (YawCellStatus status, bool changed = false) const noexcept;

    YawCellSelectorConfig config;
    bool hasActiveCell = false;
    std::int32_t activeCellIndex = -1;
    double activeCentreDegrees = 0.0;
    double lastUpdateSeconds = 0.0;
    bool hasLastUpdateTime = false;
    double lastSwitchSeconds = 0.0;
    bool hasLastSwitchTime = false;
    bool hasPendingCell = false;
    std::int32_t pendingCellIndex = -1;
    double pendingSinceSeconds = 0.0;
    bool hasSampleSequence = false;
    std::uint64_t lastSampleSequence = 0;
};
} // namespace xtc::head_tracking
