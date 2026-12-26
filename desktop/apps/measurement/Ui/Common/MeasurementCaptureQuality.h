#pragma once
#include "../../Audio/MeasurementAudioEngine.h"
#include "Measurements/AcousticTimingAnalysis.h"
#include <cmath>

namespace xtc::measurement_ui
{
inline void addClockRecoveryDiagnostics (BrirMeasurementProcessor::MeasurementPassResult& pass,
                                         const measurements::AcousticTimingResult& timing)
{
    // Recovery always appends an informational summary to timing.warning.
    if (timing.warning.isNotEmpty())
        pass.notes.add (timing.warning);
    if (std::abs (timing.clockDriftPpm) > measurements::AcousticTimingSettings {}.driftWarningPpm)
        pass.warnings.add (juce::String::fromUTF8 ("마이크와 출력의 시간 차이가 큽니다. 장치를 확인하고 다시 측정하세요."));
    if (timing.target.ambiguousPeak)
        pass.warnings.add (juce::String::fromUTF8 ("비슷한 크기의 신호가 여러 개입니다. 반사음과 직접음을 확인하세요."));
}

// Keep capture diagnostics at the acceptance boundary: non-finite input may
// already have been replaced by zero in the recorded buffers for callback safety.
inline juce::String captureQualityProblem (const MeasurementCaptureResult& result)
{
    if (result.outputProtectionTriggered)
        return "Output protection changed the measurement signal. Reduce the sweep level and measure again.";
    for (int input = 0; input < juce::jlimit (0, 2, result.inputChannelCount); ++input)
    {
        if (result.nonFiniteInputSamples[(size_t) input] > 0
            || result.armedNonFiniteInputSamples[(size_t) input] > 0)
            return "Microphone " + juce::String (input + 1)
                + " contained invalid samples. Check the input connection and measure again.";
        if (result.clipLatched[(size_t) input])
            return "Microphone " + juce::String (input + 1)
                + " reached the input limit. Reduce microphone gain or sweep level and measure again.";
    }
    return {};
}
// Translate known capture-quality recovery on the visible surface only.
// Raw result.error and diagnostic/export data retain their original text.
inline juce::String captureQualityPresentation (const MeasurementCaptureResult& result,
                                               const juce::String& rawProblem)
{
    if (rawProblem.isEmpty() || rawProblem != captureQualityProblem (result))
        return rawProblem;
    if (result.outputProtectionTriggered)
        return juce::String::fromUTF8 ("출력 보호가 측정 신호를 바꿨습니다. 스윕 레벨을 낮추고 다시 측정하세요.");
    for (int input = 0; input < juce::jlimit (0, 2, result.inputChannelCount); ++input)
    {
        if (result.nonFiniteInputSamples[(size_t) input] > 0
            || result.armedNonFiniteInputSamples[(size_t) input] > 0)
            return juce::String::fromUTF8 ("마이크 ") + juce::String (input + 1)
                + juce::String::fromUTF8 ("에 유효하지 않은 샘플이 있습니다. 입력 연결을 확인하고 다시 측정하세요.");
        if (result.clipLatched[(size_t) input])
            return juce::String::fromUTF8 ("마이크 ") + juce::String (input + 1)
                + juce::String::fromUTF8 (" 입력이 한계에 도달했습니다. 마이크 게인이나 스윕 레벨을 낮추고 다시 측정하세요.");
    }
    return rawProblem;
}

}
