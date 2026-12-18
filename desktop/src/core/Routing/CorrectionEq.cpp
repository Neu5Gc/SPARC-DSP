#include "CorrectionEq.h"
#include "Persistence/RoutingStateSerializer.h"
#include <cmath>
#include <juce_cryptography/juce_cryptography.h>
namespace xtc {
namespace {
constexpr double fallbackRoutingSampleRate = 48000.0;
bool isFiniteAndPositive(double v) { return std::isfinite(v) && v > 0.0; }
double finiteClamped(double v,double lo,double hi,double fallback) { return juce::jlimit(lo,hi,std::isfinite(v)?v:fallback); }
}
juce::dsp::IIR::Coefficients<float>::Ptr correctionEqCoefficients (double sampleRateToUse, const PeqBandConfig& band)
{
    using Coefficients = juce::dsp::IIR::Coefficients<float>;
    const auto effectiveSampleRate = isFiniteAndPositive (sampleRateToUse) ? sampleRateToUse : fallbackRoutingSampleRate;
    const auto frequencyHz = (float) finiteClamped (band.frequencyHz, 10.0, effectiveSampleRate * 0.45, 1000.0);
    const auto q = (float) finiteClamped (band.q, 0.1, 100.0, 1.0);
    const auto gainDb = finiteClamped (band.gainDb, -120.0, 24.0, 0.0);
    const auto gainLinear = juce::Decibels::decibelsToGain ((float) gainDb);

    switch (band.type)
    {
        case PeqBandType::bell:
            return Coefficients::makePeakFilter (effectiveSampleRate, frequencyHz, q, gainLinear);
        case PeqBandType::lowShelf:
            return Coefficients::makeLowShelf (effectiveSampleRate, frequencyHz, q, gainLinear);
        case PeqBandType::highShelf:
            return Coefficients::makeHighShelf (effectiveSampleRate, frequencyHz, q, gainLinear);
        case PeqBandType::notch:
            return Coefficients::makeNotch (effectiveSampleRate, frequencyHz, q);
        case PeqBandType::highPass:
            return Coefficients::makeHighPass (effectiveSampleRate, frequencyHz, q);
        case PeqBandType::lowPass:
            return Coefficients::makeLowPass (effectiveSampleRate, frequencyHz, q);
    }

    return Coefficients::makePeakFilter (effectiveSampleRate, frequencyHz, q, 1.0f);
}

juce::String roomCorrectionPlantSignature(const RoutingState& routing) {
    RoutingState physical; physical.outputChannels=routing.outputChannels;
    const auto text=persistence::serialiseRoutingState(physical);
    return juce::SHA256(text.toRawUTF8(), (size_t)text.getNumBytesAsUTF8()).toHexString();
}
std::complex<double> correctionEqResponse(const ChannelDspConfig& config,double f,double fs) {
    std::complex<double> result(1.0,0.0);
    if (!std::isfinite(f) || !isFiniteAndPositive(fs)) return {};
    const auto z = std::polar(1.0, -juce::MathConstants<double>::twoPi*f/fs);
    for(const auto& band:config.peqBands) if(band.enabled) {
        auto c=correctionEqCoefficients(fs,band); const auto* k=c->getRawCoefficients();
        result *= (double(k[0])+double(k[1])*z+double(k[2])*z*z)/(1.0+double(k[3])*z+double(k[4])*z*z);
    }
    return result;
}
std::vector<float> applyCorrectionEq(const std::vector<float>& input,const ChannelDspConfig& config,double fs) {
    auto result=input;
    for(const auto& band:config.peqBands) if(band.enabled) {
        juce::dsp::IIR::Filter<float> filter; filter.coefficients=correctionEqCoefficients(fs,band); filter.reset();
        for(auto& v:result) v=filter.processSample(v);
    }
    return result;
}
}
