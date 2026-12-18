#pragma once
#include "SpatialConfiguration.h"
#include <memory>
#include <functional>
namespace xtc::spatial
{
// Display-only absolute peak pyramid of an actual prepared FL -> ear impulse.
// Level0 retains at most 16384 peak bins; later levels take pairwise maxima.
// Both ears retain one unit-amplitude dB reference; no peak/energy matching.
struct SpatialImpulsePreview
{
    std::array<std::vector<std::vector<float>>,2> peakDb;
    size_t samples=0;
    size_t samplesPerBin=1;
    double sampleRate=48000,maximumDb=-160;
    juce::String scope,error;
    explicit operator bool()const noexcept{return error.isEmpty()&&samples>0&&!peakDb[0].empty()&&!peakDb[1].empty();}
};
// Worker-only; bounded to the installed export's supported ten-second tail.
SpatialImpulsePreview makeSpatialImpulsePreview(const std::array<std::vector<float>,2>&,
    const juce::String& scope,const std::function<bool()>& cancelled={});
// Offline display-only immutable snapshot. Shared physical scale, 48 kHz.
// Curves are full-support FFT magnitudes; no independent normalization/FDW.
struct PreparationChannelPlot
{
    juce::String id;
    std::vector<double> frequencyHz;
    std::vector<float> originalOmniDb, effectiveOmniDb, correctedOmniDb;
    // bassBrirDb is the effective original after preparation, before optional MIMO.
    // correctedBrirDb is the final processed source used by every downstream stage.
    std::array<std::vector<float>,2> originalBrirDb, correctedBrirDb, bassBrirDb, fieldBrirDb;
};
struct LatencyComparisonPath
{
    juce::String speakerId; // FL or FR output of the generated XTC filter.
    int inputEar=0;
    std::vector<double> frequencyHz;
    std::vector<float> recommendedMagnitudeDb, selectedMagnitudeDb, differenceDb;
};
struct SpatialPreparationAnalysis
{
    std::vector<PreparationChannelPlot> channels;
    std::vector<LatencyComparisonPath> latencyPaths;
    double recommendedModellingMs=0,selectedModellingMs=0;
    double recommendedTotalReferenceMs=0,selectedTotalReferenceMs=0;
    double sourcePreparationDelayMs=0;
    int suggestedBrirTrimSamples=0,suggestedTargetTrimSamples=0;
    juce::String report,error;
    juce::String decoderReferenceFingerprint;
    bool hasLatencyComparison=false, hasField=false;
    explicit operator bool() const noexcept {return error.isEmpty()&&!channels.empty();}
};
// Control/worker only; never modifies config, files or installed playback.
SpatialPreparationAnalysis analyseSpatialPreparation(const SpatialConfiguration&,
    const std::function<bool()>& cancelled={});
}
