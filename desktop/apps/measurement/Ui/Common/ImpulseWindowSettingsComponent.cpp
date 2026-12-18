#include "ImpulseWindowSettingsComponent.h"

#include "UiTheme.h"

#include <array>
#include <cmath>

namespace xtc::measurement_ui
{
namespace
{
double sampleToMilliseconds (int sample, double sampleRate) noexcept
{
    return sample >= 0 && std::isfinite (sampleRate) && sampleRate > 0.0
        ? (double) sample * 1000.0 / sampleRate : 0.0;
}
}

ImpulseWindowSettingsComponent::ImpulseWindowSettingsComponent (
    measurements::ImpulseWindowSettings settings,
    double sampleRateToUse,
    int sampleCountToUse,
    int irStartSampleToUse,
    int directPeakSampleToUse,
    ApplyCallback callback)
    : sampleRate (sampleRateToUse),
      sampleCount (sampleCountToUse),
      irStartSample (irStartSampleToUse),
      directPeakSample (directPeakSampleToUse),
      applyCallback (std::move (callback))
{
    const std::array<juce::Component*, 13> components {
        &explanation, &typeLabel, &referenceModeLabel, &referenceTimeLabel,
        &leftWidthLabel, &rightWidthLabel, &typeBox, &referenceModeBox,
        &referenceTimeSlider, &leftWidthSlider, &rightWidthSlider,
        &applyToAllToggle, &applyButton
    };
    for (auto* component : components)
        addAndMakeVisible (*component);

    explanation.setText (
        juce::String::fromUTF8("시간 창은 크기 분석에만 적용됩니다. 저장된 임펄스와 내보낸 WAV 샘플은 원본을 유지합니다."),
        juce::dontSendNotification);
    explanation.setJustificationType (juce::Justification::topLeft);
    typeLabel.setText (juce::String::fromUTF8("시간 창"), juce::dontSendNotification);
    referenceModeLabel.setText (juce::String::fromUTF8("기준"), juce::dontSendNotification);
    referenceTimeLabel.setText (juce::String::fromUTF8("기준 시간"), juce::dontSendNotification);
    leftWidthLabel.setText (juce::String::fromUTF8("왼쪽 폭"), juce::dontSendNotification);
    rightWidthLabel.setText (juce::String::fromUTF8("오른쪽 폭"), juce::dontSendNotification);

    typeBox.addItem (juce::String::fromUTF8("끔"), 1);
    typeBox.addItem ("Tukey 0.25", 2);
    typeBox.setSelectedId (settings.type == measurements::ImpulseWindowType::tukey025 ? 2 : 1);
    referenceModeBox.addItem (juce::String::fromUTF8("IR 시작 (직접음 최대값의 10%)"), 1);
    referenceModeBox.addItem (juce::String::fromUTF8("직접음 최대점"), 2);
    referenceModeBox.addItem (juce::String::fromUTF8("수동"), 3);
    referenceModeBox.setSelectedId (
        settings.referenceMode == measurements::ImpulseReferenceMode::irStart ? 1
        : settings.referenceMode == measurements::ImpulseReferenceMode::directPeak ? 2 : 3);

    const auto durationMs = sampleRate > 0.0
        ? (double) juce::jmax (1, sampleCount - 1) * 1000.0 / sampleRate : 5000.0;
    referenceTimeSlider.setRange (0.0, juce::jmax (1.0, durationMs), 0.01);
    referenceTimeSlider.setTextValueSuffix (" ms");
    referenceTimeSlider.setValue (
        sampleToMilliseconds (settings.referenceSample, sampleRate),
        juce::dontSendNotification);
    leftWidthSlider.setRange (0.0, 1000.0, 0.1);
    leftWidthSlider.setTextValueSuffix (" ms");
    leftWidthSlider.setValue (settings.leftMs, juce::dontSendNotification);
    rightWidthSlider.setRange (1.0, 5000.0, 0.1);
    rightWidthSlider.setTextValueSuffix (" ms");
    rightWidthSlider.setValue (settings.rightMs, juce::dontSendNotification);

    referenceModeBox.onChange = [this] { updateReferenceControl(); };
    applyButton.onClick = [this] { apply(); };
    ui::stylePrimaryButton (applyButton);
    ui::applyThemeRecursively (*this);
    updateReferenceControl();
    setSize (620, 330);
}

void ImpulseWindowSettingsComponent::updateReferenceControl()
{
    const auto manual = referenceModeBox.getSelectedId() == 3;
    referenceTimeSlider.setEnabled (manual);
    if (! manual)
    {
        const auto sample = referenceModeBox.getSelectedId() == 1
            ? irStartSample : directPeakSample;
        referenceTimeSlider.setValue (
            sampleToMilliseconds (sample, sampleRate), juce::dontSendNotification);
    }
}

void ImpulseWindowSettingsComponent::apply()
{
    measurements::ImpulseWindowSettings settings;
    settings.type = typeBox.getSelectedId() == 2
        ? measurements::ImpulseWindowType::tukey025
        : measurements::ImpulseWindowType::off;
    settings.referenceMode = referenceModeBox.getSelectedId() == 1
        ? measurements::ImpulseReferenceMode::irStart
        : referenceModeBox.getSelectedId() == 2
            ? measurements::ImpulseReferenceMode::directPeak
            : measurements::ImpulseReferenceMode::manual;
    settings.referenceSample = settings.referenceMode == measurements::ImpulseReferenceMode::manual
        ? (int) std::llround (referenceTimeSlider.getValue() * sampleRate / 1000.0)
        : -1;
    settings.leftMs = leftWidthSlider.getValue();
    settings.rightMs = rightWidthSlider.getValue();
    if (applyCallback != nullptr)
        applyCallback (settings, applyToAllToggle.getToggleState());
}

void ImpulseWindowSettingsComponent::resized()
{
    auto area = getLocalBounds().reduced (22);
    explanation.setBounds (area.removeFromTop (48));
    area.removeFromTop (10);
    const auto layoutRow = [&] (juce::Label& label, juce::Component& control)
    {
        auto row = area.removeFromTop (30);
        label.setBounds (row.removeFromLeft (130));
        control.setBounds (row);
        area.removeFromTop (10);
    };
    layoutRow (typeLabel, typeBox);
    layoutRow (referenceModeLabel, referenceModeBox);
    layoutRow (referenceTimeLabel, referenceTimeSlider);
    layoutRow (leftWidthLabel, leftWidthSlider);
    layoutRow (rightWidthLabel, rightWidthSlider);
    auto action = area.removeFromBottom (34);
    applyButton.setBounds (action.removeFromRight (110));
    action.removeFromRight (12);
    applyToAllToggle.setBounds (action);
}
} // namespace xtc::measurement_ui
