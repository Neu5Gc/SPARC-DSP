#pragma once

#include <array>
#include <cmath>
#include <cstdint>
#include <optional>

namespace xtc::head_tracking
{
// Raw head pose as reported by a source. The OpenTrack adapter uses centimetres
// for position and degrees for yaw, pitch, and roll. These fields deliberately
// retain source coordinates; no SOFA or renderer coordinate/sign convention is
// implied at this boundary.
struct Pose6D
{
    double xCentimetres = 0.0;
    double yCentimetres = 0.0;
    double zCentimetres = 0.0;
    double yawDegrees = 0.0;
    double pitchDegrees = 0.0;
    double rollDegrees = 0.0;
};

// A source-native lateral coordinate suitable for a capture-time C/L/R
// calibration. The value must only be compared with anchors from the same
// space; OpenSeeFace image coordinates are deliberately not centimetres.
enum class LateralCoordinateSpace
{
    openTrackXCentimetres,
    openSeeFaceNormalizedImageX
};

struct LateralCoordinate
{
    double value = 0.0;
    LateralCoordinateSpace space = LateralCoordinateSpace::openTrackXCentimetres;
};

// Unscaled OpenSeeFace PnP origin. Never store these in Pose6D centimetre fields.
// The bundled helper fixes its face model (--no-3d-adapt 1). Image centre is
// retained for display recentering only; measured lateral anchors stay unchanged.
struct CameraPoseObservation
{
    std::array<double, 3> translation {};
    double imageCentreX = 0.0, imageCentreY = 0.0; // Fractions of width / height.
};

// Immutable sample stamped by the receiving/control path. receivedAtSeconds is
// a monotonic receive timestamp in seconds, not a source-clock timestamp.
// sequence must be monotonically assigned by the owner of the input stream.
struct PoseSample
{
    Pose6D pose;
    double receivedAtSeconds = 0.0;
    std::uint64_t sequence = 0;
    std::optional<LateralCoordinate> lateralCoordinate;
    std::optional<CameraPoseObservation> cameraPose;
};

inline bool isFinite (const Pose6D& pose) noexcept
{
    return std::isfinite (pose.xCentimetres)
        && std::isfinite (pose.yCentimetres)
        && std::isfinite (pose.zCentimetres)
        && std::isfinite (pose.yawDegrees)
        && std::isfinite (pose.pitchDegrees)
        && std::isfinite (pose.rollDegrees);
}

inline bool isFinite (const LateralCoordinate& coordinate) noexcept
{
    return std::isfinite (coordinate.value)
        && (coordinate.space == LateralCoordinateSpace::openTrackXCentimetres
            || coordinate.space == LateralCoordinateSpace::openSeeFaceNormalizedImageX);
}

enum class Freshness
{
    missing,
    invalid,
    fresh,
    stale
};

enum class FreshnessError
{
    none,
    invalidTimeout,
    invalidNow,
    invalidSample,
    nonMonotonicTime
};

struct FreshnessConfig
{
    // A sample is stale once its age is strictly greater than this timeout.
    double timeoutSeconds = 0.25;
};

struct FreshnessResult
{
    Freshness freshness = Freshness::missing;
    FreshnessError error = FreshnessError::none;

    [[nodiscard]] bool isUsable() const noexcept
    {
        return freshness == Freshness::fresh;
    }
};

inline FreshnessResult classifyFreshness (const PoseSample* sample,
                                          double nowSeconds,
                                          FreshnessConfig config = {}) noexcept
{
    if (! std::isfinite (config.timeoutSeconds) || config.timeoutSeconds < 0.0)
        return { Freshness::invalid, FreshnessError::invalidTimeout };

    if (! std::isfinite (nowSeconds) || nowSeconds < 0.0)
        return { Freshness::invalid, FreshnessError::invalidNow };

    if (sample == nullptr)
        return { Freshness::missing, FreshnessError::none };

    if (! isFinite (sample->pose) || ! std::isfinite (sample->receivedAtSeconds)
        || sample->receivedAtSeconds < 0.0)
        return { Freshness::invalid, FreshnessError::invalidSample };

    if (sample->lateralCoordinate.has_value()
        && ! isFinite (*sample->lateralCoordinate))
        return { Freshness::invalid, FreshnessError::invalidSample };

    if (nowSeconds < sample->receivedAtSeconds)
        return { Freshness::invalid, FreshnessError::nonMonotonicTime };

    return nowSeconds - sample->receivedAtSeconds > config.timeoutSeconds
        ? FreshnessResult { Freshness::stale, FreshnessError::none }
        : FreshnessResult { Freshness::fresh, FreshnessError::none };
}
} // namespace xtc::head_tracking
