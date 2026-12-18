#pragma once
#include "SpatialBrir.h"

namespace xtc::spatial
{
struct DirectDecoderReference
{
    std::array<std::vector<float>,2> ears;
    int commonCropSamples=0,windowEndSample=0,sourceSamples=0;
    std::array<int,2> peakSamples{}; // In the returned common-crop coordinates.
    double anchorSamples=0,removedPrefixEnergy=0;
    bool cancelled=false;
    juce::String error;
    explicit operator bool()const noexcept
    {return !cancelled&&error.isEmpty()&&!ears[0].empty()&&!ears[1].empty();}
};

// Worker/control only. Build an explicit short measured decoder reference;
// this is not an anechoic HRIR estimate or a playback Direct-base operation.
// The caller supplies trusted detector results for this exact immutable source;
// index validation does not independently establish their acoustic provenance.
// 48kHz, equal finite64..262144-sample ears, window0.5..10ms. One linked end
// (later peak + window), existing48sample cosine taper, common onset-minus32
// crop and16sample prefix ramp. The ramp must end before BOTH trusted onsets;
// shorter prefixes are rejected without moving the response or shortening it.
// No ear gain/normalization/reanchoring. All remaining gated support is kept.
// Any invalid/cancelled operation returns empty ears and default diagnostics.
DirectDecoderReference prepareDirectDecoderReference(const StereoBrir& conditionedSource,
    const std::array<BrirDirectArrival,2>& trustedArrivals,double windowMs,
    const std::function<bool()>& cancelled={});
}
