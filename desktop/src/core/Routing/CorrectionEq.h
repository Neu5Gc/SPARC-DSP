#pragma once
#include "Routing/RoutingModel.h"
#include <complex>
namespace xtc {
// Shared with MonoDspChain so design and playback use identical biquads.
juce::dsp::IIR::Coefficients<float>::Ptr correctionEqCoefficients(double sampleRate, const PeqBandConfig&);
juce::String roomCorrectionPlantSignature(const RoutingState&);
std::complex<double> correctionEqResponse(const ChannelDspConfig&, double frequencyHz, double sampleRate);
std::vector<float> applyCorrectionEq(const std::vector<float>&, const ChannelDspConfig&, double sampleRate);
}
