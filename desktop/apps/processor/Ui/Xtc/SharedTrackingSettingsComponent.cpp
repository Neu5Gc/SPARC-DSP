#include "SharedTrackingSettingsComponent.h"

#include "UiTheme.h"
#include "HeadTracking/TrackingPositionEstimate.h"

#include <cmath>
#include <utility>

namespace xtc
{
namespace
{
bool hasFreshPose (const head_tracking::HeadTrackingRuntimeSnapshot& snapshot)
{
    return snapshot.state == head_tracking::HeadTrackingRuntimeState::tracking
        && snapshot.freshness.isUsable();
}

bool hasFreshLateralReference (const head_tracking::HeadTrackingRuntimeSnapshot& snapshot)
{
    return hasFreshPose (snapshot) && snapshot.hasReferencePose
        && snapshot.relativeLateralCoordinate.has_value()
        && head_tracking::isFinite (*snapshot.relativeLateralCoordinate);
}
}

SharedTrackingSettingsComponent::SharedTrackingSettingsComponent (
    shared_dummy_head::TrackingSettings initialSettings,
    head_tracking::HeadTrackingService& serviceToUse,
    ChangedCallback onChanged,
    bool trackingControls,
    bool personalTracking,
    bool poseAdaptiveXtc)
    : currentSettings (std::move (initialSettings)),
      service (serviceToUse),
      changedCallback (std::move (onChanged)),
      showTrackingControls (trackingControls),
      personalTrackingMode (personalTracking),
      poseAdaptiveXtcMode(poseAdaptiveXtc)
{
    currentSettings.sanitise();
    if (showTrackingControls)
        webcamInput = service.snapshot().config.inputSource == head_tracking::HeadTrackingInputSource::managedWebcam;
    descriptionLabel.setComponentID ("shared-tracking-model-description");
    referenceHintLabel.setText (
        juce::String::fromUTF8("기준 귀 간격은 타이밍 모델의 가정이며 Shared Dummy Head의 해부학적 실측값이 아닙니다. 근거가 있을 때만 기준값을 바꾸세요."),
        juce::dontSendNotification);

    auto setupSlider = [this] (juce::Slider& slider, const juce::String& id,
                                double minimum, double maximum, double step,
                                double initial, const juce::String& suffix)
    {
        slider.setComponentID ("shared-tracking-" + id);
        slider.setRange (minimum, maximum, step);
        slider.setTextValueSuffix (suffix);
        slider.setTextBoxStyle (juce::Slider::TextBoxRight, false, 90, 24);
        slider.setChangeNotificationOnlyOnRelease (true);
        slider.setScrollWheelEnabled (false);
        slider.setValue (initial, juce::dontSendNotification);
        ui::styleSliderTextBox (slider);
        slider.onValueChange = [this, &slider] { pushSettingsFromControls (&slider); };
    };

    setupSlider (earSpacingSlider, "ear-spacing", 10.0, 25.0, 0.1,
                 currentSettings.earSpacingCm, " cm");
    setupSlider (faceWidthOffsetSlider, "face-width-offset", -8.0, 8.0, 0.1,
                 currentSettings.faceWidthOffsetCm, " cm");
    setupSlider (noseToHeadCentreSlider, "nose-to-head-centre", 0.0, 20.0, 0.1,
                 currentSettings.noseToHeadCentreCm, " cm");
    faceWidthOffsetSlider.setTooltip (juce::String::fromUTF8("얼굴 윤곽 너비에서 귀 간격을 뺀 값입니다. 얼굴 윤곽 너비 = 귀 간격 + 보정값입니다. OpenSeeFace는 귀 입구를 관측하지 않으므로 근사 환산입니다."));
    noseToHeadCentreSlider.setTooltip (juce::String::fromUTF8("코끝에서 귀 중점을 지나는 면(ear midpoints)까지의 뒤쪽 거리입니다. 머리 회전과 함께 머리 중심을 추정하며 실제 귀 위치를 추적하지는 않습니다. 0이면 코 원점을 표시합니다."));
    webcamScaleBox.setComponentID ("shared-tracking-webcam-scale");
    webcamScaleBox.addItem (juce::String::fromUTF8("귀 간격으로 추정"), 1);
    webcamScaleBox.addItem (juce::String::fromUTF8("오른쪽 실측 이동 거리"), 2);
    webcamScaleBox.setSelectedId (currentSettings.webcamScaleMethod == 1 ? 1 : 2, juce::dontSendNotification);
    webcamScaleBox.onChange = [this] { pushSettingsFromControls(); };
    ui::styleComboBox (webcamScaleBox);
    mirrorViewButton.setComponentID ("shared-tracking-mirror-view");
    mirrorViewButton.setToggleState (currentSettings.mirrorTrackingView, juce::dontSendNotification);
    mirrorViewButton.setTooltip (juce::String::fromUTF8("카메라 특징점과 자세 표시만 좌우 반전합니다. 트래커 좌표나 음향 필터 선택 방향은 바꾸지 않습니다."));
    mirrorViewButton.onClick = [this] { pushSettingsFromControls(); };
    scaleHintLabel.setComponentID ("shared-tracking-scale-hint");
    setupSlider (referenceEarSpacingSlider, "reference-ear-spacing", 10.0, 25.0, 0.1,
                 currentSettings.referenceEarSpacingCm, " cm");
    setupSlider (speakerSpacingSlider, "speaker-spacing", 20.0, 500.0, 1.0,
                 currentSettings.speakerSpacingCm, " cm");
    setupSlider (listeningDistanceSlider, "listening-distance", 40.0, 500.0, 1.0,
                 currentSettings.listeningDistanceCm, " cm");
    setupSlider (speakerDistanceSlider, "speaker-distance", 40.0, 700.0, 1.0,
                 currentSettings.speakerDistanceCm, " cm");
    setupSlider (speakerHeightSlider, "speaker-height", -100.0, 100.0, 1.0,
                 currentSettings.speakerHeightCm, " cm");
    setupSlider (lateralRangeSlider, "lateral-range", 0.5, 15.0, 0.5,
                 currentSettings.lateralRangeCm, " cm");
    setupSlider (yawRangeSlider, "yaw-range", 1.0, 30.0, 0.5,
                 currentSettings.yawRangeDegrees, " deg");
    setupSlider (knownDistanceSlider, "known-right-distance", 1.0, 30.0, 0.5, 5.0, " cm");
    // This measurement is local to the two-step calibration, not a model setting.
    knownDistanceSlider.onValueChange = nullptr;
    referenceEarSpacingSlider.setTooltip (juce::String::fromUTF8("타이밍 모델의 기준 귀 간격입니다. 데이터셋의 해부학적 실측값이 아닙니다."));
    speakerSpacingSlider.setTooltip (juce::String::fromUTF8("왼쪽과 오른쪽 스피커 음향 중심 사이의 수평 거리입니다."));
    listeningDistanceSlider.setTooltip (juce::String::fromUTF8("머리 중심에서 두 스피커의 중점까지의 정면 거리입니다."));
    speakerDistanceSlider.setTooltip (juce::String::fromUTF8("각 스피커의 음향 중심에서 머리 중심까지의 실제 직선 거리입니다. 양쪽에 같은 거리를 사용하며 스피커 중점까지의 정면 거리와 구분하세요."));
    speakerHeightSlider.setTooltip (juce::String::fromUTF8("귀 높이를 기준으로 한 두 스피커 음향 중심의 높이입니다. 양수는 위, 음수는 아래입니다."));
    knownDistanceSlider.setTooltip (juce::String::fromUTF8("중앙 기준을 설정한 뒤 정면을 향한 상태에서 이 실측 거리만큼 실제 오른쪽으로 머리를 이동하세요."));

    acousticModelBox.setComponentID ("shared-tracking-acoustic-model");
    acousticModelBox.addItem (juce::String::fromUTF8("5128 + 치수 오프셋"), 1);
    acousticModelBox.addItem (juce::String::fromUTF8("해석적 구형 모델 (실험)"), 2);
    acousticModelBox.addItem (juce::String::fromUTF8("Geometry + 5128"), 3);
    acousticModelBox.setSelectedId (currentSettings.acousticModel + 1,
                                   juce::dontSendNotification);
    acousticModelBox.onChange = [this] { pushSettingsFromControls(); };
    ui::styleComboBox (acousticModelBox);

    elevationBox.setComponentID ("shared-tracking-hrtf-elevation");
    elevationBox.addItem (juce::String::fromUTF8("-30 deg (아래)"), 1);
    elevationBox.addItem (juce::String::fromUTF8("0 deg (귀 높이)"), 2);
    elevationBox.addItem (juce::String::fromUTF8("+30 deg (위)"), 3);
    elevationBox.setSelectedId (currentSettings.hrtfElevationDegrees / 30 + 2, juce::dontSendNotification);
    elevationBox.setTooltip (juce::String::fromUTF8("머리 중심의 수평면에 대한 두 스피커의 고도입니다. 대응하는 5128 고도 데이터를 선택합니다."));
    elevationBox.onChange = [this] { pushSettingsFromControls(); };
    ui::styleComboBox (elevationBox);
    earReferenceBox.setComponentID ("shared-tracking-hrtf-ear-reference");
    earReferenceBox.addItem (juce::String::fromUTF8("왼쪽 귀 기준"), 1);
    earReferenceBox.addItem (juce::String::fromUTF8("오른쪽 귀 기준"), 2);
    earReferenceBox.setSelectedId (currentSettings.hrtfEarReference, juce::dontSendNotification);
    earReferenceBox.setTooltip (juce::String::fromUTF8("선택한 5128 귀 응답을 반대쪽에 방향 대칭으로 사용합니다. 양 귀 응답을 평균하지 않습니다."));
    earReferenceBox.onChange = [this] { pushSettingsFromControls(); };
    ui::styleComboBox (earReferenceBox);
    templateTimingBox.setComponentID ("shared-tracking-template-timing");
    templateTimingBox.addItem (juce::String::fromUTF8("모델에서 추정"), 1);
    templateTimingBox.addItem (juce::String::fromUTF8("저장된 타이밍"), 2);
    templateTimingBox.setSelectedId (currentSettings.templateTiming == 1 ? 1 : 2, juce::dontSendNotification);
    templateTimingBox.setTooltip (juce::String::fromUTF8("제공된 5128 응답의 공통 시간 기준은 불확실합니다. 모델 추정은 가까운 귀의 공통 도달 오프셋을 가정하며 실측 시점을 복원하지 않습니다. 저장된 타이밍은 비교를 위해 원래 위상을 유지합니다."));
    templateTimingBox.onChange = [this] { pushSettingsFromControls(); };
    ui::styleComboBox (templateTimingBox);
    geometrySummaryLabel.setComponentID ("shared-tracking-geometry-summary");
    templateTimingHintLabel.setComponentID ("shared-tracking-template-timing-hint");

    motionAxisBox.setComponentID ("shared-tracking-motion-axis");
    motionAxisBox.addItem (juce::String::fromUTF8("좌우 평행 이동"), 1);
    motionAxisBox.addItem (juce::String::fromUTF8("yaw 회전 (좌우로 돌리기)"), 2);
    motionAxisBox.setSelectedId (currentSettings.motionAxis == 1 ? 2 : 1,
                                juce::dontSendNotification);
    motionAxisBox.onChange = [this] { pushSettingsFromControls(); };
    ui::styleComboBox (motionAxisBox);
    yawDirectionBox.setComponentID ("shared-tracking-yaw-direction");
    yawDirectionBox.addItem (juce::String::fromUTF8("트래커 yaw 양수 = 오른쪽"), 1);
    yawDirectionBox.addItem (juce::String::fromUTF8("트래커 yaw 양수 = 왼쪽 (반전)"), 2);
    yawDirectionBox.setSelectedId (currentSettings.yawDirectionSign < 0 ? 2 : 1,
                                  juce::dontSendNotification);
    yawDirectionBox.onChange = [this] { pushSettingsFromControls(); };
    ui::styleComboBox (yawDirectionBox);

    recenterButton.setComponentID ("shared-tracking-recenter");
    calibrateButton.setComponentID ("shared-tracking-calibrate");
    poseLabel.setComponentID ("shared-tracking-live-pose");
    calibrationStatusLabel.setComponentID ("shared-tracking-calibration-status");
    interactionLabel.setComponentID ("shared-tracking-interaction-status");
    cellsLabel.setComponentID ("shared-tracking-position-cells");
    recenterButton.onClick = [this] { recenter(); };
    calibrateButton.onClick = [this] { calibrateLateral(); };
    ui::styleSecondaryButton (recenterButton);
    ui::styleSecondaryButton (calibrateButton);

    for (auto* label : { &acousticModelLabel, &descriptionLabel, &earSpacingLabel, &referenceEarSpacingLabel,
                         &referenceHintLabel, &speakerSpacingLabel, &listeningDistanceLabel,
                         &speakerHeightLabel, &speakerDistanceLabel, &elevationLabel,
                         &earReferenceLabel, &geometrySummaryLabel, &templateTimingLabel,
                         &templateTimingHintLabel, &webcamScaleLabel, &faceWidthOffsetLabel,
                         &noseToHeadCentreLabel, &scaleHintLabel,
                         &motionAxisLabel, &rangeLabel, &cellsLabel, &knownDistanceLabel,
                         &yawDirectionLabel, &calibrationInstructionsLabel, &poseLabel,
                         &calibrationStatusLabel, &interactionLabel })
    {
        label->setFont (juce::FontOptions (16.0f));
        label->setJustificationType (juce::Justification::centredLeft);
        label->setMinimumHorizontalScale (1.f);
        addAndMakeVisible (*label);
    }
    for (auto* label : { &descriptionLabel, &referenceHintLabel, &cellsLabel,
                         &geometrySummaryLabel, &templateTimingHintLabel, &scaleHintLabel,
                         &calibrationInstructionsLabel, &calibrationStatusLabel,
                         &interactionLabel })
        label->setJustificationType (juce::Justification::topLeft);
    referenceHintLabel.setFont (juce::FontOptions (16.0f));

    for (auto* component : { static_cast<juce::Component*> (&acousticModelBox),
                             static_cast<juce::Component*> (&earSpacingSlider),
                             static_cast<juce::Component*> (&referenceEarSpacingSlider),
                             static_cast<juce::Component*> (&speakerSpacingSlider),
                             static_cast<juce::Component*> (&listeningDistanceSlider),
                             static_cast<juce::Component*> (&speakerHeightSlider),
                             static_cast<juce::Component*> (&speakerDistanceSlider),
                             static_cast<juce::Component*> (&elevationBox),
                             static_cast<juce::Component*> (&earReferenceBox),
                             static_cast<juce::Component*> (&templateTimingBox),
                             static_cast<juce::Component*> (&webcamScaleBox),
                             static_cast<juce::Component*> (&faceWidthOffsetSlider),
                             static_cast<juce::Component*> (&noseToHeadCentreSlider),
                             static_cast<juce::Component*> (&mirrorViewButton),
                             static_cast<juce::Component*> (&motionAxisBox),
                             static_cast<juce::Component*> (&lateralRangeSlider),
                             static_cast<juce::Component*> (&yawRangeSlider),
                             static_cast<juce::Component*> (&knownDistanceSlider),
                             static_cast<juce::Component*> (&yawDirectionBox),
                             static_cast<juce::Component*> (&recenterButton),
                             static_cast<juce::Component*> (&calibrateButton) })
        addAndMakeVisible (*component);

    ui::applyThemeRecursively (*this);
    referenceHintLabel.setColour (juce::Label::textColourId, ui::textColour().withAlpha (0.78f));
    refreshAxisControls();
    refreshFromService();
}

SharedTrackingSettingsComponent::~SharedTrackingSettingsComponent()
{
    stopTimer();
}

int SharedTrackingSettingsComponent::getPreferredHeight (int width) const noexcept
{
    // updateBounds=false is a pure layout query over the already cached labels.
    return const_cast<SharedTrackingSettingsComponent*>(this)->layoutEditor(width,false);
}

void SharedTrackingSettingsComponent::paint (juce::Graphics& g)
{g.fillAll (ui::bodyColour());}

void SharedTrackingSettingsComponent::resized()
{
    if(getWidth()<=32)return;
    const auto required=getPreferredHeight(getWidth());
    if(getHeight()<required){setSize(getWidth(),required);return;}
    layoutEditor(getWidth(),true);
}

int SharedTrackingSettingsComponent::layoutEditor(int width,bool updateBounds)
{
    auto area=juce::Rectangle<int>(0,0,juce::jmax(1,width),20000).reduced(16);
    constexpr int labelWidth=216;
    const auto place=[&](juce::Component& control,juce::Rectangle<int> bounds)
    {if(updateBounds)control.setBounds(bounds);};
    const auto paragraph=[&](juce::Label& label,int minimum)
    {
        if(!label.isVisible())return;
        const auto height=ui::calculateEditorHeight(label.getText(),area.getWidth(),label.getFont(),minimum,10,1200);
        place(label,area.removeFromTop(height));
    };
    const auto comboRow=[&](juce::Label& label,juce::ComboBox& box)
    {
        if(!label.isVisible())return;
        auto row=area.removeFromTop(34);place(label,row.removeFromLeft(labelWidth));place(box,row);area.removeFromTop(6);
    };
    const auto sliderRow=[&](juce::Label& label,juce::Slider& slider)
    {
        if(!label.isVisible())return;
        auto row=area.removeFromTop(36);place(label,row.removeFromLeft(labelWidth));place(slider,row);area.removeFromTop(4);
    };
    if(!personalTrackingMode)comboRow(acousticModelLabel,acousticModelBox);
    area.removeFromTop(2);paragraph(descriptionLabel,56);area.removeFromTop(8);
    if(personalTrackingMode)sliderRow(earSpacingLabel,earSpacingSlider);
    else if(currentSettings.acousticModel==2)
    {
        sliderRow(speakerSpacingLabel,speakerSpacingSlider);sliderRow(speakerDistanceLabel,speakerDistanceSlider);
        sliderRow(earSpacingLabel,earSpacingSlider);comboRow(elevationLabel,elevationBox);comboRow(earReferenceLabel,earReferenceBox);
        paragraph(geometrySummaryLabel,40);area.removeFromTop(6);comboRow(templateTimingLabel,templateTimingBox);
        paragraph(templateTimingHintLabel,40);area.removeFromTop(4);
    }
    else
    {
        sliderRow(earSpacingLabel,earSpacingSlider);
        if(currentSettings.acousticModel==0)
        {sliderRow(referenceEarSpacingLabel,referenceEarSpacingSlider);paragraph(referenceHintLabel,34);area.removeFromTop(4);}
        sliderRow(speakerSpacingLabel,speakerSpacingSlider);sliderRow(listeningDistanceLabel,listeningDistanceSlider);
        if(currentSettings.acousticModel==1)sliderRow(speakerHeightLabel,speakerHeightSlider);
    }
    if(showTrackingControls)
    {
        area.removeFromTop(6);
        if(!personalTrackingMode)
        {
            comboRow(motionAxisLabel,motionAxisBox);
            auto row=area.removeFromTop(36);place(rangeLabel,row.removeFromLeft(labelWidth));
            place(currentSettings.motionAxis==0?lateralRangeSlider:yawRangeSlider,row);area.removeFromTop(6);
            paragraph(cellsLabel,30);area.removeFromTop(6);
        }
        comboRow(webcamScaleLabel,webcamScaleBox);
        if(faceWidthOffsetSlider.isVisible())
        {sliderRow(faceWidthOffsetLabel,faceWidthOffsetSlider);sliderRow(noseToHeadCentreLabel,noseToHeadCentreSlider);}
        place(mirrorViewButton,area.removeFromTop(30));area.removeFromTop(4);
        paragraph(scaleHintLabel,54);area.removeFromTop(6);
        if(knownDistanceSlider.isVisible())sliderRow(knownDistanceLabel,knownDistanceSlider);
        if(yawDirectionBox.isVisible())comboRow(yawDirectionLabel,yawDirectionBox);
        paragraph(calibrationInstructionsLabel,54);area.removeFromTop(6);
        auto row=area.removeFromTop(34);
        if(calibrateButton.isVisible())
        {place(recenterButton,row.removeFromLeft((row.getWidth()-12)/2));row.removeFromLeft(12);place(calibrateButton,row);}
        else place(recenterButton,row);
        area.removeFromTop(8);paragraph(poseLabel,44);area.removeFromTop(4);
        paragraph(calibrationStatusLabel,54);area.removeFromTop(4);paragraph(interactionLabel,44);
    }
    if(updateBounds)for(auto* child:getChildren())if(!child->isVisible())child->setBounds({});
    return area.getY()+16;
}

void SharedTrackingSettingsComponent::visibilityChanged()
{
    updateTimerState();
}

void SharedTrackingSettingsComponent::parentHierarchyChanged()
{
    updateTimerState();
}

void SharedTrackingSettingsComponent::updateTimerState()
{
    if (showTrackingControls && isShowing())
    {
        if (! isTimerRunning())
            startTimerHz (5);
    }
    else
    {
        stopTimer();
    }
}

void SharedTrackingSettingsComponent::timerCallback()
{
    if (! showTrackingControls || ! isShowing())
    {
        stopTimer();
        return;
    }
    refreshFromService();
}

void SharedTrackingSettingsComponent::pushSettingsFromControls (juce::Slider* changedSlider)
{
    auto next = currentSettings;
    if (! personalTrackingMode)
    {
        next.acousticModel = acousticModelBox.getSelectedId() - 1;
        next.hrtfElevationDegrees = (elevationBox.getSelectedId() - 2) * 30;
        next.hrtfEarReference = earReferenceBox.getSelectedId();
        next.templateTiming = templateTimingBox.getSelectedId() == 1 ? 1 : 0;
        next.motionAxis = motionAxisBox.getSelectedId() == 2 ? 1 : 0;
        next.yawDirectionSign = yawDirectionBox.getSelectedId() == 2 ? -1 : 1;
        // Sliders snap to their display steps. Preserve the original precision of
        // every untouched setting, including fields hidden by another model/axis.
        if (changedSlider == &speakerHeightSlider && next.acousticModel == 1)
            next.speakerHeightCm = speakerHeightSlider.getValue();
        if (changedSlider == &referenceEarSpacingSlider && next.acousticModel == 0)
            next.referenceEarSpacingCm = referenceEarSpacingSlider.getValue();
        if (changedSlider == &speakerSpacingSlider)
            next.speakerSpacingCm = speakerSpacingSlider.getValue();
        if (changedSlider == &speakerDistanceSlider && next.acousticModel == 2)
            next.speakerDistanceCm = speakerDistanceSlider.getValue();
        if (changedSlider == &listeningDistanceSlider && next.acousticModel != 2)
            next.listeningDistanceCm = listeningDistanceSlider.getValue();
        if (changedSlider == &lateralRangeSlider && next.motionAxis == 0)
            next.lateralRangeCm = lateralRangeSlider.getValue();
        if (changedSlider == &yawRangeSlider && next.motionAxis == 1)
            next.yawRangeDegrees = yawRangeSlider.getValue();
    }
    if (changedSlider == &earSpacingSlider)
        next.earSpacingCm = earSpacingSlider.getValue();
    if (showTrackingControls)
    {
        next.webcamScaleMethod = webcamScaleBox.getSelectedId() == 1 ? 1 : 0;
        next.mirrorTrackingView = mirrorViewButton.getToggleState();
        if (changedSlider == &faceWidthOffsetSlider)
            next.faceWidthOffsetCm = faceWidthOffsetSlider.getValue();
        if (changedSlider == &noseToHeadCentreSlider)
            next.noseToHeadCentreCm = noseToHeadCentreSlider.getValue();
    }
    next.sanitise();
    if (next == currentSettings)
        return;
    const auto axisChanged = next.motionAxis != currentSettings.motionAxis
        || next.webcamScaleMethod != currentSettings.webcamScaleMethod;
    currentSettings = next;
    if (axisChanged)
    {
        calibrationArmed = false;
        setInteractionMessage ({});
    }
    refreshAxisControls();
    refreshFromService();
    resized();
    if (changedCallback)
        changedCallback (currentSettings);
}

void SharedTrackingSettingsComponent::refreshAxisControls()
{
    const auto sphere = ! personalTrackingMode && currentSettings.acousticModel == 1;
    const auto geometry = ! personalTrackingMode && currentSettings.acousticModel == 2;
    const auto legacy = ! personalTrackingMode && currentSettings.acousticModel == 0;
    acousticModelLabel.setVisible (! personalTrackingMode);
    acousticModelBox.setVisible (! personalTrackingMode);
    const auto staticLegacy = legacy && ! showTrackingControls;
    referenceEarSpacingLabel.setVisible (legacy && ! staticLegacy);
    referenceEarSpacingSlider.setVisible (legacy && ! staticLegacy);
    referenceHintLabel.setVisible (legacy && ! staticLegacy);
    listeningDistanceLabel.setVisible (! personalTrackingMode && ! geometry && ! staticLegacy);
    listeningDistanceSlider.setVisible (! personalTrackingMode && ! geometry && ! staticLegacy);
    earSpacingLabel.setVisible (! staticLegacy);
    earSpacingSlider.setVisible (! staticLegacy);
    speakerSpacingLabel.setVisible (! personalTrackingMode && ! staticLegacy);
    speakerSpacingSlider.setVisible (! personalTrackingMode && ! staticLegacy);
    for (auto* component : { static_cast<juce::Component*> (&speakerDistanceLabel),
                             static_cast<juce::Component*> (&speakerDistanceSlider),
                             static_cast<juce::Component*> (&elevationLabel),
                             static_cast<juce::Component*> (&elevationBox),
                             static_cast<juce::Component*> (&earReferenceLabel),
                             static_cast<juce::Component*> (&earReferenceBox),
                             static_cast<juce::Component*> (&geometrySummaryLabel),
                             static_cast<juce::Component*> (&templateTimingLabel),
                             static_cast<juce::Component*> (&templateTimingBox),
                             static_cast<juce::Component*> (&templateTimingHintLabel) })
        component->setVisible (geometry);
    speakerSpacingLabel.setText (geometry ? juce::String::fromUTF8("스피커 중심 간격") : juce::String::fromUTF8("스피커 간격"),
                                 juce::dontSendNotification);
    speakerHeightLabel.setVisible (sphere);
    speakerHeightSlider.setVisible (sphere);
    earSpacingLabel.setText (sphere ? juce::String::fromUTF8("머리 지름 / 귀 간격") : juce::String::fromUTF8("양 귀 입구 간격"),
                             juce::dontSendNotification);
    earSpacingSlider.setTooltip (sphere
        ? juce::String::fromUTF8("모델 머리의 지름입니다. 두 귀를 구의 반대쪽에 놓으므로 귀 간격과 지름이 같습니다.")
        : juce::String::fromUTF8("양 귀 입구 사이를 수평으로 측정한 거리입니다."));
    descriptionLabel.setText (poseAdaptiveXtcMode
        ? juce::String::fromUTF8("현재 자세의 스테레오 XTC는 회전과 추정 머리 중심 이동을 사용합니다. 귀 간격과 웹캠 보정값은 카메라 환산 기준이며 준비된 음향 HRTF의 크기는 바꾸지 않습니다. 안정적인 추적에서 중앙 기준을 설정하세요. 가상 스피커 거리는 렌더러에서 정합니다. 지원 이동 범위: ±15 cm.")
        :personalTrackingMode
        ? juce::String::fromUTF8("개인 추적은 녹음된 좌우 측정 기준점으로 실측 필터를 선택합니다. 귀 간격과 웹캠 보정값은 표시할 머리 중심 위치만 추정하며 개인 음향 필터를 다시 만들거나 크기를 바꾸지 않습니다. 조절을 놓으면 자동 반영됩니다.")
        : staticLegacy
        ? juce::String::fromUTF8("기존 고정 방식은 공통 HRIR 설정을 사용합니다. 여기서 스피커 거리와 귀 응답을 편집하려면 Geometry + 5128을 선택하세요.")
        : geometry
        ? juce::String::fromUTF8("스피커 배치와 귀 간격으로 공통 5128 응답을 조정합니다. 선택한 귀 응답을 반대쪽에 대칭으로 씁니다. 고정 재생과 추적은 같은 중앙 배치를 사용합니다. 개인 적합성은 검증하지 않았습니다. 조절을 놓으면 자동 반영됩니다.")
        : sphere
        ? juce::String::fromUTF8("실험용 구형 모델은 입력한 치수로 네 스피커·귀 경로와 주파수 응답을 계산하며 SOFA를 쓰지 않습니다. 귓바퀴 세부 구조·몸통·방 반사는 제외합니다. 5128과 동등한 품질은 검증하지 않았습니다. 조절을 놓으면 자동 반영됩니다.")
        : juce::String::fromUTF8("실험용 공통 추적은 입력한 치수로 네 경로의 지연과 상대 거리 게인을 조정합니다. 공통 HRTF 스펙트럼은 유지하는 근사이며 개인 실측이 아닙니다. 좁은 범위에서 사용하세요. 조절을 놓으면 자동 반영됩니다."),
        juce::dontSendNotification);
    if (geometry)
    {
        const auto elevation = juce::degreesToRadians (static_cast<double> (currentSettings.hrtfElevationDegrees));
        const auto horizontalRange = currentSettings.speakerDistanceCm * std::cos (elevation);
        const auto halfSeparation = currentSettings.speakerSpacingCm * 0.5;
        const auto forwardSquared = horizontalRange * horizontalRange - halfSeparation * halfSeparation;
        const auto valid = std::isfinite (forwardSquared) && forwardSquared > 0.0;
        const auto forward = valid ? std::sqrt (forwardSquared) : 0.0;
        geometrySummaryLabel.setText (valid
            ? juce::String::fromUTF8("계산된 스피커 방향각: ±") + juce::String (juce::radiansToDegrees (std::atan2 (halfSeparation, forward)), 1)
                + juce::String::fromUTF8(" deg · 정면 거리: ") + juce::String (forward, 1) + juce::String::fromUTF8(" cm · 높이: ")
                + juce::String (currentSettings.speakerDistanceCm * std::sin (elevation), 1) + " cm."
            : juce::String::fromUTF8("배치가 성립하지 않습니다. 스피커에서 머리까지의 거리를 늘리거나 스피커 간격을 줄이세요. 두 스피커가 청취 중앙보다 앞에 있어야 합니다."),
            juce::dontSendNotification);
        geometrySummaryLabel.setColour (juce::Label::textColourId,
            valid ? ui::textColour().withAlpha (0.78f) : juce::Colour (0xffaf463d));
        templateTimingHintLabel.setText (currentSettings.templateTiming == 1
            ? juce::String::fromUTF8("공통 도달 시점은 모델에서 추정합니다. 제공된 5128 데이터의 시간 기준이 불확실하므로 실측 시점을 복원했다는 뜻이 아닙니다.")
            : juce::String::fromUTF8("제공된 공통 타이밍을 비교용으로 유지합니다. 소스의 방향별 정렬이 추적에 영향을 줄 수 있으며 절대 타이밍은 검증하지 않았습니다."),
            juce::dontSendNotification);
    }
    for (auto* component : { static_cast<juce::Component*> (&motionAxisLabel),
                             static_cast<juce::Component*> (&motionAxisBox),
                             static_cast<juce::Component*> (&rangeLabel),
                             static_cast<juce::Component*> (&cellsLabel),
                             static_cast<juce::Component*> (&calibrationInstructionsLabel),
                             static_cast<juce::Component*> (&recenterButton),
                             static_cast<juce::Component*> (&poseLabel),
                             static_cast<juce::Component*> (&calibrationStatusLabel),
                             static_cast<juce::Component*> (&interactionLabel) })
        component->setVisible (showTrackingControls);
    const auto lateral = personalTrackingMode || currentSettings.motionAxis == 0;
    const auto measuredMove = lateral && ! usesEstimatedWebcamPosition();
    motionAxisLabel.setVisible (showTrackingControls && ! personalTrackingMode);
    motionAxisBox.setVisible (showTrackingControls && ! personalTrackingMode);
    rangeLabel.setVisible (showTrackingControls && ! personalTrackingMode);
    cellsLabel.setVisible (showTrackingControls && ! personalTrackingMode);
    lateralRangeSlider.setVisible (showTrackingControls && ! personalTrackingMode && lateral);
    yawRangeSlider.setVisible (showTrackingControls && ! personalTrackingMode && ! lateral);
    knownDistanceLabel.setVisible (showTrackingControls && measuredMove);
    knownDistanceSlider.setVisible (showTrackingControls && measuredMove);
    yawDirectionLabel.setVisible (showTrackingControls && ! lateral);
    yawDirectionBox.setVisible (showTrackingControls && ! lateral);
    calibrateButton.setVisible (showTrackingControls && measuredMove);
    webcamScaleLabel.setVisible (showTrackingControls);
    webcamScaleBox.setVisible (showTrackingControls);
    webcamScaleBox.setEnabled (webcamInput);
    mirrorViewButton.setVisible (showTrackingControls);
    scaleHintLabel.setVisible (showTrackingControls);
    for (auto* component : { static_cast<juce::Component*> (&faceWidthOffsetLabel),
                             static_cast<juce::Component*> (&faceWidthOffsetSlider),
                             static_cast<juce::Component*> (&noseToHeadCentreLabel),
                             static_cast<juce::Component*> (&noseToHeadCentreSlider) })
    {
        component->setVisible (showTrackingControls && currentSettings.webcamScaleMethod == 1);
        component->setEnabled (webcamInput);
    }
    scaleHintLabel.setText (! webcamInput
        ? juce::String::fromUTF8("OpenTrack은 자체 위치 단위를 제공합니다. 이 소스에서는 웹캠 귀 간격과 오프셋 설정을 쓰지 않습니다. 좌우 반전은 표시만 바꿉니다.")
        : currentSettings.webcamScaleMethod == 1
        ? juce::String::fromUTF8("실제 귀 관측이 아닌 머리 중심 추정입니다. 얼굴 윤곽 너비 = 귀 간격 + 너비 보정값입니다. 코 오프셋은 회전할 때 추정 원점을 뒤로 옮깁니다. 중앙 기준만 설정하며 실측 이동 보정은 필요하지 않습니다.")
        : juce::String::fromUTF8("실측 이동으로 현재 위치의 좌우 환산값을 정합니다. 카메라 거리가 바뀌면 다시 보정하세요. XYZ 표시는 귀 간격 치수의 추정값을 계속 사용하며 이 보정으로 바뀌지 않습니다."), juce::dontSendNotification);
    rangeLabel.setText (lateral ? juce::String::fromUTF8("좌우 이동 반범위") : juce::String::fromUTF8("yaw 회전 반범위"), juce::dontSendNotification);
    const auto range = lateral ? currentSettings.lateralRangeCm : currentSettings.yawRangeDegrees;
    const auto unit = lateral ? " cm" : " deg";
    cellsLabel.setText (juce::String::fromUTF8("5개 기준 위치: ") + juce::String (-range, 1) + ", "
                            + juce::String (-range / 2.0, 1) + ", 0, +"
                            + juce::String (range / 2.0, 1) + ", +" + juce::String (range, 1)
                            + unit + juce::String::fromUTF8(" · 선택한 움직임 축만 추적합니다."), juce::dontSendNotification);
    recenterButton.setButtonText (measuredMove ? juce::String::fromUTF8("1. 청취 중앙에서 기준 설정") : juce::String::fromUTF8("정면을 향해 중앙 기준 설정"));
    calibrationInstructionsLabel.setText (usesEstimatedWebcamPosition()
        ? (personalTrackingMode
            ? juce::String::fromUTF8("청취 중앙에서 정면을 향한 뒤 중앙 기준을 설정하세요. 추정 XYZ는 표시용이며 개인 필터는 녹음된 측정 기준점으로 계속 선택합니다.")
            : juce::String::fromUTF8("카메라를 얼굴 정면에 두세요. 청취 중앙에서 정면을 향한 뒤 중앙 기준을 설정하세요. 웹캠 환산값은 위의 청취자 치수를 사용합니다. 선택한 움직임 축만 공통 필터를 바꿉니다."))
        : measuredMove
        ? juce::String::fromUTF8("중앙에서 정면을 향해 기준을 설정하세요. 몸을 돌리지 않고 실제 오른쪽으로 실측 거리만큼 이동한 뒤 거리 보정을 누르세요. 이후 중앙으로 돌아오세요.")
        : juce::String::fromUTF8("청취 중앙에서 정면을 향해 기준을 설정하세요. 오른쪽으로 돌리면 모델 yaw가 양수여야 합니다. 필요하면 위의 트래커 yaw 방향을 바꾸세요. yaw만 공통 필터를 바꿉니다."),
        juce::dontSendNotification);
}

bool SharedTrackingSettingsComponent::usesEstimatedWebcamPosition() const noexcept
{
    return webcamInput && currentSettings.webcamScaleMethod == 1;
}

void SharedTrackingSettingsComponent::refreshFromService()
{
    if (! showTrackingControls)
        return;
    const auto snapshot = service.snapshot();
    const auto nextWebcamInput = snapshot.config.inputSource == head_tracking::HeadTrackingInputSource::managedWebcam;
    if (webcamInput != nextWebcamInput)
    {
        webcamInput = nextWebcamInput;
        calibrationArmed = false;
        refreshAxisControls();
        resized();
    }
    const auto fresh = hasFreshPose (snapshot);
    const auto sourceId = head_tracking::headTrackingSourceIdentity (snapshot);
    if (calibrationArmed
        && (! snapshot.hasReferencePose
            || calibrationReferenceGeneration != snapshot.referenceGeneration
            || calibrationSourceId != sourceId))
    {
        calibrationArmed = false;
        setInteractionMessage (juce::String::fromUTF8("보정 기준이 바뀌었습니다. 중앙으로 돌아가 기준을 다시 설정하세요."), true);
    }
    recenterButton.setEnabled (fresh && snapshot.source.latestPose.has_value()
                              && snapshot.source.latestPose->lateralCoordinate.has_value());
    calibrateButton.setEnabled (! usesEstimatedWebcamPosition()
                               && (personalTrackingMode || currentSettings.motionAxis == 0) && calibrationArmed
                               && hasFreshLateralReference (snapshot));

    const auto calibrated = currentSettings.lateralCalibrationValid
        && currentSettings.lateralCalibrationSourceId == sourceId;
    poseLabel.setTooltip({});
    if (! fresh)
    {
        poseLabel.setText (juce::String::fromUTF8("실시간 자세를 받지 못했습니다. 추적 입력과 상태를 확인하세요."), juce::dontSendNotification);
        poseLabel.setTooltip(snapshot.statusMessage);
    }
    else if (! snapshot.hasReferencePose)
        poseLabel.setText (juce::String::fromUTF8("실시간 자세: 먼저 청취 중앙에서 기준을 설정하세요."), juce::dontSendNotification);
    else if (usesEstimatedWebcamPosition())
    {
        const auto position = head_tracking::estimateTrackingPosition (snapshot, currentSettings);
        poseLabel.setText (position.available
            ? juce::String::fromUTF8("추정 머리 중심: X ") + juce::String (position.xCm, 2)
                + "  Y " + juce::String (position.yCm, 2) + "  Z " + juce::String (position.zCm, 2)
                + juce::String::fromUTF8(" cm (오른쪽 / 위 / 카메라 쪽)")
            : juce::String::fromUTF8("머리 중심 위치를 추정할 수 없습니다. 추적 기준과 얼굴 치수를 확인하세요."), juce::dontSendNotification);
        if(!position.available)poseLabel.setTooltip(position.detail);
    }
    else if (! personalTrackingMode && currentSettings.motionAxis == 1 && snapshot.relativePose.has_value())
        poseLabel.setText (juce::String::fromUTF8("모델 yaw: ") + juce::String (snapshot.relativePose->yawDegrees
                                                          * currentSettings.yawDirectionSign, 1)
                              + juce::String::fromUTF8(" deg (양수 = 오른쪽 회전)"), juce::dontSendNotification);
    else if (snapshot.relativeLateralCoordinate.has_value())
    {
        const auto& coordinate = *snapshot.relativeLateralCoordinate;
        const auto text = calibrated
            ? (personalTrackingMode ? juce::String::fromUTF8("보정된 좌우 이동: ") : juce::String::fromUTF8("모델 위치: ")) + juce::String (coordinate.value * currentSettings.lateralUnitsToCm, 2)
                  + juce::String::fromUTF8(" cm (양수 = 실제 오른쪽)")
            : juce::String::fromUTF8("트래커 이동: ") + juce::String (coordinate.value, 4)
                  + (coordinate.space == head_tracking::LateralCoordinateSpace::openTrackXCentimetres
                         ? juce::String::fromUTF8(" 트래커 cm · 실제 방향을 보정하세요.")
                         : juce::String::fromUTF8(" 영상 너비 · 실측 거리 보정이 필요합니다."));
        poseLabel.setText (text, juce::dontSendNotification);
    }
    else
        poseLabel.setText (juce::String::fromUTF8("실시간 자세: 사용할 수 있는 상대 좌표가 없습니다."), juce::dontSendNotification);

    if (usesEstimatedWebcamPosition())
        calibrationStatusLabel.setText (personalTrackingMode
            ? juce::String::fromUTF8("청취자 치수는 표시할 위치만 추정합니다. 개인 필터는 측정 당시 소스 좌표와 기준점을 유지합니다.")
            : juce::String::fromUTF8("귀 간격 환산은 해부학적 근사입니다. 실제 귀 특징점을 측정하지 않습니다. 거리 정확도가 필요하면 자로 이동량을 비교하세요."), juce::dontSendNotification);
    else if (! personalTrackingMode && currentSettings.motionAxis == 1)
        calibrationStatusLabel.setText (
            juce::String::fromUTF8("yaw는 트래커의 각도와 위에서 선택한 방향을 사용합니다. 트래커 설정을 바꿀 때마다 오른쪽으로 돌려 부호를 확인하세요."), juce::dontSendNotification);
    else if (calibrated)
        calibrationStatusLabel.setText (
            juce::String::fromUTF8("이 소스의 좌우 환산값: ") + juce::String (currentSettings.lateralUnitsToCm, 3)
                + juce::String::fromUTF8(" cm / 트래커 단위 · 현재 카메라 거리와 추적 설정에서만 유효합니다."),
            juce::dontSendNotification);
    else
        calibrationStatusLabel.setText (
            personalTrackingMode
                ? juce::String::fromUTF8("선택 항목인 좌우 표시 보정을 설정하지 않았습니다. 개인 추적은 녹음된 기준점을 사용하므로 이 환산값이 필수는 아닙니다.")
                : currentSettings.lateralCalibrationValid
                ? juce::String::fromUTF8("저장된 좌우 보정은 다른 소스용입니다. 현재 소스에서 중앙 기준과 거리 보정을 다시 진행하세요.")
                : juce::String::fromUTF8("OpenTrack을 포함한 좌우 추적에는 오른쪽 실측 이동 보정이 필요합니다. 위의 두 단계를 진행하세요."),
            juce::dontSendNotification);
    resized();
}

void SharedTrackingSettingsComponent::recenter()
{
    calibrationArmed = false;
    juce::String error;
    if (! service.recenter (error))
    {
        setInteractionMessage (juce::String::fromUTF8("중앙 기준을 설정하지 못했습니다. 추적 신호를 확인한 뒤 다시 시도하세요."), true, error);
        refreshFromService();
        return;
    }
    const auto snapshot = service.snapshot();
    if (! hasFreshLateralReference (snapshot))
    {
        setInteractionMessage (juce::String::fromUTF8("새 중앙 자세를 받지 못했습니다. 청취 중앙에서 기준 설정을 다시 시도하세요."), true);
        refreshFromService();
        return;
    }
    calibrationReferenceGeneration = snapshot.referenceGeneration;
    calibrationSourceId = head_tracking::headTrackingSourceIdentity (snapshot);
    calibrationArmed = ! usesEstimatedWebcamPosition()
        && (personalTrackingMode || currentSettings.motionAxis == 0);
    setInteractionMessage (calibrationArmed
        ? juce::String::fromUTF8("중앙 기준을 설정했습니다. 정면을 유지하고 실제 오른쪽으로 ") + juce::String (knownDistanceSlider.getValue(), 1)
              + juce::String::fromUTF8(" cm 이동한 뒤 거리 보정을 누르세요.")
        : usesEstimatedWebcamPosition()
        ? juce::String::fromUTF8("중앙 기준을 설정했습니다. 추정 머리 중심 XYZ가 이 기준을 사용하며 이동 거리 보정은 필요하지 않습니다.")
        : juce::String::fromUTF8("중앙 기준을 설정했습니다. 오른쪽으로 돌려 표시된 모델 yaw가 양수인지 확인하세요."));
    refreshFromService();
}

void SharedTrackingSettingsComponent::calibrateLateral()
{
    const auto snapshot = service.snapshot();
    const auto sourceId = head_tracking::headTrackingSourceIdentity (snapshot);
    if (usesEstimatedWebcamPosition() || (! personalTrackingMode && currentSettings.motionAxis != 0) || ! calibrationArmed
        || ! hasFreshLateralReference (snapshot)
        || calibrationReferenceGeneration != snapshot.referenceGeneration
        || calibrationSourceId != sourceId)
    {
        setInteractionMessage (juce::String::fromUTF8("보정에는 새 자세와 동일한 중앙 기준이 필요합니다. 두 단계를 다시 진행하세요."), true);
        refreshFromService();
        return;
    }
    const auto& coordinate = *snapshot.relativeLateralCoordinate;
    const auto minimumDisplacement = coordinate.space == head_tracking::LateralCoordinateSpace::openTrackXCentimetres
        ? 0.01 : 0.0001;
    if (std::abs (coordinate.value) < minimumDisplacement)
    {
        setInteractionMessage (juce::String::fromUTF8("트래커 이동량이 너무 작습니다. 오른쪽으로 실측 거리만큼 이동해 다시 시도하세요."), true);
        return;
    }
    const auto scale = knownDistanceSlider.getValue() / coordinate.value;
    if (! std::isfinite (scale) || std::abs (scale) < 1.0e-6 || std::abs (scale) > 1.0e6)
    {
        setInteractionMessage (juce::String::fromUTF8("보정 환산값이 유효하지 않습니다. 실측 거리와 트래커 이동량을 확인해 다시 시도하세요."), true);
        return;
    }
    auto next = currentSettings;
    next.lateralUnitsToCm = scale;
    next.lateralCalibrationValid = true;
    next.lateralCalibrationSourceId = sourceId;
    next.sanitise();
    if (! next.lateralCalibrationValid || next.lateralUnitsToCm != scale)
    {
        setInteractionMessage (juce::String::fromUTF8("보정 환산값이 지원 범위를 벗어났습니다. 설정을 확인하고 두 단계를 다시 진행하세요."), true);
        return;
    }
    const auto changed = ! (next == currentSettings);
    currentSettings = next;
    calibrationArmed = false;
    setInteractionMessage (juce::String::fromUTF8("거리 보정을 저장했습니다. 청취 중앙으로 돌아온 뒤 오른쪽 이동이 양수 cm로 표시되는지 확인하세요."));
    refreshFromService();
    if (changed && changedCallback)
        changedCallback (currentSettings);
}

void SharedTrackingSettingsComponent::setInteractionMessage (juce::String message, bool isError, juce::String detail)
{
    interactionLabel.setText (std::move (message), juce::dontSendNotification);
    interactionLabel.setTooltip(std::move(detail));
    resized();
    interactionLabel.setColour (juce::Label::textColourId,
                                isError ? juce::Colour (0xffaf463d) : ui::accentColour());
}
} // namespace xtc
