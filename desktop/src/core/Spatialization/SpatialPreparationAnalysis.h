#pragma once
#include "SpatialConfiguration.h"
#include <memory>
#include <functional>
namespace xtc::spatial
{
// ETC and EDC use relative dB. Magnitude uses a unit impulse as 0 dB.
// Delay and arrival are in ms, extrapolated decay times in seconds.
struct ImpulseMetrics
{
    static constexpr double guideMs=20, guideDb=-30;
    std::array<std::vector<float>,5> magnitude;
    std::vector<float> hz,delay,etc,edc;
    double edt=0,t20=0,t30=0,arrivalMs=0,strongestMs=0,strongestDb=-160,windowMs=0;
    int reflections=0;
    size_t stride=1;
};
// Sample rate is fixed at the renderer's 48 kHz. Optional second channel
// combines analytic powers, never pressure or phase.
ImpulseMetrics analyseImpulse(const std::vector<float>&,const std::vector<float>* second=nullptr,
                               const std::function<bool()>& cancelled={});
// Raw peak levels retain one common absolute reference for both ears.
struct SpatialImpulsePreview
{
    std::array<std::vector<std::vector<float>>,2> peakDb;
    std::array<ImpulseMetrics,2> earMetrics;
    ImpulseMetrics binaural,orir,model;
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
