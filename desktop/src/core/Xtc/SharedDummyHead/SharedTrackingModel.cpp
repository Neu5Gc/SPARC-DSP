#include "SharedTrackingModel.h"

#include "RigidSphereHrtf.h"
#include "GeometrySharedHrtf.h"
#include "SharedDummyHeadBrirBuilder.h"
#include "SharedDummyHeadSofaSource.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace xtc::shared_dummy_head
{
namespace
{
constexpr double speedOfSoundMetresPerSecond = 343.0;
constexpr int fractionalKernelRadius = 32;
constexpr int maximumSourceLength = 131072;
constexpr int maximumOutputLength = 262144;

void clampFinite (double& value, double fallback, double minimum, double maximum) noexcept
{
    value = std::isfinite (value) ? std::clamp (value, minimum, maximum) : fallback;
}

bool validGeometry (const TrackingSettings& input)
{
    auto clean = input;
    clean.sanitise();
    // Persistence/UI may sanitise first. A direct DSP request with invalid
    // physical input fails explicitly instead of silently changing its model.
    return std::isfinite (input.lateralUnitsToCm)
        && input.acousticModel == clean.acousticModel
        && input.speakerDistanceCm == clean.speakerDistanceCm
        && input.hrtfElevationDegrees == clean.hrtfElevationDegrees
        && input.hrtfEarReference == clean.hrtfEarReference
        && input.templateTiming == clean.templateTiming
        && input.speakerHeightCm == clean.speakerHeightCm
        && input.earSpacingCm == clean.earSpacingCm
        && input.referenceEarSpacingCm == clean.referenceEarSpacingCm
        && input.speakerSpacingCm == clean.speakerSpacingCm
        && input.listeningDistanceCm == clean.listeningDistanceCm
        && input.lateralRangeCm == clean.lateralRangeCm
        && input.yawRangeDegrees == clean.yawRangeDegrees
        && input.motionAxis == clean.motionAxis;
}

const BinauralResponse* findResponse (const SofaSource& source, int elevation, int azimuth)
{
    const auto row = source.frontalResponsesByElevationAndAzimuthDeg.find (elevation);
    if (row == source.frontalResponsesByElevationAndAzimuthDeg.end())
        return nullptr;
    const auto response = row->second.find (azimuth);
    return response == row->second.end() ? nullptr : &response->second;
}

bool validResponse (const BinauralResponse& response, int length)
{
    const auto validChannel = [length] (const std::vector<float>& samples)
    {
        return samples.size() == (size_t) length
            && std::all_of (samples.begin(), samples.end(), [] (float value) { return std::isfinite (value); });
    };
    const auto validDelay = [] (double seconds)
    {
        return std::isfinite (seconds) && std::abs (seconds) <= 0.1;
    };
    return validChannel (response.leftEar) && validChannel (response.rightEar)
        && validDelay (response.leftDelaySeconds) && validDelay (response.rightDelaySeconds);
}

// Far-field rigid-sphere Woodworth ITD, signed positive for a source to the
// listener's left (right-ear arrival minus left-ear arrival). Apply only a
// difference relative to the reference pose/width: the HRIR already has ITD.
double sphericalItdSeconds (double angleRadians, double earSpacingMetres)
{
    const auto angle = std::clamp (std::abs (angleRadians), 0.0, juce::MathConstants<double>::pi);
    const auto arc = angle <= juce::MathConstants<double>::halfPi
        ? angle : juce::MathConstants<double>::pi - angle;
    const auto itd = 0.5 * earSpacingMetres / speedOfSoundMetresPerSecond * (arc + std::sin (angle));
    return std::copysign (itd, angleRadians);
}

// Finite, causal, DC-normalized windowed-sinc delay. The bank-wide leading
// guard covers advances plus the entire FIR support; trailing storage covers
// every source sample and every interpolation tap. Integer delays are exact.
std::vector<float> delayAndScale (const std::vector<float>& input, double delaySamples,
                                 double gain, int outputLength)
{
    std::vector<float> output ((size_t) outputLength, 0.0f);
    const auto nearest = std::round (delaySamples);
    if (std::abs (delaySamples - nearest) < 1.0e-9)
    {
        const auto offset = (size_t) nearest;
        for (size_t sample = 0; sample < input.size(); ++sample)
            output[sample + offset] = (float) ((double) input[sample] * gain);
        return output;
    }

    const auto integerDelay = (int) std::floor (delaySamples);
    const auto fraction = delaySamples - (double) integerDelay;
    std::array<double, fractionalKernelRadius * 2 + 1> kernel {};
    auto sum = 0.0;
    for (int tap = -fractionalKernelRadius; tap <= fractionalKernelRadius; ++tap)
    {
        const auto x = (double) tap - fraction;
        const auto phase = juce::MathConstants<double>::pi * x;
        const auto sinc = std::abs (x) < 1.0e-12 ? 1.0 : std::sin (phase) / phase;
        const auto window = std::abs (x) <= fractionalKernelRadius
            ? 0.42 + 0.5 * std::cos (phase / fractionalKernelRadius)
                   + 0.08 * std::cos (2.0 * phase / fractionalKernelRadius)
            : 0.0;
        const auto coefficient = sinc * window;
        kernel[(size_t) (tap + fractionalKernelRadius)] = coefficient;
        sum += coefficient;
    }

    for (size_t sample = 0; sample < input.size(); ++sample)
    {
        const auto value = (double) input[sample] * gain / sum;
        if (value == 0.0)
            continue;
        for (int tap = -fractionalKernelRadius; tap <= fractionalKernelRadius; ++tap)
        {
            const auto index = (int) sample + integerDelay + tap;
            jassert (juce::isPositiveAndBelow (index, outputLength));
            output[(size_t) index] += (float) (value * kernel[(size_t) (tap + fractionalKernelRadius)]);
        }
    }
    return output;
}
} // namespace

void TrackingSettings::sanitise() noexcept
{
    acousticModel = acousticModel >= 0 && acousticModel <= 2 ? acousticModel : 0;
    clampFinite (speakerDistanceCm, 150.0, 40.0, 700.0);
    hrtfElevationDegrees = hrtfElevationDegrees <= -15 ? -30 : hrtfElevationDegrees >= 15 ? 30 : 0;
    hrtfEarReference = hrtfEarReference == 2 ? 2 : 1;
    templateTiming = templateTiming == 0 ? 0 : 1;
    clampFinite (speakerHeightCm, 0.0, -100.0, 100.0);
    clampFinite (earSpacingCm, 17.5, 10.0, 25.0);
    clampFinite (referenceEarSpacingCm, 17.5, 10.0, 25.0);
    clampFinite (speakerSpacingCm, 150.0, 20.0, 500.0);
    clampFinite (listeningDistanceCm, 130.0, 40.0, 500.0);
    clampFinite (lateralRangeCm, 4.0, 0.5, 15.0);
    clampFinite (yawRangeDegrees, 15.0, 1.0, 30.0);
    motionAxis = motionAxis == 1 ? 1 : 0;
    if (! std::isfinite (lateralUnitsToCm) || std::abs (lateralUnitsToCm) < 1.0e-6 || std::abs (lateralUnitsToCm) > 1.0e6)
    {
        lateralUnitsToCm = 1.0;
        lateralCalibrationValid = false;
    }
    if (lateralCalibrationSourceId.isEmpty())
        lateralCalibrationValid = false;
    yawDirectionSign = yawDirectionSign == -1 ? -1 : 1;
    webcamScaleMethod = webcamScaleMethod == 0 ? 0 : 1;
    clampFinite (faceWidthOffsetCm, 0.0, -8.0, 8.0);
    clampFinite (noseToHeadCentreCm, 9.0, 0.0, 20.0);
}

TrackingBankBuildResult::operator bool() const noexcept
{
    return error.isEmpty()
        && std::all_of (measurements.begin(), measurements.end(), [] (const auto& item) { return item != nullptr; });
}

juce::String describeSharedTrackingSettings (const TrackingSettings& settings)
{
    if (settings.acousticModel == 2)
        return "Shared HRTF: geometry + 5128"
            + juce::String ("\nSpeaker separation / speaker-to-head distance: ")
            + juce::String (settings.speakerSpacingCm, 1) + " / " + juce::String (settings.speakerDistanceCm, 1) + " cm"
            + "\nEar spacing: " + juce::String (settings.earSpacingCm, 1) + " cm | Elevation: "
            + juce::String (settings.hrtfElevationDegrees) + " deg | "
            + (settings.hrtfEarReference == 1 ? "Left-ear reference" : "Right-ear reference")
            + "\nTemplate timing: " + (settings.templateTiming == 1
                ? "model-assumed common arrival" : "stored timing comparison")
            + "\n5128 complex detail is interpolated after sphere normalization; geometry changes diffraction, delay and distance gain."
            + "\nOne ear profile is mirrored. Reference radius 9 cm and SOFA distance 1.4 m are model assumptions."
            + "\nSource phase/distance and high-frequency accuracy are uncertain; this is not a personal measurement.";
    if (settings.acousticModel == 1)
        return "Shared HRTF tracking: analytic rigid sphere (Experimental)"
            + juce::String ("\nHead diameter / antipodal ear spacing: ") + juce::String (settings.earSpacingCm, 1) + " cm"
            + "\nSpeaker separation / forward distance / height: " + juce::String (settings.speakerSpacingCm, 1)
            + " / " + juce::String (settings.listeningDistanceCm, 1) + " / " + juce::String (settings.speakerHeightCm, 1) + " cm"
            + "\nMotion: " + (settings.motionAxis == 1
                ? "yaw +/-" + juce::String (settings.yawRangeDegrees, 1) + " deg"
                : "lateral +/-" + juce::String (settings.lateralRangeCm, 1) + " cm")
            + "\nFour finite-distance paths include frequency-dependent head diffraction and phase at 343 m/s."
            + "\nNo SOFA, reference-ear width or manual HRIR offsets are used. Only the selected motion axis is modeled."
            + "\nNo pinna, ear-canal, torso or room response. Equivalence to 5128 or personal measurements is unverified.";
    return "Shared HRTF tracking: fixed spectral approximation"
        + juce::String ("\nEar spacing: ") + juce::String (settings.earSpacingCm, 1) + " cm"
        + "\nModel reference ear spacing: " + juce::String (settings.referenceEarSpacingCm, 1) + " cm"
        + "\nSpeaker separation / listening distance: " + juce::String (settings.speakerSpacingCm, 1)
        + " / " + juce::String (settings.listeningDistanceCm, 1) + " cm"
        + "\nMotion: " + (settings.motionAxis == 1
            ? "yaw +/-" + juce::String (settings.yawRangeDegrees, 1) + " deg"
            : "lateral +/-" + juce::String (settings.lateralRangeCm, 1) + " cm")
        + "\nPositive coordinates mean listener right. Only the selected motion axis is modeled."
        + "\nTiming uses a rigid-sphere ITD difference and relative head-center propagation at 343 m/s."
        + "\nGain uses relative head-center distance; pinna, torso, room reflections and motion-dependent spectral cues are unchanged.";
}

BuildResult buildSharedStaticBrir (Settings hrir, TrackingSettings geometry)
{
    if (geometry.acousticModel == 0)
        return buildSharedDummyHeadBrir (hrir);
    // Identical centre source/guard for both modes. The worker does this offline.
    auto bank = buildSharedTrackingBank (hrir, geometry);
    if (! bank) return { {}, bank.error, {} };
    return { std::move (bank.measurements[2]), {}, std::move (bank.summary) };
}

TrackingBankBuildResult buildSharedTrackingBank (Settings hrir, TrackingSettings geometry, const std::array<double,5>& coordinates)
{
    if (geometry.acousticModel == 1)
        return buildSharedTrackingBank (nullptr, hrir, geometry, coordinates);
    const auto source = loadBuiltInSofaSource();
    if (! source)
    {
        TrackingBankBuildResult result;
        result.error = source.error;
        return result;
    }
    return buildSharedTrackingBank (source.source, hrir, geometry, coordinates);
}

TrackingBankBuildResult buildSharedTrackingBank (std::shared_ptr<const SofaSource> source,
                                                 Settings hrir, TrackingSettings geometry, const std::array<double,5>& coordinates)
{
    TrackingBankBuildResult result;
    for (auto c : coordinates) if (!std::isfinite(c) || std::abs(c)>2.0)
    { result.error="Shared design neighbourhood coordinate is invalid."; return result; }
    if (! validGeometry (geometry))
    {
        result.error = "Shared HRTF tracking geometry is invalid or outside the supported range.";
        return result;
    }
    if (geometry.acousticModel == 1)
        return buildRigidSphereTrackingBank (geometry, coordinates);
    if (geometry.acousticModel == 2)
        return buildGeometrySharedTrackingBank (std::move (source), geometry, coordinates);
    if (source == nullptr || ! source->isValid() || source->sampleRate < 8000.0
        || source->sampleRate > 384000.0 || source->irLength > maximumSourceLength)
    {
        result.error = "Shared HRTF tracking SOFA source is unavailable or has an unsupported rate/length.";
        return result;
    }
    hrir.sanitise();
    const auto useRight = hrir.symmetrizeReference == SymmetrizeReference::right;
    const auto side = useRight ? -1 : 1;
    const auto* directResponse = findResponse (*source, hrir.elevationAngleDeg, side * hrir.ipsilateralAngleDeg);
    const auto* crossResponse = findResponse (*source, hrir.elevationAngleDeg, side * hrir.contralateralAngleDeg);
    if (directResponse == nullptr || crossResponse == nullptr
        || findResponse (*source, hrir.elevationAngleDeg, -side * hrir.ipsilateralAngleDeg) == nullptr
        || findResponse (*source, hrir.elevationAngleDeg, -side * hrir.contralateralAngleDeg) == nullptr)
    {
        result.error = "Shared HRTF tracking source does not contain the requested exact elevation/angles.";
        return result;
    }
    if (! validResponse (*directResponse, source->irLength) || ! validResponse (*crossResponse, source->irLength))
    {
        result.error = "Shared HRTF tracking source contains invalid HRIR samples, lengths or delays.";
        return result;
    }
    const auto& direct = useRight ? directResponse->rightEar : directResponse->leftEar;
    const auto& cross = useRight ? crossResponse->leftEar : crossResponse->rightEar;
    const auto directDataDelay = useRight ? directResponse->rightDelaySeconds : directResponse->leftDelaySeconds;
    const auto crossDataDelay = (useRight ? crossResponse->leftDelaySeconds : crossResponse->rightDelaySeconds)
        + (double) hrir.crossEarItdOffsetUs * 1.0e-6;
    const std::array<const std::vector<float>*, 4> referenceChannels { &direct, &cross, &cross, &direct };
    const std::array<double, 4> dataDelays { directDataDelay, crossDataDelay, crossDataDelay, directDataDelay };

    const auto halfSpeakerSpacing = geometry.speakerSpacingCm * 0.005;
    const auto forwardDistance = geometry.listeningDistanceCm * 0.01;
    const auto referenceDistance = std::hypot (halfSpeakerSpacing, forwardDistance);
    auto minimumDelay = std::numeric_limits<double>::infinity();
    auto maximumDelay = -std::numeric_limits<double>::infinity();
    for (size_t cell = 0; cell < coordinates.size(); ++cell)
    {
        const auto coordinate = coordinates[cell];
        const auto x = geometry.motionAxis == 0 ? coordinate * geometry.lateralRangeCm * 0.01 : 0.0;
        const auto yaw = geometry.motionAxis == 1
            ? coordinate * geometry.yawRangeDegrees * juce::MathConstants<double>::pi / 180.0 : 0.0;
        for (size_t speaker = 0; speaker < 2; ++speaker)
        {
            const auto speakerX = speaker == 0 ? -halfSpeakerSpacing : halfSpeakerSpacing;
            const auto dx = speakerX - x;
            const auto currentDistance = std::hypot (dx, forwardDistance);
            const auto referenceAngle = std::atan2 (-speakerX, forwardDistance);
            const auto currentAngle = std::atan2 (-dx, forwardDistance) + yaw;
            const auto itdDelta = sphericalItdSeconds (currentAngle, geometry.earSpacingCm * 0.01)
                                - sphericalItdSeconds (referenceAngle, geometry.referenceEarSpacingCm * 0.01);
            const auto commonPropagationDelta = (currentDistance - referenceDistance) / speedOfSoundMetresPerSecond;
            for (size_t ear = 0; ear < 2; ++ear)
            {
                const auto path = speaker * 2 + ear;
                const auto earItdDelta = (ear == 0 ? -0.5 : 0.5) * itdDelta;
                const auto delay = (dataDelays[path] + commonPropagationDelta + earItdDelta) * source->sampleRate;
                result.pathDelaySamples[cell][path] = delay;
                result.pathGains[cell][path] = referenceDistance / currentDistance;
                minimumDelay = std::min (minimumDelay, delay);
                maximumDelay = std::max (maximumDelay, delay);
            }
        }
    }

    result.commonDelaySamples = fractionalKernelRadius + std::ceil (std::max (0.0, -minimumDelay));
    const auto outputLength = source->irLength + (int) std::ceil (result.commonDelaySamples + maximumDelay)
                           + fractionalKernelRadius;
    if (outputLength <= 0 || outputLength > maximumOutputLength)
    {
        result.error = "Shared HRTF tracking delay exceeds the supported causal storage capacity.";
        return result;
    }
    for (size_t cell = 0; cell < result.measurements.size(); ++cell)
    {
        std::array<std::vector<float>, 4> channels;
        for (size_t path = 0; path < channels.size(); ++path)
        {
            channels[path] = delayAndScale (*referenceChannels[path],
                                           result.commonDelaySamples + result.pathDelaySamples[cell][path],
                                           result.pathGains[cell][path], outputLength);
            if (! std::all_of (channels[path].begin(), channels[path].end(),
                               [] (float sample) { return std::isfinite (sample); }))
            {
                result.measurements = {};
                result.error = "Shared HRTF tracking produced non-finite samples.";
                return result;
            }
        }
        result.measurements[cell] = BrirData::createFromChannels (
            "Shared HRTF tracking synthetic cell " + juce::String (coordinates[cell], 1),
            source->sampleRate, std::move (channels));
        if (result.measurements[cell] == nullptr)
        {
            result.measurements = {};
            result.error = "Shared HRTF tracking produced an invalid transfer function.";
            return result;
        }
    }
    result.summary = describeSharedTrackingSettings (geometry)
        + "\n" + describeSharedDummyHeadSettings (hrir)
        + "\nSource: " + source->sourceFile.getFullPathName()
        + "\nFive synthetic cells; these are not measured BRIRs."
        + "\nShared causal latency: " + juce::String (result.commonDelaySamples, 0)
        + " source samples (" + juce::String (result.commonDelaySamples * 1000.0 / source->sampleRate, 3) + " ms)."
        + "\nFractional delay: 65-tap Blackman-windowed sinc (validated through 75% Nyquist); integer delays are exact; full HRIR tails retained.";
    return result;
}
} // namespace xtc::shared_dummy_head
