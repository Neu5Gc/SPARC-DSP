#pragma once
#include "JuceIncludes.h"
#include "UiTheme.h"
#include "Xtc/SharedDummyHead/GeometrySharedHrtf.h"
#include <functional>

namespace xtc
{
// Small atomic editor; no model FFT, file access or tracker state on this UI path.
class HeadModelItdSettingsComponent final : public juce::Component
{
public:
    HeadModelItdSettingsComponent (shared_dummy_head::TrackingSettings settings,
                                   std::function<void(shared_dummy_head::TrackingSettings)> callback)
        : original (std::move (settings)), onApply (std::move (callback))
    {
        auto slider = [this] (juce::Slider& control, double low, double high, double value)
        {
            addAndMakeVisible (control);
            control.setSliderStyle (juce::Slider::LinearHorizontal);
            control.setTextBoxStyle (juce::Slider::TextBoxRight, false, 85, 26);
            control.setRange (low, high, 0.1);
            control.setTextValueSuffix (" cm");
            control.setValue (value, juce::dontSendNotification);
            control.setScrollWheelEnabled (false);
            ui::styleSliderTextBox (control);
        };
        slider (width, 10.0, 25.0, original.earSpacingCm);
        slider (spacing, 20.0, 500.0, original.speakerSpacingCm);
        slider (distance, 40.0, 700.0, original.speakerDistanceCm);
        for (auto* label : { &description, &widthLabel, &spacingLabel, &distanceLabel, &elevationLabel, &earLabel, &status })
        {
            addAndMakeVisible (*label);
            label->setColour (juce::Label::textColourId, ui::textColour());
            label->setFont(juce::FontOptions(16.f));label->setMinimumHorizontalScale(1.f);
        }
        description.setText (juce::String::fromUTF8("Geometry + 5128은 스피커마다 직접음의 ITD를 예측합니다. 두 스피커에서 머리까지의 실제 거리가 같고 정면을 향한 상태의 치수를 입력하세요. 기본값은 예시이며 개인 실측값이 아닙니다. 원본 BRIR은 유지하고 설계용 복사본만 보정합니다."), juce::dontSendNotification);
        description.setJustificationType(juce::Justification::topLeft);
        status.setJustificationType(juce::Justification::topLeft);
        addAndMakeVisible (elevation);
        elevation.addItem (juce::String::fromUTF8("-30 deg (아래)"), 1); elevation.addItem (juce::String::fromUTF8("0 deg (귀 높이)"), 2); elevation.addItem (juce::String::fromUTF8("+30 deg (위)"), 3);
        elevation.setSelectedId (original.hrtfElevationDegrees == -30 ? 1 : original.hrtfElevationDegrees == 30 ? 3 : 2, juce::dontSendNotification);
        addAndMakeVisible (ear);
        ear.addItem (juce::String::fromUTF8("왼쪽 귀 응답"), 1); ear.addItem (juce::String::fromUTF8("오른쪽 귀 응답"), 2);
        ear.setSelectedId (original.hrtfEarReference, juce::dontSendNotification);
        ui::styleComboBox (elevation);
        ui::styleComboBox (ear);
        apply.setComponentID("headModelItd.apply");
        addAndMakeVisible (apply);
        ui::stylePrimaryButton (apply);
        apply.onClick = [this]
        {
            auto next = original;
            next.earSpacingCm = width.getValue();
            next.speakerSpacingCm = spacing.getValue();
            next.speakerDistanceCm = distance.getValue();
            next.hrtfElevationDegrees = elevation.getSelectedId() == 1 ? -30 : elevation.getSelectedId() == 3 ? 30 : 0;
            next.hrtfEarReference = ear.getSelectedId();
            auto model = next;
            model.acousticModel = 2;
            const auto layout = shared_dummy_head::resolveGeometrySharedLayout (model);
            if (! layout) { status.setText (juce::String::fromUTF8("머리 모델을 준비할 수 없습니다. 스피커 간격과 거리를 확인하세요."), juce::dontSendNotification); status.setTooltip(layout.error); return; }
            status.setTooltip({});
            original = next;
            if (onApply) onApply (next);
            status.setText (juce::String::fromUTF8("모델 설정을 반영했습니다. ITD 보정이 켜져 있으면 설계용 BRIR을 다시 준비합니다. 이 치수는 공통 HRTF 설정과 공유합니다."), juce::dontSendNotification);
        };
        setSize (620, 500);
    }
    void paint (juce::Graphics& g) override { g.fillAll (ui::bodyColour()); }
    void resized() override
    {
        auto area = getLocalBounds().reduced (16);
        description.setBounds (area.removeFromTop (ui::calculateEditorHeight(description.getText(),area.getWidth(),description.getFont(),76,12,300))); area.removeFromTop (8);
        auto row = [&area] (juce::Label& label, juce::Component& control)
        { auto r = area.removeFromTop (34); label.setBounds (r.removeFromLeft (225)); control.setBounds (r); area.removeFromTop (5); };
        row (widthLabel, width); row (spacingLabel, spacing); row (distanceLabel, distance);
        row (elevationLabel, elevation); row (earLabel, ear);
        apply.setBounds (area.removeFromTop (32)); area.removeFromTop (6);
        status.setBounds (area);
    }
private:
    shared_dummy_head::TrackingSettings original;
    std::function<void(shared_dummy_head::TrackingSettings)> onApply;
    juce::Label description, status;
    juce::Label widthLabel { {}, juce::String::fromUTF8("양 귀 간격 / 머리 지름") }, spacingLabel { {}, juce::String::fromUTF8("스피커 중심 간격") },
        distanceLabel { {}, juce::String::fromUTF8("스피커에서 머리 중심까지") }, elevationLabel { {}, juce::String::fromUTF8("스피커 고도") }, earLabel { {}, juce::String::fromUTF8("5128 타이밍 응답") };
    juce::Slider width, spacing, distance;
    juce::ComboBox elevation, ear;
    juce::TextButton apply { juce::String::fromUTF8("모델 설정 적용") };
};
} // namespace xtc
