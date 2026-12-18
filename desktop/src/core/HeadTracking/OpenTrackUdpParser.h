#pragma once

#include "HeadTrackingTypes.h"

#include <cstddef>
#include <span>

namespace xtc::head_tracking
{
enum class OpenTrackUdpParseError
{
    none,
    invalidPayloadSize,
    nonFiniteValue
};

struct OpenTrackUdpParseResult
{
    Pose6D pose;
    OpenTrackUdpParseError error = OpenTrackUdpParseError::invalidPayloadSize;

    [[nodiscard]] bool succeeded() const noexcept { return error == OpenTrackUdpParseError::none; }
};

// OpenTrack's UDP output is six native IEEE-754 doubles in this exact order:
// X, Y, Z (centimetres), Yaw, Pitch, Roll (degrees). This parser intentionally
// performs no network I/O and no coordinate conversion.
class OpenTrackUdpParser
{
public:
    static constexpr std::size_t fieldCount = 6;
    static constexpr std::size_t payloadBytes = fieldCount * sizeof (double);

    [[nodiscard]] static OpenTrackUdpParseResult parse (std::span<const std::byte> payload) noexcept;
};
} // namespace xtc::head_tracking
