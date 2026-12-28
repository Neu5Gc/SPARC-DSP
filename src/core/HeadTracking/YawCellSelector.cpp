#include "YawCellSelector.h"

#include <cmath>
#include <limits>

namespace xtc::head_tracking
{
namespace
{
constexpr double epsilon = 1.0e-9;

bool finiteNonNegative (double value) noexcept
{
    return std::isfinite (value) && value >= 0.0;
}
}

YawCellSelector::YawCellSelector (YawCellSelectorConfig newConfig) noexcept
    : config (newConfig)
{
}

void YawCellSelector::setConfig (YawCellSelectorConfig newConfig) noexcept
{
    config = newConfig;
    reset();
}

void YawCellSelector::reset() noexcept
{
    hasActiveCell = false;
    activeCellIndex = -1;
    activeCentreDegrees = 0.0;
    hasLastUpdateTime = false;
    lastUpdateSeconds = 0.0;
    hasLastSwitchTime = false;
    lastSwitchSeconds = 0.0;
    hasPendingCell = false;
    pendingCellIndex = -1;
    pendingSinceSeconds = 0.0;
    hasSampleSequence = false;
    lastSampleSequence = 0;
}

double YawCellSelector::unwrapAround (double angleDegrees, double referenceDegrees) noexcept
{
    return referenceDegrees + recenterToZero (angleDegrees, referenceDegrees);
}

double YawCellSelector::recenterToZero (double angleDegrees, double referenceDegrees) noexcept
{
    if (! std::isfinite (angleDegrees) || ! std::isfinite (referenceDegrees))
        return std::numeric_limits<double>::quiet_NaN();

    // Reduce before subtracting to avoid overflow. Shifting by 180 before
    // reduction would round values next to the seam onto the opposite side.
    const auto offset = std::remainder (angleDegrees, 360.0)
                      - std::remainder (referenceDegrees, 360.0);
    if (offset >= 180.0)
        return offset - 360.0;
    if (offset < -180.0)
        return offset + 360.0;
    return offset;
}

bool YawCellSelector::hasValidConfig() const noexcept
{
    if (! std::isfinite (config.minimumCentreDegrees)
        || ! std::isfinite (config.maximumCentreDegrees)
        || ! std::isfinite (config.stepDegrees)
        || ! std::isfinite (config.hysteresisDegrees)
        || ! std::isfinite (config.dwellSeconds)
        || ! std::isfinite (config.minimumSwitchIntervalSeconds)
        || ! std::isfinite (config.wrapCentreDegrees)
        || config.stepDegrees <= 0.0
        || config.maximumCentreDegrees < config.minimumCentreDegrees
        || config.hysteresisDegrees < 0.0
        || config.hysteresisDegrees >= config.stepDegrees * 0.5
        || ! finiteNonNegative (config.dwellSeconds)
        || ! finiteNonNegative (config.minimumSwitchIntervalSeconds))
        return false;

    const auto steps = (config.maximumCentreDegrees - config.minimumCentreDegrees) / config.stepDegrees;
    return std::isfinite (steps) && steps <= std::numeric_limits<std::int32_t>::max() - 1
        && std::abs (steps - std::round (steps)) <= epsilon;
}

bool YawCellSelector::normalize (double rawYawDegrees, double& normalizedYawDegrees) const noexcept
{
    if (! std::isfinite (rawYawDegrees))
        return false;

    normalizedYawDegrees = config.wrapInput
        ? unwrapAround (rawYawDegrees, config.wrapCentreDegrees)
        : rawYawDegrees;
    return std::isfinite (normalizedYawDegrees);
}

YawCellSelection YawCellSelector::activeResult (YawCellStatus status, bool changed) const noexcept
{
    return { status, changed, hasActiveCell, activeCellIndex, activeCentreDegrees };
}

YawCellSelection YawCellSelector::update (double rawYawDegrees, double nowSeconds) noexcept
{
    if (! hasValidConfig())
        return { YawCellStatus::invalidConfiguration };

    if (! finiteNonNegative (nowSeconds))
        return { YawCellStatus::invalidInput };

    if (hasLastUpdateTime && nowSeconds < lastUpdateSeconds)
        return { YawCellStatus::invalidInput };

    double yawDegrees = 0.0;
    if (! normalize (rawYawDegrees, yawDegrees))
        return { YawCellStatus::invalidInput };

    lastUpdateSeconds = nowSeconds;
    hasLastUpdateTime = true;

    if (yawDegrees < config.minimumCentreDegrees - epsilon
        || yawDegrees > config.maximumCentreDegrees + epsilon)
    {
        hasPendingCell = false;
        return { YawCellStatus::outOfCoverage };
    }

    const auto cellCount = (std::int32_t) std::llround (
        (config.maximumCentreDegrees - config.minimumCentreDegrees) / config.stepDegrees) + 1;
    auto candidateIndex = (std::int32_t) std::llround (
        (yawDegrees - config.minimumCentreDegrees) / config.stepDegrees);
    if (candidateIndex < 0 || candidateIndex >= cellCount)
    {
        hasPendingCell = false;
        return { YawCellStatus::outOfCoverage };
    }

    const auto candidateCentre = config.minimumCentreDegrees
                               + (double) candidateIndex * config.stepDegrees;
    if (! hasActiveCell)
    {
        hasActiveCell = true;
        activeCellIndex = candidateIndex;
        activeCentreDegrees = candidateCentre;
        lastSwitchSeconds = nowSeconds;
        hasLastSwitchTime = true;
        return activeResult (YawCellStatus::selected, true);
    }

    const auto yawNearActiveCentre = unwrapAround (yawDegrees, activeCentreDegrees);
    const auto retainHalfWidth = config.stepDegrees * 0.5 + config.hysteresisDegrees;
    if (candidateIndex == activeCellIndex
        || std::abs (yawNearActiveCentre - activeCentreDegrees) <= retainHalfWidth + epsilon)
    {
        hasPendingCell = false;
        return activeResult (YawCellStatus::held);
    }

    if (! hasPendingCell || pendingCellIndex != candidateIndex)
    {
        hasPendingCell = true;
        pendingCellIndex = candidateIndex;
        pendingSinceSeconds = nowSeconds;
        return activeResult (YawCellStatus::pending);
    }

    if (nowSeconds < pendingSinceSeconds || (hasLastSwitchTime && nowSeconds < lastSwitchSeconds))
        return { YawCellStatus::invalidInput };

    const auto dwellElapsed = nowSeconds - pendingSinceSeconds;
    const auto switchIntervalElapsed = hasLastSwitchTime ? nowSeconds - lastSwitchSeconds : 0.0;
    if (dwellElapsed + epsilon < config.dwellSeconds
        || (hasLastSwitchTime && switchIntervalElapsed + epsilon < config.minimumSwitchIntervalSeconds))
        return activeResult (YawCellStatus::pending);

    activeCellIndex = candidateIndex;
    activeCentreDegrees = candidateCentre;
    lastSwitchSeconds = nowSeconds;
    hasLastSwitchTime = true;
    hasPendingCell = false;
    return activeResult (YawCellStatus::selected, true);
}

YawCellSelection YawCellSelector::update (double rawYawDegrees,
                                          double nowSeconds,
                                          std::uint64_t sampleSequence) noexcept
{
    if (sampleSequence == 0)
        return { YawCellStatus::invalidInput };

    if (hasSampleSequence)
    {
        if (sampleSequence < lastSampleSequence)
            return { YawCellStatus::invalidInput };
        if (sampleSequence == lastSampleSequence)
            return activeResult (YawCellStatus::held);
    }

    const auto result = update (rawYawDegrees, nowSeconds);
    if (result.status != YawCellStatus::invalidInput && result.status != YawCellStatus::invalidConfiguration)
    {
        hasSampleSequence = true;
        lastSampleSequence = sampleSequence;
    }
    return result;
}
} // namespace xtc::head_tracking
