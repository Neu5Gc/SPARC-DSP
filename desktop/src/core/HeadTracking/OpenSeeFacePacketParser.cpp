#include "OpenSeeFacePacketParser.h"

#include <bit>
#include <cmath>
#include <cstring>
#include <limits>
#include <optional>

namespace xtc::head_tracking
{
namespace
{
static_assert (sizeof (double) == 8 && sizeof (float) == 4 && sizeof (std::int32_t) == 4,
               "OpenSeeFace v1.20.4 packet sizes require IEEE-style Windows scalar widths");
static_assert (std::numeric_limits<double>::is_iec559
                   && std::numeric_limits<float>::is_iec559,
               "OpenSeeFace packets require IEEE-754 floating point");
static_assert (std::endian::native == std::endian::little,
               "The stock Windows OpenSeeFace packet is native little-endian");

template <typename Value>
Value readNative (std::span<const std::byte> payload, std::size_t& offset) noexcept
{
    Value value {};
    std::memcpy (&value, payload.data() + offset, sizeof (Value));
    offset += sizeof (Value);
    return value;
}

double wrapDegrees (double value) noexcept
{
    auto wrapped = std::fmod (value + 180.0, 360.0);
    if (wrapped < 0.0)
        wrapped += 360.0;
    return wrapped - 180.0;
}

struct ParsedRecord
{
    OpenSeeFaceFrame frame;
    OpenSeeFacePacketError error = OpenSeeFacePacketError::none;
};

ParsedRecord parseRecord (std::span<const std::byte> payload) noexcept
{
    ParsedRecord result;
    auto& frame = result.frame;
    std::size_t offset = 0;

    frame.sourceTimestampSeconds = readNative<double> (payload, offset);
    frame.faceId = readNative<std::int32_t> (payload, offset);
    frame.cameraWidth = readNative<float> (payload, offset);
    frame.cameraHeight = readNative<float> (payload, offset);

    // Eye openness is not currently exposed, but it is part of the strict
    // finite-value validation for the complete stock packet.
    const auto rightEyeOpen = readNative<float> (payload, offset);
    const auto leftEyeOpen = readNative<float> (payload, offset);

    const auto got3D = readNative<std::uint8_t> (payload, offset);
    if (got3D > 1)
    {
        result.error = OpenSeeFacePacketError::invalid3DFlag;
        return result;
    }
    frame.got3D = got3D != 0;

    frame.fit3DError = readNative<float> (payload, offset);
    for (auto& value : frame.rawQuaternion)
        value = readNative<float> (payload, offset);
    for (auto& value : frame.rawEulerDegrees)
        value = readNative<float> (payload, offset);
    for (auto& value : frame.rawTranslation)
        value = readNative<float> (payload, offset);

    auto allFinite = std::isfinite (frame.sourceTimestampSeconds)
                  && std::isfinite (frame.cameraWidth)
                  && std::isfinite (frame.cameraHeight)
                  && std::isfinite (rightEyeOpen)
                  && std::isfinite (leftEyeOpen)
                  && std::isfinite (frame.fit3DError);
    for (const auto value : frame.rawQuaternion)
        allFinite = allFinite && std::isfinite (value);
    for (const auto value : frame.rawEulerDegrees)
        allFinite = allFinite && std::isfinite (value);
    for (const auto value : frame.rawTranslation)
        allFinite = allFinite && std::isfinite (value);

    double confidenceTotal = 0.0;
    for (std::size_t index = 0; index < OpenSeeFacePacketParser::landmarkCount; ++index)
    {
        const auto value = readNative<float> (payload, offset);
        allFinite = allFinite && std::isfinite (value);
        confidenceTotal += value;
    }
    frame.meanRawLandmarkConfidence = (float) (confidenceTotal
        / (double) OpenSeeFacePacketParser::landmarkCount);
    allFinite = allFinite && std::isfinite (confidenceTotal)
              && std::isfinite (frame.meanRawLandmarkConfidence);

    // facetracker.py internally names row/column (x,y), then writes (y,x).
    // On the wire this is IMAGE (x,y), as readVector2 in official OpenSee.cs.
    // Only the first 66 points are facial landmarks; 66/67 are optional pupils.
    // Exclude pupils from lateral position so disabled gaze cannot bias it.
    double imageXTotal = 0.0, imageYTotal = 0.0;
    for (std::size_t index = 0; index < OpenSeeFacePacketParser::landmarkCount; ++index)
    {
        const auto imageX = readNative<float> (payload, offset);
        const auto imageY = readNative<float> (payload, offset);
        allFinite = allFinite && std::isfinite (imageY) && std::isfinite (imageX);
        frame.imageLandmarks[index] = { imageX, imageY };
        if (index < OpenSeeFacePacketParser::faceLandmarkCount)
        {
            imageXTotal += imageX;
            imageYTotal += imageY;
        }
    }

    // 70 fitted 3D points (x,-y,-z) and fourteen feature values follow.
    constexpr std::size_t trailingFloatCount = 70 * 3 + 14;
    for (std::size_t index = 0; index < trailingFloatCount; ++index)
    {
        const auto value = readNative<float> (payload, offset);
        allFinite = allFinite && std::isfinite (value);
    }
    allFinite = allFinite && std::isfinite (imageXTotal);

    if (offset != OpenSeeFacePacketParser::bytesPerFace)
    {
        result.error = OpenSeeFacePacketError::invalidDatagramSize;
        return result;
    }

    if (! allFinite)
    {
        result.error = OpenSeeFacePacketError::nonFiniteValue;
        return result;
    }

    if (frame.cameraWidth <= 0.0f || frame.cameraHeight <= 0.0f)
    {
        result.error = OpenSeeFacePacketError::invalidCameraDimensions;
        return result;
    }

    frame.meanNormalizedImageX = imageXTotal
        / ((double) OpenSeeFacePacketParser::faceLandmarkCount * (double) frame.cameraWidth);
    frame.meanNormalizedImageY = imageYTotal
        / ((double) OpenSeeFacePacketParser::faceLandmarkCount * (double) frame.cameraHeight);
    if (! std::isfinite (frame.meanNormalizedImageX) || ! std::isfinite (frame.meanNormalizedImageY))
    {
        result.error = OpenSeeFacePacketError::nonFiniteValue;
        return result;
    }

    if (frame.fit3DError < 0.0f)
    {
        result.error = OpenSeeFacePacketError::invalidFitError;
        return result;
    }

    frame.sparcPose = OpenSeeFacePacketParser::toSparcNeutralPose (
        frame.rawEulerDegrees);
    return result;
}
} // namespace

OpenSeeFacePacketParseResult OpenSeeFacePacketParser::parseDatagram (
    std::span<const std::byte> payload) noexcept
{
    OpenSeeFacePacketParseResult result;
    if (payload.empty())
        return result;

    if (payload.size() % bytesPerFace != 0)
    {
        result.error = OpenSeeFacePacketError::invalidDatagramSize;
        return result;
    }

    result.faceCount = payload.size() / bytesPerFace;
    std::optional<OpenSeeFaceFrame> firstUsable;
    std::optional<OpenSeeFaceFrame> preferred;
    bool preferredWasPresent = false;

    for (std::size_t index = 0; index < result.faceCount; ++index)
    {
        const auto record = parseRecord (payload.subspan (index * bytesPerFace,
                                                          bytesPerFace));
        if (record.error != OpenSeeFacePacketError::none)
        {
            result.error = record.error;
            return result;
        }

        if (record.frame.faceId == preferredFaceId)
        {
            preferredWasPresent = true;
            if (record.frame.got3D)
                preferred = record.frame;
        }
        else if (record.frame.got3D && ! firstUsable.has_value())
        {
            firstUsable = record.frame;
        }
    }

    // If id zero is in the datagram but has no valid 3D fit, do not switch to
    // another person's face for a single frame. Let the last pose age stale.
    if (preferredWasPresent && ! preferred.has_value())
    {
        result.error = OpenSeeFacePacketError::noUsable3DFace;
        return result;
    }

    if (preferred.has_value())
    {
        result.selectedFrame = *preferred;
        result.selectedPreferredFace = true;
        result.error = OpenSeeFacePacketError::none;
        return result;
    }

    if (firstUsable.has_value())
    {
        result.selectedFrame = *firstUsable;
        result.error = OpenSeeFacePacketError::none;
        return result;
    }

    result.error = OpenSeeFacePacketError::noUsable3DFace;
    return result;
}

Pose6D OpenSeeFacePacketParser::toSparcNeutralPose (
    const std::array<float, 3>& rawEulerDegrees) noexcept
{
    return {
        0.0,
        0.0,
        0.0,
        wrapDegrees (- (double) rawEulerDegrees[1]),
        wrapDegrees (- ((double) rawEulerDegrees[0] + 180.0)),
        wrapDegrees ((double) rawEulerDegrees[2] - 90.0)
    };
}
} // namespace xtc::head_tracking
