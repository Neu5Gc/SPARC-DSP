#include "GeometrySharedHrtf.h"
#include "RigidSphereHrtf.h"
#include "Spatialization/FftPlanCache.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace xtc::shared_dummy_head
{
namespace
{
using Complex = std::complex<double>;
using Ring = std::map<int, BinauralResponse>;
constexpr double pi = juce::MathConstants<double>::pi;
constexpr double soundSpeed = 343.0;
constexpr int fftOrder = 12;
constexpr int leadingEdgeSamples = 64;
constexpr int trailingEdgeSamples = 512;
constexpr double maximumEdgeEnergyRatio = 1.0e-6;
constexpr double minimumReferenceMagnitude = 1.0e-6;

bool finite (Complex value) { return std::isfinite (value.real()) && std::isfinite (value.imag()); }
bool supportedElevation (int value) { return value == -30 || value == 0 || value == 30; }
bool inRange (double value, double low, double high)
{
    return std::isfinite (value) && value >= low && value <= high;
}

double wrapAzimuth (double value)
{
    value = std::remainder (value, 360.0);
    return value <= -180.0 ? value + 360.0 : value;
}

double bandLimitGain (double frequency)
{
    return frequency <= 20000.0 ? 1.0
         : 0.5 + 0.5 * std::cos (pi * (frequency - 20000.0) / 4000.0);
}

juce::String validateModelSettings (const TrackingSettings& settings)
{
    if (! inRange (settings.earSpacingCm, 10.0, 25.0)
        || ! supportedElevation (settings.hrtfElevationDegrees)
        || (settings.hrtfEarReference != 1 && settings.hrtfEarReference != 2)
        || (settings.templateTiming != 0 && settings.templateTiming != 1))
        return "Shared HRTF ear width, elevation, ear reference or timing policy is invalid.";
    return {};
}

juce::String validateSource (const SofaSource& source, const TrackingSettings& settings, bool completeRing)
{
    if (source.sampleRate != geometrySharedSampleRate || source.irLength <= 0
        || source.irLength > geometrySharedFftSize / 2
        || ! std::isfinite (source.measurementDistanceMetres)
        || source.measurementDistanceMetres <= geometrySharedReferenceRadiusMetres)
        return "Shared HRTF requires finite 48 kHz templates of at most 2048 samples and a valid source distance.";
    if (settings.templateTiming == 1 && ! source.auditedPeakAligned)
        return "Modelled template timing requires the audited peak-aligned 5128 source; use stored timing for other data.";
    const auto found = source.responsesByElevationAndAzimuthDeg.find (settings.hrtfElevationDegrees);
    if (found == source.responsesByElevationAndAzimuthDeg.end() || found->second.size() < 2)
        return "Shared HRTF has no reviewed azimuth ring at the selected elevation.";
    const auto& ring = found->second;
    if (completeRing && ring.size() != 72)
        return "Shared HRTF requires all 72 reviewed directions of the selected 5-degree ring.";
    if (ring.count (-180) != 0 && ring.count (180) != 0)
        return "Shared HRTF contains two responses for the same rear direction.";
    for (const auto& [angle, response] : ring)
    {
        if (angle < -180 || angle > 180 || angle % 5 != 0
            || response.leftEar.size() != (size_t) source.irLength
            || response.rightEar.size() != (size_t) source.irLength
            || ! std::isfinite (response.leftDelaySeconds) || ! std::isfinite (response.rightDelaySeconds))
            return "Shared HRTF contains an invalid direction, channel length or SOFA delay.";
        for (const auto* ear : { &response.leftEar, &response.rightEar })
        {
            auto energy = 0.0;
            for (const auto sample : *ear)
            {
                if (! std::isfinite (sample))
                    return "Shared HRTF contains a non-finite measured sample.";
                energy += (double) sample * sample;
            }
            if (! std::isfinite (energy) || energy <= 0.0)
                return "Shared HRTF contains an empty or invalid-energy ear response.";
        }
    }
    return {};
}

struct Bracket
{
    int first = 0, second = 0;
    double fraction = 0.0;
    juce::String error;
};

Bracket findBracket (const Ring& ring, double azimuth)
{
    Bracket result;
    if (! std::isfinite (azimuth) || ring.size() < 2)
    {
        result.error = "Shared HRTF cannot interpolate an invalid azimuth or empty ring.";
        return result;
    }
    azimuth = wrapAzimuth (azimuth);
    auto upper = ring.lower_bound ((int) std::ceil (azimuth - 1.0e-10));
    auto upperAngle = 0.0;
    if (upper == ring.end()) { upper = ring.begin(); upperAngle = upper->first + 360.0; }
    else upperAngle = (double) upper->first;
    if (std::abs (upperAngle - azimuth) < 1.0e-9)
    {
        result.first = result.second = upper->first;
        return result;
    }
    auto lower = upper;
    if (lower == ring.begin()) lower = std::prev (ring.end());
    else --lower;
    auto lowerAngle = (double) lower->first;
    if (lowerAngle >= upperAngle) lowerAngle -= 360.0;
    if (upperAngle > 180.0 && lowerAngle < azimuth - 180.0) lowerAngle += 360.0;
    const auto gap = upperAngle - lowerAngle;
    if (gap <= 0.0 || gap > 10.0 + 1.0e-9 || azimuth < lowerAngle || azimuth > upperAngle)
    {
        result.error = "Shared HRTF interpolation would cross an unsupported gap larger than 10 degrees.";
        return result;
    }
    result.first = lower->first;
    result.second = upper->first;
    result.fraction = (azimuth - lowerAngle) / gap;
    return result;
}

int selectedEar (const TrackingSettings& settings) { return settings.hrtfEarReference == 1 ? 0 : 1; }
double templateAzimuth (double azimuth, int ear, const TrackingSettings& settings)
{
    return ear == selectedEar (settings) ? azimuth : -azimuth;
}

double templateEarDelay (const BinauralResponse& response, const TrackingSettings& settings)
{
    return selectedEar (settings) == 0 ? response.leftDelaySeconds : response.rightDelaySeconds;
}

const std::vector<float>& templateSamples (const BinauralResponse& response, const TrackingSettings& settings)
{
    return selectedEar (settings) == 0 ? response.leftEar : response.rightEar;
}

double nodeTiming (int angle, const SofaSource& source, const TrackingSettings& settings)
{
    return settings.templateTiming == 1
        ? geometrySharedTemplateTimingSeconds ((double) angle, (double) settings.hrtfElevationDegrees,
                                               source.measurementDistanceMetres) : 0.0;
}

Complex referenceSphere (double frequency, int angle, const SofaSource& source, const TrackingSettings& settings)
{
    const auto cosine = (selectedEar (settings) == 0 ? 1.0 : -1.0)
        * std::sin (angle * pi / 180.0) * std::cos (settings.hrtfElevationDegrees * pi / 180.0);
    return rigidSphereResponse (frequency, geometrySharedReferenceRadiusMetres,
                                 source.measurementDistanceMetres, cosine);
}

Complex measuredResponse (const std::vector<float>& samples, double frequency)
{
    auto value = Complex {};
    const auto increment = -2.0 * pi * frequency / geometrySharedSampleRate;
    for (size_t i = 0; i < samples.size(); ++i)
        value += (double) samples[i] * std::polar (1.0, increment * (double) i);
    return value;
}

Complex physicalTarget (const SofaSource& source, const TrackingSettings& settings, double frequency,
                        double distance, double earCosine)
{
    const auto sphere = rigidSphereResponse (frequency, settings.earSpacingCm * 0.005, distance, earCosine);
    return sphere * std::polar (source.measurementDistanceMetres / distance,
        -2.0 * pi * frequency * (distance - source.measurementDistanceMetres) / soundSpeed);
}

struct ResidualCache
{
    const SofaSource& source;
    const TrackingSettings& settings;
    std::map<int, std::vector<Complex>> nodes;
    juce::String error;

    const std::vector<Complex>* get (int angle)
    {
        if (const auto found = nodes.find (angle); found != nodes.end()) return &found->second;
        const auto& response = source.responsesByElevationAndAzimuthDeg.at (settings.hrtfElevationDegrees).at (angle);
        const auto& samples = templateSamples (response, settings);
        std::vector<std::complex<float>> input ((size_t) geometrySharedFftSize), output (input.size());
        for (size_t i = 0; i < samples.size(); ++i) input[i] = { samples[i], 0.0f };
        xtc::spatial::FftPlanCache::get (fftOrder).perform (input.data(), output.data(), false);
        const auto delay = templateEarDelay (response, settings) + nodeTiming (angle, source, settings);
        auto& values = nodes[angle];
        values.resize ((size_t) geometrySharedFftSize / 2 + 1);
        for (int bin = 0; bin <= geometrySharedFftSize / 2; ++bin)
        {
            const auto frequency = (double) bin * geometrySharedSampleRate / geometrySharedFftSize;
            const auto reference = referenceSphere (frequency, angle, source, settings);
            if (! finite (reference) || std::abs (reference) < minimumReferenceMagnitude)
            {
                error = "Shared HRTF reference sphere is non-finite or too small for unregularised residual division.";
                return nullptr;
            }
            const auto value = Complex (output[(size_t) bin]) * std::polar (1.0, -2.0 * pi * frequency * delay) / reference;
            if (! finite (value))
            {
                error = "Shared HRTF measured residual or SOFA delay is non-finite.";
                return nullptr;
            }
            values[(size_t) bin] = value;
        }
        return &values;
    }
};
} // namespace

GeometrySharedLayout resolveGeometrySharedLayout (const TrackingSettings& settings)
{
    GeometrySharedLayout result;
    result.error = validateModelSettings (settings);
    if (result.error.isNotEmpty()) return result;
    if (! inRange (settings.speakerSpacingCm, 20.0, 500.0)
        || ! inRange (settings.speakerDistanceCm, 40.0, 700.0)
        || ! inRange (settings.lateralRangeCm, 0.5, 15.0)
        || ! inRange (settings.yawRangeDegrees, 1.0, 30.0)
        || (settings.motionAxis != 0 && settings.motionAxis != 1))
    {
        result.error = "Shared HRTF speaker geometry or tracking range is outside the supported range.";
        return result;
    }
    result.halfSpeakerSpacingMetres = settings.speakerSpacingCm * 0.005;
    result.speakerDistanceMetres = settings.speakerDistanceCm * 0.01;
    const auto elevation = settings.hrtfElevationDegrees * pi / 180.0;
    const auto horizontalDistance = result.speakerDistanceMetres * std::cos (elevation);
    if (horizontalDistance <= result.halfSpeakerSpacingMetres)
    {
        result.error = "Speaker distance is too short for the selected separation and elevation. Increase the distance or reduce separation.";
        return result;
    }
    result.forwardDistanceMetres = std::sqrt (horizontalDistance * horizontalDistance
        - result.halfSpeakerSpacingMetres * result.halfSpeakerSpacingMetres);
    result.speakerHeightMetres = result.speakerDistanceMetres * std::sin (elevation);
    return result;
}

GeometrySharedPath geometrySharedPathAt (const TrackingSettings& settings, double coordinate, int path)
{
    GeometrySharedPath result;
    const auto layout = resolveGeometrySharedLayout (settings);
    if (! layout) { result.error = layout.error; return result; }
    if (! inRange (coordinate, -2.0, 2.0) || path < 0 || path > 3)
    {
        result.error = "Shared HRTF pose coordinate or response channel is invalid.";
        return result;
    }
    const auto headX = settings.motionAxis == 0 ? coordinate * settings.lateralRangeCm * 0.01 : 0.0;
    const auto yaw = settings.motionAxis == 1 ? coordinate * settings.yawRangeDegrees * pi / 180.0 : 0.0;
    const auto dx = (path < 2 ? -1.0 : 1.0) * layout.halfSpeakerSpacingMetres - headX;
    const auto headSide = dx * std::cos (yaw) - layout.forwardDistanceMetres * std::sin (yaw);
    const auto headFront = dx * std::sin (yaw) + layout.forwardDistanceMetres * std::cos (yaw);
    result.sourceDistanceMetres = std::sqrt (dx * dx + layout.forwardDistanceMetres * layout.forwardDistanceMetres
        + layout.speakerHeightMetres * layout.speakerHeightMetres);
    result.azimuthDegrees = wrapAzimuth (std::atan2 (-headSide, headFront) * 180.0 / pi);
    result.sourceEarCosine = (path % 2 == 0 ? -headSide : headSide) / result.sourceDistanceMetres;
    return result;
}

double geometrySharedTemplateTimingSeconds (double azimuth, double elevation, double distance)
{
    constexpr auto radius = geometrySharedReferenceRadiusMetres;
    if (! std::isfinite (azimuth) || ! inRange (elevation, -90.0, 90.0)
        || ! std::isfinite (distance) || distance <= radius)
        return std::numeric_limits<double>::quiet_NaN();
    const auto cosine = std::clamp (std::abs (std::sin (azimuth * pi / 180.0)
                                               * std::cos (elevation * pi / 180.0)), 0.0, 1.0);
    const auto ratio = radius / distance;
    const auto shortestPath = cosine >= ratio
        ? std::sqrt (distance * distance + radius * radius - 2.0 * distance * radius * cosine)
        : std::sqrt (distance * distance - radius * radius)
            + radius * (std::acos (cosine) - std::acos (ratio));
    return (shortestPath - distance) / soundSpeed;
}

GeometrySharedSpectrumResult evaluateGeometrySharedDirectionSpectrum (
    const SofaSource& source, const TrackingSettings& settings, double frequency,
    double azimuth, double distance, double earCosine, int ear)
{
    GeometrySharedSpectrumResult result;
    result.error = validateModelSettings (settings);
    if (result.error.isEmpty()) result.error = validateSource (source, settings, false);
    if (result.error.isNotEmpty()) return result;
    if (! inRange (frequency, 0.0, geometrySharedSampleRate * 0.5)
        || ! std::isfinite (azimuth) || ! std::isfinite (distance)
        || distance <= settings.earSpacingCm * 0.005
        || ! inRange (earCosine, -1.0, 1.0) || (ear != 0 && ear != 1))
    {
        result.error = "Shared HRTF spectrum request has invalid frequency, direction, distance or ear.";
        return result;
    }
    const auto& ring = source.responsesByElevationAndAzimuthDeg.at (settings.hrtfElevationDegrees);
    const auto bracket = findBracket (ring, templateAzimuth (azimuth, ear, settings));
    if (bracket.error.isNotEmpty()) { result.error = bracket.error; return result; }
    Complex values[2];
    const int angles[2] { bracket.first, bracket.second };
    for (int index = 0; index < 2; ++index)
    {
        const auto angle = angles[index];
        const auto& response = ring.at (angle);
        const auto reference = referenceSphere (frequency, angle, source, settings);
        if (! finite (reference) || std::abs (reference) < minimumReferenceMagnitude)
        {
            result.error = "Shared HRTF reference sphere is non-finite or too small for unregularised residual division.";
            return result;
        }
        const auto delay = templateEarDelay (response, settings) + nodeTiming (angle, source, settings);
        values[index] = measuredResponse (templateSamples (response, settings), frequency)
            * std::polar (1.0, -2.0 * pi * frequency * delay) / reference;
    }
    result.response = (values[0] * (1.0 - bracket.fraction) + values[1] * bracket.fraction)
        * physicalTarget (source, settings, frequency, distance, earCosine);
    if (! finite (result.response)) result.error = "Shared HRTF spectrum is non-finite.";
    return result;
}

GeometrySharedSpectrumResult evaluateGeometrySharedPathSpectrum (
    const SofaSource& source, const TrackingSettings& settings, double coordinate, int path, double frequency)
{
    const auto resolved = geometrySharedPathAt (settings, coordinate, path);
    if (! resolved) return { {}, resolved.error };
    return evaluateGeometrySharedDirectionSpectrum (source, settings, frequency, resolved.azimuthDegrees,
        resolved.sourceDistanceMetres, resolved.sourceEarCosine, path % 2);
}

TrackingBankBuildResult buildGeometrySharedTrackingBank (
    std::shared_ptr<const SofaSource> source, const TrackingSettings& settings, const std::array<double,5>& coordinates)
{
    TrackingBankBuildResult result;
    const auto layout = resolveGeometrySharedLayout (settings);
    if (! layout) { result.error = layout.error; return result; }
    if (! source) { result.error = "Shared HRTF 5128 source is unavailable."; return result; }
    result.error = validateSource (*source, settings, true);
    if (result.error.isNotEmpty()) return result;
    result.commonDelaySamples = geometrySharedCommonDelaySamples;
    ResidualCache cache { *source, settings };
    const auto& fft = xtc::spatial::FftPlanCache::get (fftOrder);
    std::vector<std::complex<float>> spectrum ((size_t) geometrySharedFftSize), timeDomain (spectrum.size());
    const auto& ring = source->responsesByElevationAndAzimuthDeg.at (settings.hrtfElevationDegrees);
    auto worstEdge = 0.0;
    for (size_t cell = 0; cell < coordinates.size(); ++cell)
    {
        std::array<std::vector<float>, 4> channels;
        for (int path = 0; path < 4; ++path)
        {
            const auto resolved = geometrySharedPathAt (settings, coordinates[cell], path);
            if (! resolved) { result.measurements = {}; result.error = resolved.error; return result; }
            const auto bracket = findBracket (ring, templateAzimuth (resolved.azimuthDegrees, path % 2, settings));
            if (bracket.error.isNotEmpty()) { result.measurements = {}; result.error = bracket.error; return result; }
            const auto centreDelay = (resolved.sourceDistanceMetres - source->measurementDistanceMetres) / soundSpeed;
            result.pathDelaySamples[cell][(size_t) path] = centreDelay * geometrySharedSampleRate;
            result.pathGains[cell][(size_t) path] = source->measurementDistanceMetres / resolved.sourceDistanceMetres;
            // Finite support cannot represent arbitrary SOFA delays. Reject
            // large shifts before periodic IFFT wrapping could hide them.
            for (const auto angle : { bracket.first, bracket.second })
            {
                const auto delay = templateEarDelay (ring.at (angle), settings) + nodeTiming (angle, *source, settings);
                const auto shift = geometrySharedCommonDelaySamples + (delay + centreDelay) * geometrySharedSampleRate;
                const auto sphereMargin = 2.0 * (settings.earSpacingCm * 0.005 + geometrySharedReferenceRadiusMetres)
                    * geometrySharedSampleRate / soundSpeed;
                if (! std::isfinite (shift) || shift - sphereMargin < leadingEdgeSamples
                    || shift + sphereMargin + source->irLength > geometrySharedFftSize - trailingEdgeSamples)
                {
                    result.measurements = {};
                    result.error = "Shared HRTF SOFA delay and geometry exceed the fixed causal FIR support.";
                    return result;
                }
            }
            const auto* first = cache.get (bracket.first);
            const auto* second = cache.get (bracket.second);
            if (first == nullptr || second == nullptr)
            {
                result.measurements = {}; result.error = cache.error; return result;
            }
            for (int bin = 0; bin <= geometrySharedFftSize / 2; ++bin)
            {
                const auto frequency = (double) bin * geometrySharedSampleRate / geometrySharedFftSize;
                const auto residual = (*first)[(size_t) bin] * (1.0 - bracket.fraction)
                    + (*second)[(size_t) bin] * bracket.fraction;
                const auto value = residual * physicalTarget (*source, settings, frequency,
                    resolved.sourceDistanceMetres, resolved.sourceEarCosine)
                    * std::polar (bandLimitGain (frequency),
                        -2.0 * pi * frequency * geometrySharedCommonDelaySamples / geometrySharedSampleRate);
                if (! finite (value))
                {
                    result.measurements = {}; result.error = "Shared HRTF generated a non-finite complex response."; return result;
                }
                spectrum[(size_t) bin] = { (float) value.real(),
                    bin == 0 || bin == geometrySharedFftSize / 2 ? 0.0f : (float) value.imag() };
                if (bin > 0 && bin < geometrySharedFftSize / 2)
                    spectrum[(size_t) (geometrySharedFftSize - bin)] = std::conj (spectrum[(size_t) bin]);
            }
            fft.perform (spectrum.data(), timeDomain.data(), true);
            auto totalEnergy = 0.0, edgeEnergy = 0.0;
            auto& channel = channels[(size_t) path];
            channel.resize ((size_t) geometrySharedFftSize);
            for (int sample = 0; sample < geometrySharedFftSize; ++sample)
            {
                const auto value = (double) timeDomain[(size_t) sample].real();
                if (! std::isfinite (value))
                {
                    result.measurements = {}; result.error = "Shared HRTF generated a non-finite FIR sample."; return result;
                }
                totalEnergy += value * value;
                if (sample < leadingEdgeSamples || sample >= geometrySharedFftSize - trailingEdgeSamples)
                    edgeEnergy += value * value;
                channel[(size_t) sample] = (float) value;
            }
            const auto edgeRatio = edgeEnergy / std::max (totalEnergy, 1.0e-30);
            worstEdge = std::max (worstEdge, edgeRatio);
            if (! std::isfinite (totalEnergy) || totalEnergy <= 0.0 || edgeRatio > maximumEdgeEnergyRatio)
            {
                result.measurements = {};
                result.error = "Shared HRTF FIR edge energy exceeds -60 dB of total energy ("
                    + juce::String (10.0 * std::log10 (std::max (edgeRatio, 1.0e-30)), 1)
                    + " dB). The finite causal window is insufficient for this configuration.";
                return result;
            }
        }
        result.measurements[cell] = BrirData::createFromChannels (
            "Geometry-linked 5128 synthetic cell " + juce::String (coordinates[cell], 1),
            geometrySharedSampleRate, std::move (channels));
        if (! result.measurements[cell])
        {
            result.measurements = {}; result.error = "Shared HRTF generated an invalid transfer-function bank."; return result;
        }
    }
    result.summary = describeSharedTrackingSettings (settings)
        + (source->qualitySummary.isNotEmpty() ? "\n" + source->qualitySummary : juce::String {})
        + "\nMeasured complex 5128 residual; nominal 90 mm reference sphere; one-ear azimuth mirroring."
        + "\nRelative centre propagation and inverse-distance gain use the SOFA metadata range ("
        + juce::String (source->measurementDistanceMetres, 3) + " m) and 343 m/s."
        + (settings.templateTiming == 1
            ? "\nModelled common template timing: nearest sphere-ear wavefront, not recovered measured absolute phase."
            : "\nStored template timing retained; source-dependent common peak alignment is not physically restored.")
        + "\nSelected elevation fixes the measured residual ring; sphere incidence follows the actual 3D source direction."
        + "\n4096-sample FIR; common 512-sample guard; 20-24 kHz cosine taper. Maximum edge energy: "
        + juce::String (10.0 * std::log10 (std::max (worstEdge, 1.0e-30)), 1) + " dB relative to total."
        + "\nNo independent gain normalisation or extra ITD. Personal anatomical and listening equivalence is unverified.";
    return result;
}
} // namespace xtc::shared_dummy_head
