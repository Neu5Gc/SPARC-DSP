#pragma once

#include "HeadTracking/HeadTrackingTypes.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

namespace xtc::head_tracking
{
enum class OpenSeeFacePacketError
{
    none,
    emptyDatagram,
    invalidDatagramSize,
    invalid3DFlag,
    nonFiniteValue,
    invalidCameraDimensions,
    invalidFitError,
    noUsable3DFace
};

struct OpenSeeFaceFrame
{
    double sourceTimestampSeconds = 0.0;
    std::int32_t faceId = -1;
    float cameraWidth = 0.0f;
    float cameraHeight = 0.0f;
    bool got3D = false;
    float fit3DError = 0.0f;
    std::array<float, 4> rawQuaternion {};
    std::array<float, 3> rawEulerDegrees {};
    std::array<float, 3> rawTranslation {};
    // Mean of OpenSeeFace's raw landmark heatmap maxima. This is deliberately
    // not normalized or presented as a probability/percentage.
    float meanRawLandmarkConfidence = 0.0f;
    // Mean X of the 66 facial landmarks (excluding the two optional pupils) divided by cameraWidth. This is a
    // source-native image coordinate for later C/L/R calibration, not a
    // physical position or a solvePnP translation.
    double meanNormalizedImageX = 0.0;
    double meanNormalizedImageY = 0.0;
    // Camera pixel coordinates in x,y order, from the actual UDP face packet.
    std::array<std::array<float, 2>, 68> imageLandmarks {};
    Pose6D sparcPose;
};

struct OpenSeeFacePacketParseResult
{
    OpenSeeFaceFrame selectedFrame;
    OpenSeeFacePacketError error = OpenSeeFacePacketError::emptyDatagram;
    std::size_t faceCount = 0;
    bool selectedPreferredFace = false;

    [[nodiscard]] bool succeeded() const noexcept
    {
        return error == OpenSeeFacePacketError::none;
    }
};

/** Parser for the native little-endian packet emitted by OpenSeeFace v1.20.4.

    One face occupies exactly 1785 bytes. OpenSeeFace concatenates face records
    into a single UDP datagram when multiple faces are active. Face id zero is
    deliberately preferred so another person cannot silently displace the
    primary listener merely because record order changed.
*/
class OpenSeeFacePacketParser final
{
public:
    static constexpr std::size_t bytesPerFace = 1785;
    static constexpr std::size_t landmarkCount = 68;
    static constexpr std::size_t faceLandmarkCount = 66;
    static constexpr std::int32_t preferredFaceId = 0;

    [[nodiscard]] static OpenSeeFacePacketParseResult parseDatagram (
        std::span<const std::byte> payload) noexcept;

    /** Convert OpenCV RQDecomp3x3 angles to SPARC's neutral convention.

        OpenSeeFace's neutral pose is approximately (-180, 0, +90) degrees in
        its raw Euler triplet. The conversion follows the official v1.20.4
        OpenSee receiver: pitch=-(x+180), yaw=-y, roll=z-90, wrapped to
        [-180, 180). Translation is intentionally zero because solvePnP uses
        the tracker's adaptive face-model scale, not calibrated centimetres.
    */
    [[nodiscard]] static Pose6D toSparcNeutralPose (
        const std::array<float, 3>& rawEulerDegrees) noexcept;
};
} // namespace xtc::head_tracking
