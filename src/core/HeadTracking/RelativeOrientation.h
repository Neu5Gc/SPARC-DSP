#pragma once
#include "YawCellSelector.h"
#include <algorithm>
#include <cmath>
#include <numbers>
#include <optional>

namespace xtc::head_tracking
{
// Right handed, scalar first. Rotate local directions into world coordinates.
// +Z points up and local +X points ahead. Positive yaw turns toward +Y.
struct Orientation
{
    double w = 1, x = 0, y = 0, z = 0;

    [[nodiscard]] std::optional<Orientation> unit() const noexcept
    {
        if (!std::isfinite(w) || !std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z))
            return {};
        const double scale = std::max({std::abs(w), std::abs(x), std::abs(y), std::abs(z)});
        if (scale == 0) return {};
        Orientation a {w / scale, x / scale, y / scale, z / scale};
        const double norm = std::sqrt(a.w*a.w + a.x*a.x + a.y*a.y + a.z*a.z);
        return Orientation {a.w/norm, a.x/norm, a.y/norm, a.z/norm};
    }

    Orientation operator*(const Orientation& b) const noexcept
    {
        return {w*b.w - x*b.x - y*b.y - z*b.z,
                w*b.x + x*b.w + y*b.z - z*b.y,
                w*b.y - x*b.z + y*b.w + z*b.x,
                w*b.z + x*b.y - y*b.x + z*b.w};
    }
};

struct RelativeOrientation
{
    Orientation rotation;
    double yawDegrees;

    [[nodiscard]] YawCellSelection select(YawCellSelector& cells, double seconds,
                                          std::uint64_t sequence) const noexcept
    {
        return cells.update(yawDegrees, seconds, sequence);
    }
};

// Return no heading for vertical views. Reflect across the XZ plane once,
// so the scene and the selected cell use the same handedness.
inline std::optional<RelativeOrientation> relativeOrientation(Orientation reference,
    Orientation current, int yawSign = 1) noexcept
{
    auto zero = reference.unit();
    const auto pose = current.unit();
    if (!zero || !pose || (yawSign != 1 && yawSign != -1)) return {};
    const auto q = Orientation {zero->w, -zero->x, -zero->y, -zero->z} * *pose;
    const Orientation relative {q.w, yawSign*q.x, q.y, yawSign*q.z};
    const double forward = 1 - 2*(q.y*q.y + q.z*q.z);
    const double lateral = 2*(relative.x*relative.y + relative.w*relative.z);
    if (std::hypot(forward, lateral) < 1e-10) return {};
    const double yaw = std::atan2(lateral, forward) * 180 / std::numbers::pi;
    return RelativeOrientation {relative, YawCellSelector::recenterToZero(yaw, 0)};
}
}
