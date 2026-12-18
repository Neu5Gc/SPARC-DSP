#pragma once

#include "JuceIncludes.h"
#include "HeadTracking/HeadTrackingService.h"
#include "Xtc/SharedDummyHead/SharedTrackingModel.h"

#include <cstdint>
#include <functional>

namespace xtc
{
/** Control-only editor for static and tracked shared HRTF modes. Settings are
    published on release; the owner performs persistence and bank generation. */
class SharedTrackingSettingsComponent final : public juce::Component,
                                              private juce::Timer
{
public:
    using ChangedCallback = std::function<void(shared_dummy_head::TrackingSettings)>;

    SharedTrackingSettingsComponent (shared_dummy_head::TrackingSettings initialSettings,
                                     head_tracking::HeadTrackingService&,
                                     ChangedCallback onChanged,
                                     bool trackingControls = true,
                                     bool personalTracking = false,
                                     bool poseAdaptiveXtc = false);
    ~SharedTrackingSettingsComponent() override;

    [[nodiscard]] int getPreferredHeight (int width = 680) const noexcept;
    void paint (juce::Graphics&) override;
    void resized() override;
    void visibilityChanged() override;
    void parentHierarchyChanged() override;

private:
    void pushSettingsFromControls (juce::Slider* changedSlider = nullptr);
    void refreshAxisControls();
    void refreshFromService();
    void updateTimerState();
    void timerCallback() override;
    void recenter();
    void calibrateLateral();
    int layoutEditor(int width,bool updateBounds);
    void setInteractionMessage (juce::String, bool isError = false, juce::String detail = {});

    shared_dummy_head::TrackingSettings currentSettings;
    head_tracking::HeadTrackingService& service;
    ChangedCallback changedCallback;
    const bool showTrackingControls;
    const bool personalTrackingMode;
    const bool poseAdaptiveXtcMode;
    bool webcamInput = false;
    bool usesEstimatedWebcamPosition() const noexcept;
    bool calibrationArmed = false;
    std::uint64_t calibrationReferenceGeneration = 0;
    juce::String calibrationSourceId;

    juce::Label acousticModelLabel { {}, juce::String::fromUTF8("음향 모델") };
    juce::ComboBox acousticModelBox;
    juce::Label descriptionLabel;
    juce::Label earSpacingLabel { {}, juce::String::fromUTF8("양 귀 입구 간격") };
    juce::Slider earSpacingSlider { juce::Slider::LinearHorizontal, juce::Slider::TextBoxRight };
    juce::Label referenceEarSpacingLabel { {}, juce::String::fromUTF8("모델 기준 귀 간격") };
    juce::Slider referenceEarSpacingSlider { juce::Slider::LinearHorizontal, juce::Slider::TextBoxRight };
    juce::Label referenceHintLabel;
    juce::Label speakerSpacingLabel { {}, juce::String::fromUTF8("스피커 간격") };
    juce::Slider speakerSpacingSlider { juce::Slider::LinearHorizontal, juce::Slider::TextBoxRight };
    juce::Label listeningDistanceLabel { {}, juce::String::fromUTF8("스피커 중점까지 정면 거리") };
    juce::Slider listeningDistanceSlider { juce::Slider::LinearHorizontal, juce::Slider::TextBoxRight };
    juce::Label speakerHeightLabel { {}, juce::String::fromUTF8("귀 높이에 대한 스피커 높이") };
    juce::Slider speakerHeightSlider { juce::Slider::LinearHorizontal, juce::Slider::TextBoxRight };
    juce::Label speakerDistanceLabel { {}, juce::String::fromUTF8("스피커에서 머리 중심까지") };
    juce::Slider speakerDistanceSlider { juce::Slider::LinearHorizontal, juce::Slider::TextBoxRight };
    juce::Label elevationLabel { {}, juce::String::fromUTF8("스피커 고도") };
    juce::ComboBox elevationBox;
    juce::Label earReferenceLabel { {}, juce::String::fromUTF8("5128 기준 귀") };
    juce::ComboBox earReferenceBox;
    juce::Label geometrySummaryLabel;
    juce::Label templateTimingLabel { {}, juce::String::fromUTF8("기준 응답 타이밍") };
    juce::ComboBox templateTimingBox;
    juce::Label templateTimingHintLabel;
    juce::Label motionAxisLabel { {}, juce::String::fromUTF8("추적할 움직임") };
    juce::ComboBox motionAxisBox;
    juce::Label rangeLabel;
    juce::Slider lateralRangeSlider { juce::Slider::LinearHorizontal, juce::Slider::TextBoxRight };
    juce::Slider yawRangeSlider { juce::Slider::LinearHorizontal, juce::Slider::TextBoxRight };
    juce::Label cellsLabel;
    juce::Label webcamScaleLabel { {}, juce::String::fromUTF8("웹캠 위치 환산 기준") };
    juce::ComboBox webcamScaleBox;
    juce::Label faceWidthOffsetLabel { {}, juce::String::fromUTF8("얼굴 윤곽 너비 보정") };
    juce::Slider faceWidthOffsetSlider { juce::Slider::LinearHorizontal, juce::Slider::TextBoxRight };
    juce::Label noseToHeadCentreLabel { {}, juce::String::fromUTF8("코에서 머리 중심까지") };
    juce::Slider noseToHeadCentreSlider { juce::Slider::LinearHorizontal, juce::Slider::TextBoxRight };
    juce::ToggleButton mirrorViewButton { juce::String::fromUTF8("추적 화면 좌우 반전") };
    juce::Label scaleHintLabel;
    juce::Label knownDistanceLabel { {}, juce::String::fromUTF8("오른쪽으로 이동한 실측 거리") };
    juce::Slider knownDistanceSlider { juce::Slider::LinearHorizontal, juce::Slider::TextBoxRight };
    juce::Label yawDirectionLabel { {}, juce::String::fromUTF8("트래커 yaw 방향") };
    juce::ComboBox yawDirectionBox;
    juce::Label calibrationInstructionsLabel;
    juce::TextButton recenterButton { juce::String::fromUTF8("1. 청취 중앙에서 기준 설정") };
    juce::TextButton calibrateButton { juce::String::fromUTF8("2. 오른쪽 위치에서 거리 보정") };
    juce::Label poseLabel;
    juce::Label calibrationStatusLabel;
    juce::Label interactionLabel;
};
} // namespace xtc
