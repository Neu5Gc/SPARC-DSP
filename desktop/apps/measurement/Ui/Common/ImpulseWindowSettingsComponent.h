#pragma once

#include "JuceIncludes.h"
#include "Measurements/ImpulseWindow.h"

#include <functional>

namespace xtc::measurement_ui
{
class ImpulseWindowSettingsComponent final : public juce::Component
{
public:
    using ApplyCallback = std::function<void (measurements::ImpulseWindowSettings, bool applyToAll)>;

    ImpulseWindowSettingsComponent (measurements::ImpulseWindowSettings,
                                    double sampleRate,
                                    int sampleCount,
                                    int irStartSample,
                                    int directPeakSample,
                                    ApplyCallback);

    void resized() override;

private:
    void updateReferenceControl();
    void apply();

    double sampleRate = 0.0;
    int sampleCount = 0;
    int irStartSample = -1;
    int directPeakSample = -1;
    ApplyCallback applyCallback;

    juce::Label explanation;
    juce::Label referenceNotice;
    juce::Label typeLabel;
    juce::Label referenceModeLabel;
    juce::Label referenceTimeLabel;
    juce::Label leftWidthLabel;
    juce::Label rightWidthLabel;
    juce::ComboBox typeBox;
    juce::ComboBox referenceModeBox;
    juce::Slider referenceTimeSlider { juce::Slider::LinearHorizontal, juce::Slider::TextBoxRight };
    juce::Slider leftWidthSlider { juce::Slider::LinearHorizontal, juce::Slider::TextBoxRight };
    juce::Slider rightWidthSlider { juce::Slider::LinearHorizontal, juce::Slider::TextBoxRight };
    juce::ToggleButton applyToAllToggle { juce::String::fromUTF8("모든 측정 경로에 시간 창 설정 적용") };
    juce::TextButton applyButton { juce::String::fromUTF8("적용") };
};
} // namespace xtc::measurement_ui
