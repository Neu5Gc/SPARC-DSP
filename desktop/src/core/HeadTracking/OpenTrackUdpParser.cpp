#include "OpenTrackUdpParser.h"

#include <cstring>
#include <limits>

namespace xtc::head_tracking
{
static_assert (sizeof (double) == 8, "OpenTrack UDP requires 64-bit doubles");
static_assert (std::numeric_limits<double>::is_iec559,
               "OpenTrack UDP requires IEEE-754 doubles");

OpenTrackUdpParseResult OpenTrackUdpParser::parse (std::span<const std::byte> payload) noexcept
{
    if (payload.size() != payloadBytes)
        return {};

    double values[fieldCount] {};
    std::memcpy (values, payload.data(), payloadBytes);

    const Pose6D pose { values[0], values[1], values[2], values[3], values[4], values[5] };
    if (! isFinite (pose))
        return { {}, OpenTrackUdpParseError::nonFiniteValue };

    return { pose, OpenTrackUdpParseError::none };
}
} // namespace xtc::head_tracking
