#pragma once

#include "SharedTrackingModel.h"

#include <complex>

namespace xtc::shared_dummy_head
{
/** Offline finite-distance Neumann rigid-sphere pressure at a surface ear,
    divided by free-field pressure at the head centre. sourceEarCosine is the
    dot product of unit centre-to-source and centre-to-ear vectors. Positive
    frequencies use the DSP convention: a delay has exp(-i omega delay).

    The response includes diffraction and its frequency-dependent ITD. It has
    no pinna, torso, ear-canal or room model. The zero-frequency limit depends
    on source distance; it is not forced to unity. The removed common physical
    propagation must not be mistaken for zero end-to-end latency.

    Returns a non-finite value for invalid input, ka > 256 or failure to converge
    within 4096 modes. Supported application geometry is well inside these
    numerical limits. This function allocates no storage but is an OFFLINE DSP
    function, not an audio-callback operation.
*/
std::complex<double> rigidSphereResponse (double frequencyHz,
                                          double radiusMetres,
                                          double sourceDistanceMetres,
                                          double sourceEarCosine);

/** Builds five complete four-path synthetic responses at 48 kHz, in the
    existing FLL, FLR, FRL, FRR order. Ears are antipodal on a sphere whose
    diameter is earSpacingCm. Yaw is positive towards the listener's right.

    Each bank removes the reference speaker-to-head-centre propagation,
    retains changes to that propagation and its inverse-distance gain, and
    adds ONE bank-wide computational delay. pathDelaySamples reports only
    the centre-propagation change, not the dispersive sphere ear delay.

    A 4096-point Hermitian IFFT uses a cosine anti-alias transition from 20 to
    24 kHz. Small first/last tails are windowed; a bank exceeding the explicit
    edge-energy tolerance fails instead of silently truncating substantial
    energy. No per-path normalisation or inverse-filter regularisation occurs.
*/
TrackingBankBuildResult buildRigidSphereTrackingBank (const TrackingSettings& geometry,
    const std::array<double,5>& coordinates = sharedTrackingCellCoordinates);
} // namespace xtc::shared_dummy_head
