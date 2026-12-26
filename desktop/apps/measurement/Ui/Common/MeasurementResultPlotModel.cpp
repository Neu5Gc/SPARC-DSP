#include "MeasurementResultPlotModel.h"

namespace xtc::measurement_ui
{
MeasurementPathPlotBuildResult buildMeasurementPathPlotSeries (
    const measurements::MeasurementPath& path,
    MeasurementPathPlotOptions options)
{
    MeasurementPathPlotBuildResult result;
    result.series.name = options.displayName.isNotEmpty()
        ? std::move (options.displayName) : path.stableLabel;
    result.series.stableId = measurements::measurementPathStableId (path.key);
    result.series.colour = options.colour;
    result.series.impulse = path.impulseSamples;
    result.series.visible = path.visible;
    result.series.selected = options.selected;
    result.series.highlighted = options.highlighted;
    if (path.validatedDirectPeakSample >= 0)
        result.series.directPeakSample = path.validatedDirectPeakSample;
    result.series.acousticTiming = path.acousticTiming;
    result.series.hardwareOutput = path.key.target.domain == measurements::MeasurementTargetDomain::hardwareOutput;
    if (result.series.hardwareOutput)
        result.series.hardwareOutputIndex = path.routingOutputIndex;
    result.series.analysisRevision = path.analysisRevision;
    if (path.validatedDirectPeakSample >= 0
        && path.validatedDirectPeakSample < (int) path.impulseSamples.size())
    {
        const auto start = measurements::findRewStyleIrStart (path.impulseSamples, path.validatedDirectPeakSample, path.sampleRate);
        if (start.reliable)
            result.series.rewStyleIrStartSample = start.sample;
    }

    if (path.impulseWindow.type == measurements::ImpulseWindowType::off)
        return result;

    const auto rejectWindow = [&result] (const juce::String& reason)
    {
        result.windowWarning = juce::String::fromUTF8 ("시간 창을 적용하지 못했습니다: ") + result.series.name + ". " + reason;
        result.series.windowWarning = reason;
        return result;
    };
    const auto directPeak = path.validatedDirectPeakSample;
    auto irStart = measurements::ImpulseIrStartEstimate {};
    if (path.impulseWindow.referenceMode == measurements::ImpulseReferenceMode::irStart)
    {
        irStart = measurements::findRewStyleIrStart (path.impulseSamples, directPeak, path.sampleRate);
        if (! irStart.reliable)
            return rejectWindow (irStart.warning);
    }

    auto settings = path.impulseWindow;
    settings.referenceSample = measurements::resolveImpulseWindowReference (
        settings, irStart.sample, directPeak);
    auto window = measurements::buildImpulseWindow (
        (int) path.impulseSamples.size(), path.sampleRate, settings);
    if (! window.isEnabled())
        return rejectWindow (juce::String::fromUTF8 ("기준 시간이 저장된 응답을 벗어났습니다. 다른 기준을 선택하세요."));

    result.series.window = std::move (window);
    return result;
}
} // namespace xtc::measurement_ui
