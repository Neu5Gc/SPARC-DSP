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
constexpr double speedOfSound = 343.0;
constexpr double sampleRate = 48000.0;
constexpr int fftOrder = 12;
constexpr int fftSize = 1 << fftOrder;
constexpr int leadingWindowLength = 64;
constexpr int trailingWindowLength = 512;
constexpr double maximumEdgeEnergyRatio = 1.0e-8;
constexpr double pi = juce::MathConstants<double>::pi;

Complex invalidResponse()
{
    const auto invalid = std::numeric_limits<double>::quiet_NaN();
    return { invalid, invalid };
}

bool finite (Complex value)
{
    return std::isfinite (value.real()) && std::isfinite (value.imag());
}

bool validSphereGeometry (const TrackingSettings& geometry)
{
    auto clean = geometry;
    clean.sanitise();
    return geometry.earSpacingCm == clean.earSpacingCm
        && geometry.speakerSpacingCm == clean.speakerSpacingCm
        && geometry.listeningDistanceCm == clean.listeningDistanceCm
        && geometry.speakerHeightCm == clean.speakerHeightCm
        && geometry.lateralRangeCm == clean.lateralRangeCm
        && geometry.yawRangeDegrees == clean.yawRangeDegrees
        && geometry.motionAxis == clean.motionAxis;
}

double bandLimitGain (double frequency)
{
    return frequency <= 20000.0 ? 1.0
        : 0.5 + 0.5 * std::cos (pi * (frequency - 20000.0) / 4000.0);
}

// The guard leaves the initial band-limited precursor below the tolerance.
// Windowing removes only already-checked very small wrap-around tails.
double edgeWindow (int sample)
{
    if (sample < leadingWindowLength)
        return 0.5 - 0.5 * std::cos (pi * (double) sample / leadingWindowLength);
    if (sample >= fftSize - trailingWindowLength)
        return 0.5 + 0.5 * std::cos (pi * (double) (sample - fftSize + trailingWindowLength)
                                                / (trailingWindowLength - 1));
    return 1.0;
}
} // namespace

Complex rigidSphereResponse (double frequencyHz, double radiusMetres,
                              double sourceDistanceMetres, double sourceEarCosine)
{
    if (! std::isfinite (frequencyHz) || frequencyHz < 0.0
        || ! std::isfinite (radiusMetres) || radiusMetres <= 0.0
        || ! std::isfinite (sourceDistanceMetres) || sourceDistanceMetres <= radiusMetres
        || ! std::isfinite (sourceEarCosine) || std::abs (sourceEarCosine) > 1.0 + 1.0e-12)
        return invalidResponse();

    const auto x = 2.0 * pi * frequencyHz * radiusMetres / speedOfSound;
    if (! std::isfinite (x) || x > 256.0)
        return invalidResponse();
    const auto distanceRatio = radiusMetres / sourceDistanceMetres;
    const auto mu = std::clamp (sourceEarCosine, -1.0, 1.0);
    const auto staticLimit = x < 1.0e-10;
    const auto y = staticLimit ? 0.0 : x / distanceRatio;
    if (! std::isfinite (y))
        return invalidResponse();

    // Duda & Martens, JASA 104, 3048-3058 (1998), DOI 10.1121/1.423886.
    // With outgoing h_n^(2), the surface Neumann solution, normalised to
    // exp(-ikr)/r at the centre, is
    // H = -r/(k a^2) exp(ikr) sum (2n+1) Pn(mu) h_n(kr)/h'_n(ka).
    // Evaluate scaled Hankel ratios q_n=h_n/h_(n-1), cancelling exp(-ikr)
    // and powers BEFORE summation. No upward recurrence of small j_n values,
    // factorials or individually huge low-frequency Hankel functions is used.
    auto qHead = staticLimit ? Complex {} : Complex (1.0 / x, 1.0);
    auto qSource = staticLimit ? Complex {} : Complex (1.0 / y, 1.0);
    auto modalRatio = Complex (1.0, 0.0);
    auto sum = staticLimit ? Complex (-1.0, 0.0) : 1.0 / Complex (-1.0, -x);
    auto previousLegendre = 1.0;
    auto legendre = mu;
    int quietModes = 0;
    const auto minimumModes = (int) std::ceil (x) + 16;
    for (int order = 1; order <= 4096; ++order)
    {
        if (order > 1)
        {
            const auto next = ((2.0 * order - 1.0) * mu * legendre
                               - (order - 1.0) * previousLegendre) / order;
            previousLegendre = legendre;
            legendre = next;
            if (! staticLimit)
            {
                qHead = (2.0 * order - 1.0) / x - 1.0 / qHead;
                qSource = (2.0 * order - 1.0) / y - 1.0 / qSource;
            }
        }
        modalRatio *= staticLimit ? Complex (distanceRatio, 0.0) : qSource / qHead;
        const auto denominator = staticLimit ? Complex (-(order + 1.0), 0.0)
                                             : x / qHead - (order + 1.0);
        const auto term = (2.0 * order + 1.0) * legendre * modalRatio / denominator;
        sum += term;
        if (! finite (sum))
            return invalidResponse();
        // Several consecutive small modes avoid premature termination at
        // Legendre zeros (e.g. every odd mode for a source at right angles).
        if (order >= minimumModes && std::abs (term) < 1.0e-13 * std::max (1.0, std::abs (sum)))
            ++quietModes;
        else
            quietModes = 0;
        if (quietModes >= 12)
            return -sum * (staticLimit ? Complex (1.0, 0.0) : std::polar (1.0, x));
    }
    return invalidResponse();
}

TrackingBankBuildResult buildRigidSphereTrackingBank (const TrackingSettings& geometry, const std::array<double,5>& coordinates)
{
    TrackingBankBuildResult result;
    if (std::any_of(coordinates.begin(), coordinates.end(), [](double v) { return !std::isfinite(v) || std::abs(v) > 2.0; }))
    { result.error = "Shared design coordinates must be finite and within the supported neighbourhood."; return result; }
    if (! validSphereGeometry (geometry))
    {
        result.error = "Analytic sphere geometry is invalid or outside the supported range.";
        return result;
    }
    const auto radius = geometry.earSpacingCm * 0.005;
    const auto halfSpacing = geometry.speakerSpacingCm * 0.005;
    const auto forwardDistance = geometry.listeningDistanceCm * 0.01;
    const auto height = geometry.speakerHeightCm * 0.01;
    const auto referenceDistance = std::sqrt (halfSpacing * halfSpacing
                                           + forwardDistance * forwardDistance + height * height);
    const auto maximumDisplacement = geometry.motionAxis == 0 ? geometry.lateralRangeCm * 0.01 : 0.0;
    const auto maxCoordinate = std::max(1.0, std::max(std::abs(*std::min_element(coordinates.begin(),coordinates.end())),std::abs(*std::max_element(coordinates.begin(),coordinates.end()))));
    result.commonDelaySamples = 256.0 + std::ceil ((radius + maximumDisplacement * maxCoordinate) * sampleRate / speedOfSound);

    const auto& fft = xtc::spatial::FftPlanCache::get (fftOrder);
    std::vector<std::complex<float>> spectrum ((size_t) fftSize);
    std::vector<std::complex<float>> timeDomain ((size_t) fftSize);
    auto worstEdgeEnergyRatio = 0.0;
    for (size_t cell = 0; cell < result.measurements.size(); ++cell)
    {
        std::array<std::vector<float>, 4> channels;
        const auto coordinate = coordinates[cell];
        const auto headX = geometry.motionAxis == 0 ? coordinate * maximumDisplacement : 0.0;
        const auto yaw = geometry.motionAxis == 1 ? coordinate * geometry.yawRangeDegrees * pi / 180.0 : 0.0;
        for (size_t speaker = 0; speaker < 2; ++speaker)
        {
            const auto dx = (speaker == 0 ? -halfSpacing : halfSpacing) - headX;
            const auto distance = std::sqrt (dx * dx + forwardDistance * forwardDistance + height * height);
            const auto centreDelaySeconds = (distance - referenceDistance) / speedOfSound;
            const auto gain = referenceDistance / distance;
            for (size_t ear = 0; ear < 2; ++ear)
            {
                const auto path = speaker * 2 + ear; // FLL, FLR, FRL, FRR
                const auto earSign = ear == 0 ? -1.0 : 1.0;
                const auto cosine = earSign * (dx * std::cos (yaw) - forwardDistance * std::sin (yaw)) / distance;
                result.pathDelaySamples[cell][path] = centreDelaySeconds * sampleRate;
                result.pathGains[cell][path] = gain;
                for (int bin = 0; bin <= fftSize / 2; ++bin)
                {
                    const auto frequency = (double) bin * sampleRate / fftSize;
                    const auto sphere = rigidSphereResponse (frequency, radius, distance, cosine);
                    const auto phase = -2.0 * pi * frequency
                        * (centreDelaySeconds + result.commonDelaySamples / sampleRate);
                    const auto value = sphere * std::polar (gain * bandLimitGain (frequency), phase);
                    if (! finite (value))
                    {
                        result.measurements = {};
                        result.error = "Analytic sphere response failed to converge to a finite value.";
                        return result;
                    }
                    // DC and Nyquist must be real for a real time-domain FIR.
                    spectrum[(size_t) bin] = { (float) value.real(),
                        bin == 0 || bin == fftSize / 2 ? 0.0f : (float) value.imag() };
                    if (bin > 0 && bin < fftSize / 2)
                        spectrum[(size_t) (fftSize - bin)] = std::conj (spectrum[(size_t) bin]);
                }
                fft.perform (spectrum.data(), timeDomain.data(), true);
                auto totalEnergy = 0.0;
                auto edgeEnergy = 0.0;
                auto& channel = channels[path];
                channel.resize ((size_t) fftSize);
                for (int sample = 0; sample < fftSize; ++sample)
                {
                    const auto value = (double) timeDomain[(size_t) sample].real();
                    if (! std::isfinite (value))
                    {
                        result.measurements = {};
                        result.error = "Analytic sphere produced a non-finite time-domain response.";
                        return result;
                    }
                    totalEnergy += value * value;
                    if (sample < leadingWindowLength || sample >= fftSize - trailingWindowLength)
                        edgeEnergy += value * value;
                    channel[(size_t) sample] = (float) (value * edgeWindow (sample));
                }
                const auto edgeRatio = edgeEnergy / std::max (totalEnergy, 1.0e-30);
                worstEdgeEnergyRatio = std::max (worstEdgeEnergyRatio, edgeRatio);
                if (totalEnergy <= 0.0 || edgeRatio > maximumEdgeEnergyRatio)
                {
                    result.measurements = {};
                    result.error = "Analytic sphere FIR tails exceed the supported causal-window tolerance.";
                    return result;
                }
            }
        }
        result.measurements[cell] = BrirData::createFromChannels (
            "Analytic rigid-sphere synthetic cell " + juce::String (coordinates[cell], 1),
            sampleRate, std::move (channels));
        if (result.measurements[cell] == nullptr)
        {
            result.measurements = {};
            result.error = "Analytic sphere produced an invalid transfer-function bank.";
            return result;
        }
    }
    result.summary = describeSharedTrackingSettings (geometry)
        + "\nFinite-distance rigid sphere; full diffraction and phase recomputed at each of five poses."
        + "\nSynthetic surface ears; no pinna, torso, ear canal or room reflections."
        + "\nReference head-centre propagation removed; relative propagation and 1/r gain retained at 343 m/s."
        + "\nShared computational delay: " + juce::String (result.commonDelaySamples, 0)
        + " samples (" + juce::String (result.commonDelaySamples * 1000.0 / sampleRate, 3) + " ms at 48 kHz)."
        + "\n4096-sample FIR; 20-24 kHz cosine transition. Maximum edge energy: "
        + juce::String (10.0 * std::log10 (std::max (worstEdgeEnergyRatio, 1.0e-30)), 1) + " dB relative to total energy."
        + "\nExperimental model: anatomical and perceptual equivalence to measured HRTFs is not established.";
    return result;
}
} // namespace xtc::shared_dummy_head
