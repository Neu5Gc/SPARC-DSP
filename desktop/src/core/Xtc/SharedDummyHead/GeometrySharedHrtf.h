#pragma once

#include "SharedTrackingModel.h"

#include <complex>

namespace xtc::shared_dummy_head
{
inline constexpr double geometrySharedReferenceRadiusMetres = 0.09;
inline constexpr double geometrySharedSampleRate = 48000.0;
inline constexpr int geometrySharedFftSize = 4096;
inline constexpr double geometrySharedCommonDelaySamples = 512.0;

struct GeometrySharedLayout
{
    double halfSpeakerSpacingMetres = 0.0;
    double forwardDistanceMetres = 0.0;
    double speakerHeightMetres = 0.0;
    double speakerDistanceMetres = 0.0;
    juce::String error;
    explicit operator bool() const noexcept { return error.isEmpty(); }
};

struct GeometrySharedPath
{
    double azimuthDegrees = 0.0; // SOFA convention: positive to the listener's left.
    double sourceDistanceMetres = 0.0;
    double sourceEarCosine = 0.0;
    juce::String error;
    explicit operator bool() const noexcept { return error.isEmpty(); }
};

struct GeometrySharedSpectrumResult
{
    std::complex<double> response {};
    juce::String error;
    explicit operator bool() const noexcept { return error.isEmpty(); }
};

/** Resolves a symmetric pair from actual acoustic-centre to head-centre range,
    speaker separation and selected elevation. Impossible triangles fail; no
    distance, elevation or ear width is silently changed to make them fit. */
GeometrySharedLayout resolveGeometrySharedLayout (const TrackingSettings&);

/** One of FLL, FLR, FRL, FRR at a coordinate in [-2,2] (tracking anchors remain [-1,1];
    local design neighborhoods may extend beyond them). Positive lateral/yaw
    is listener right. Only the chosen lateral OR yaw motion axis is modelled. */
GeometrySharedPath geometrySharedPathAt (const TrackingSettings&, double coordinate, int path);

/** Explicit modelling assumption for the peak-aligned 5128 template: nearest
    sphere-ear wavefront time relative to head-centre arrival, added equally to
    both measured ears BEFORE sphere normalisation. This does not recover an
    unknown measured absolute time reference and never changes the stored ITD.
    Returns NaN for invalid geometry. */
double geometrySharedTemplateTimingSeconds (double azimuthDegrees, double elevationDegrees,
                                           double sourceDistanceMetres);

/** Offline arbitrary-frequency evaluator for diagnostics/heldout validation.
    The measured template ring stays at settings.hrtfElevationDegrees; the
    sphere receives actual sourceEarCosine (so lateral motion can change its
    3D elevation). ear is 0=left,1=right; azimuth uses SOFA positive-left.
    Output includes SOFA ear delay, optional modelled template timing and ONE
    relative centre propagation/gain. It excludes the computational guard and
    20-24 kHz output taper. Invalid/missing data or a near-zero reference sphere
    fails, rather than flooring or regularising the measured spectrum. */
GeometrySharedSpectrumResult evaluateGeometrySharedDirectionSpectrum (
    const SofaSource&, const TrackingSettings&, double frequencyHz,
    double azimuthDegrees, double sourceDistanceMetres, double sourceEarCosine, int ear);
GeometrySharedSpectrumResult evaluateGeometrySharedPathSpectrum (
    const SofaSource&, const TrackingSettings&, double coordinate, int path, double frequencyHz);

/** Builds the same five four-path fields used by static (centre index 2) and
    tracking. Each ear choice mirrors that ONE measured ear across azimuth.
    Complex residual interpolation keeps measured excess phase and introduces
    no separate ITD, independent path normalisation or inverse-filter policy.
    A 4096-point IFFT adds one common 512-sample causal guard and a 20-24 kHz
    cosine taper. Measured samples are never cropped before transformation.
    Edge-energy > -60 dB fails explicitly; accepted FIRs are not edge-windowed.
    Reference radius 90 mm and optional template timing are model assumptions,
    not measured listener anatomy/absolute propagation. All work is offline. */
TrackingBankBuildResult buildGeometrySharedTrackingBank (
    std::shared_ptr<const SofaSource>, const TrackingSettings&,
    const std::array<double,5>& coordinates = sharedTrackingCellCoordinates);
} // namespace xtc::shared_dummy_head
