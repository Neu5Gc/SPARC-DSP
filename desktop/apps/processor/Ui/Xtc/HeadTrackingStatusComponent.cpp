#include "HeadTrackingStatusComponent.h"

#include "HeadTracking/HeadTrackingService.h"
#include "UiTheme.h"

namespace xtc
{
namespace
{
// Translate controlled display text without changing backend values.
juce::String trackingStatusDisplayText (const juce::String& value)
{
    if (value == "Disabled") return juce::String::fromUTF8("사용 안 함");
    if (value == "Waiting for face") return juce::String::fromUTF8("얼굴을 기다리는 중");
    if (value == "Listening") return juce::String::fromUTF8("입력 대기 중");
    if (value == "Tracking") return juce::String::fromUTF8("추적 중");
    if (value == "Stale") return juce::String::fromUTF8("입력이 오래됨");
    if (value == "Error") return juce::String::fromUTF8("오류");
    if (value == "Unknown") return juce::String::fromUTF8("알 수 없음");
    if (value == "Tracking (recentered)") return juce::String::fromUTF8("추적 중 · 기준 설정됨");
    if (value == "Changing tracking input; waiting for the new session.") return juce::String::fromUTF8("추적 입력 변경 중 · 새 연결을 기다립니다.");
    if (value == "Managed webcam helper or loopback receiver is not running.") return juce::String::fromUTF8("웹캠 추적 도우미 또는 로컬 수신기가 실행 중이 아닙니다.");
    if (value == "OpenTrack receiver is not listening.") return juce::String::fromUTF8("OpenTrack 수신기가 대기 중이 아닙니다.");
    if (value == "Waiting for a face pose from the built-in webcam") return juce::String::fromUTF8("내장 웹캠의 얼굴 자세를 기다리는 중");
    if (value == "Waiting for OpenTrack pose data") return juce::String::fromUTF8("OpenTrack 자세 입력을 기다리는 중");
    if (value == "Pose data is stale") return juce::String::fromUTF8("자세 입력이 오래되었습니다");
    if (value == "Pose timing or values are invalid") return juce::String::fromUTF8("자세 시간 또는 값이 유효하지 않습니다");
    if (value == "Fresh tracking and Recenter are required.") return juce::String::fromUTF8("최신 추적 입력과 중앙 맞추기가 필요합니다.");
    if (value == "OpenTrack coordinates in cm; axes follow the sender.") return juce::String::fromUTF8("OpenTrack 좌표 단위는 cm이며 축은 송신기 기준입니다.");
    if (value == "No camera position reference. Recenter with the webcam active.") return juce::String::fromUTF8("카메라 위치 기준이 없습니다. 웹캠이 켜진 상태에서 중앙을 맞추세요.");
    if (value == "Invalid camera orientation.") return juce::String::fromUTF8("카메라 방향이 유효하지 않습니다.");
    if (value == "Estimated face width is outside 5..35 cm.") return juce::String::fromUTF8("추정 얼굴 너비가 5~35 cm 범위를 벗어났습니다.");
    if (value == "Invalid camera position.") return juce::String::fromUTF8("카메라 위치가 유효하지 않습니다.");
    if (value == "Camera depth branch changed. Recenter after tracking stabilises.") return juce::String::fromUTF8("카메라 깊이 추정이 바뀌었습니다. 추적이 안정되면 중앙을 다시 맞추세요.");
    if (value == "Nose-to-head-centre offset is outside 0..20 cm.") return juce::String::fromUTF8("코와 머리 중심 간격이 0~20 cm 범위를 벗어났습니다.");
    if (value == "Estimated head-centre position; +X your right, +Y up, +Z toward camera. Ears are not measured.") return juce::String::fromUTF8("추정 머리 중심 위치입니다. +X는 사용자 오른쪽, +Y는 위, +Z는 카메라 방향입니다. 귀 위치는 측정하지 않습니다.");
    if (value == "Camera position exceeds the supported 2 m reference range.") return juce::String::fromUTF8("카메라 위치가 지원 범위인 기준점 2 m를 벗어났습니다.");
    if (value == "Stereo XTC / current-pose BRIR + XTC") return juce::String::fromUTF8("스테레오 XTC / 현재 자세 BRIR + XTC");
    if (value == "Modelled BRIR / head rotation") return juce::String::fromUTF8("모델 BRIR / 머리 회전");
    if (value == "Face forward at the reference seat, Recenter, then move gently within +/-15 cm. Camera head-centre scale is estimated from the BRIR donor/manual prior, not measured ear anatomy. Virtual speaker range is assumed.") return juce::String::fromUTF8("기준 좌석에서 정면을 보고 중앙을 맞춘 뒤 ±15 cm 안에서 천천히 움직이세요. 머리 중심 척도는 BRIR 제공자 정보나 수동 입력으로 추정하며 귀의 실제 측정값이 아닙니다. 가상 스피커 거리는 가정값입니다.");
    if (value == "Fixed listening centre. Recenter defines forward; moving your head sideways is not modelled.") return juce::String::fromUTF8("청취 중심은 고정됩니다. 중앙 맞추기로 정면을 정하며 머리의 좌우 이동은 모델링하지 않습니다.");
    if (value == "Waiting for fresh tracking input.") return juce::String::fromUTF8("최신 추적 입력을 기다리는 중입니다.");
    if (value == "Outside the calibrated range; the current filter is held.") return juce::String::fromUTF8("보정 범위를 벗어나 현재 필터를 유지합니다.");
    return value;
}


juce::String stateName (head_tracking::HeadTrackingRuntimeState state,
                        head_tracking::HeadTrackingInputSource source)
{
    using State = head_tracking::HeadTrackingRuntimeState;
    switch (state)
    {
        case State::disabled:  return "Disabled";
        case State::listening: return source == head_tracking::HeadTrackingInputSource::managedWebcam
                                      ? "Waiting for face" : "Listening";
        case State::tracking:  return "Tracking";
        case State::stale:     return "Stale";
        case State::error:     return "Error";
    }

    return "Unknown";
}

juce::String sourceName (head_tracking::HeadTrackingInputSource source)
{
    return source == head_tracking::HeadTrackingInputSource::managedWebcam
        ? juce::String::fromUTF8("내장 웹캠 추적") : "OpenTrack UDP";
}

juce::String degreesText (double value)
{
    return juce::String (value, 1) + juce::String::charToString (0x00b0);
}
}

HeadTrackingStatusComponent::HeadTrackingStatusComponent (
    head_tracking::HeadTrackingService& serviceToUse)
    : service (serviceToUse)
{
    for (auto* component : { static_cast<juce::Component*> (&title),
                             static_cast<juce::Component*> (&stateLabel),
                             static_cast<juce::Component*> (&sourceLabel),
                             static_cast<juce::Component*> (&endpointLabel),
                             static_cast<juce::Component*> (&backendDetailLabel),
                             static_cast<juce::Component*> (&poseLabel),
                             static_cast<juce::Component*> (&packetLabel),
                             static_cast<juce::Component*> (&telemetryNotice),
                             static_cast<juce::Component*> (&interactionMessage),
                             static_cast<juce::Component*> (&recenterButton),
                             static_cast<juce::Component*> (&clearCenterButton) })
        addAndMakeVisible (*component);

    title.setText (juce::String::fromUTF8("머리 추적"), juce::dontSendNotification);
    recenterButton.setButtonText (juce::String::fromUTF8("중앙 맞추기"));
    clearCenterButton.setButtonText (juce::String::fromUTF8("기준 지우기"));
    title.setFont (juce::FontOptions (22.0f, juce::Font::bold));
    stateLabel.setComponentID ("head-tracking-runtime-state");
    sourceLabel.setComponentID ("head-tracking-runtime-source");
    endpointLabel.setComponentID ("head-tracking-runtime-port");
    backendDetailLabel.setComponentID ("head-tracking-runtime-backend-detail");
    poseLabel.setComponentID ("head-tracking-runtime-pose");
    packetLabel.setComponentID ("head-tracking-runtime-packets");
    telemetryNotice.setComponentID ("head-tracking-telemetry-notice");
    interactionMessage.setComponentID ("head-tracking-interaction-message");
    recenterButton.setComponentID ("head-tracking-recenter");
    clearCenterButton.setComponentID ("head-tracking-clear-center");

    stateLabel.setFont (juce::FontOptions (18.0f, juce::Font::bold));
    for (auto* label : { &sourceLabel, &endpointLabel, &backendDetailLabel,
                         &poseLabel, &packetLabel })
        label->setFont (juce::FontOptions (16.0f));

    telemetryNotice.setFont (juce::FontOptions (16.0f, juce::Font::bold));
    telemetryNotice.setColour (juce::Label::textColourId, ui::accentColour());
    interactionMessage.setFont (juce::FontOptions (16.0f));
    interactionMessage.setColour (juce::Label::textColourId,
                                  ui::textColour().withAlpha (0.78f));

    for (auto* label : { &title, &stateLabel, &sourceLabel, &endpointLabel,
                         &backendDetailLabel, &poseLabel, &packetLabel,
                         &telemetryNotice, &interactionMessage })
    {
        label->setJustificationType (juce::Justification::centredLeft);
        label->setMinimumHorizontalScale (0.72f);
    }

    ui::styleSecondaryButton (recenterButton);
    ui::styleDangerButton (clearCenterButton);

    recenterButton.onClick = [this]
    {
        juce::String error;
        if (service.recenter (error))
            interactionMessage.setText (juce::String::fromUTF8("최신 자세를 기준 위치로 설정했습니다."),
                                        juce::dontSendNotification);
        else
            interactionMessage.setText (juce::String::fromUTF8("중앙 맞추기 실패: ") + error,
                                        juce::dontSendNotification);
        refreshFromService();
    };

    clearCenterButton.onClick = [this]
    {
        service.clearReference();
        interactionMessage.setText (juce::String::fromUTF8("기준 위치를 지웠습니다."),
                                    juce::dontSendNotification);
        refreshFromService();
    };

    ui::applyThemeRecursively (*this);
    telemetryNotice.setColour (juce::Label::textColourId, ui::accentColour());
    interactionMessage.setColour (juce::Label::textColourId,
                                  ui::textColour().withAlpha (0.78f));
    refreshSpatialProcessingNotice();
    refreshFromService();
}

int HeadTrackingStatusComponent::getPreferredHeight (int) const noexcept
{
    return 316;
}

void HeadTrackingStatusComponent::paint (juce::Graphics& graphics)
{
    ui::paintCard (graphics, getLocalBounds(), 18.0f);
}

void HeadTrackingStatusComponent::resized()
{
    auto area = getLocalBounds().reduced (18);
    title.setBounds (area.removeFromTop (26));
    area.removeFromTop (6);
    stateLabel.setBounds (area.removeFromTop (24));
    sourceLabel.setBounds (area.removeFromTop (22));
    endpointLabel.setBounds (area.removeFromTop (22));
    backendDetailLabel.setBounds (area.removeFromTop (22));
    poseLabel.setBounds (area.removeFromTop (22));
    packetLabel.setBounds (area.removeFromTop (22));
    area.removeFromTop (4);
    telemetryNotice.setBounds (area.removeFromTop (22));
    interactionMessage.setBounds (area.removeFromTop (22));
    area.removeFromTop (8);

    auto buttons = area.removeFromTop (36);
    const auto gap = 16;
    const auto buttonWidth = juce::jmax (140, (buttons.getWidth() - gap) / 2);
    recenterButton.setBounds (buttons.removeFromLeft (buttonWidth));
    buttons.removeFromLeft (gap);
    clearCenterButton.setBounds (buttons);
}

void HeadTrackingStatusComponent::refreshFromService()
{
    const auto current = service.snapshot();
    const auto webcam = current.source.source
                     == head_tracking::HeadTrackingInputSource::managedWebcam;
    const auto stateText = stateName (current.state, current.source.source);
    stateLabel.setText (juce::String::fromUTF8("상태   ") + trackingStatusDisplayText (stateText)
                            + (current.statusMessage.isNotEmpty()
                               && ! current.statusMessage.equalsIgnoreCase (stateText)
                                   ? " - " + trackingStatusDisplayText (current.statusMessage)
                                   : juce::String()),
                        juce::dontSendNotification);
    stateLabel.setColour (juce::Label::textColourId,
                          current.state == head_tracking::HeadTrackingRuntimeState::error
                              ? juce::Colour (0xffcf6d62)
                          : current.state == head_tracking::HeadTrackingRuntimeState::tracking
                              ? ui::accentColour()
                              : ui::textColour());

    sourceLabel.setText (juce::String::fromUTF8("입력   ") + sourceName (current.source.source),
                         juce::dontSendNotification);

    if (webcam)
    {
        auto camera = current.config.managedWebcam.cameraIndex < 0
            ? juce::String (juce::String::fromUTF8("선택 안 함")) : current.source.deviceName;
        if (camera.isEmpty())
            camera = current.config.managedWebcam.cameraName;
        if (camera.isEmpty())
            camera = juce::String::fromUTF8("카메라 ") + juce::String (current.config.managedWebcam.cameraIndex);
        endpointLabel.setText (juce::String::fromUTF8("카메라   ") + camera + juce::String::fromUTF8("   추적 도우미 ")
                                   + (current.source.helperRunning ? juce::String::fromUTF8("실행 중") : juce::String::fromUTF8("중지됨")),
                               juce::dontSendNotification);

        juce::String detail = juce::String::fromUTF8("추적기   ");
        detail << (current.source.backendName.isNotEmpty()
                       ? current.source.backendName : juce::String ("OpenSeeFace"));
        if (current.source.rawLandmarkScore.has_value())
            detail << juce::String::fromUTF8("   얼굴 특징점 점수 ")
                   << juce::String (*current.source.rawLandmarkScore, 3);
        if (current.source.fitError.has_value())
            detail << juce::String::fromUTF8("   적합 오차 ") << juce::String (*current.source.fitError, 3);
        if (current.source.processId.has_value())
            detail << "   PID " << juce::String (*current.source.processId);
        backendDetailLabel.setText (detail, juce::dontSendNotification);
    }
    else
    {
        if (current.source.receiverListening && current.source.boundLoopbackPort > 0)
            endpointLabel.setText ("Loopback UDP   127.0.0.1:"
                                       + juce::String (current.source.boundLoopbackPort),
                                   juce::dontSendNotification);
        else
            endpointLabel.setText (juce::String::fromUTF8("로컬 UDP   연결 안 됨 (설정 포트 ")
                                       + juce::String (current.config.openTrackPort) + ")",
                                   juce::dontSendNotification);
        backendDetailLabel.setText (juce::String::fromUTF8("추적기   외부 OpenTrack 앱"),
                                    juce::dontSendNotification);
    }

    if (current.relativePose.has_value())
    {
        const auto& pose = *current.relativePose;
        auto lateral = juce::String (juce::String::fromUTF8("좌우 위치 없음"));
        if (current.relativeLateralCoordinate.has_value())
        {
            const auto& coordinate = *current.relativeLateralCoordinate;
            lateral = coordinate.space
                        == head_tracking::LateralCoordinateSpace::openTrackXCentimetres
                ? juce::String (coordinate.value, 1) + " cm"
                : juce::String (coordinate.value, 3) + juce::String::fromUTF8(" 영상 너비");
        }
        poseLabel.setText (juce::String::fromUTF8("상대 자세   X ") + lateral
                               + "   Yaw " + degreesText (pose.yawDegrees)
                               + "   Pitch " + degreesText (pose.pitchDegrees)
                               + "   Roll " + degreesText (pose.rollDegrees),
                           juce::dontSendNotification);
    }
    else if (current.source.latestPose.has_value() && ! current.hasReferencePose)
    {
        poseLabel.setText (juce::String::fromUTF8("상대 자세   기준 없음 · 중앙 맞추기를 누르세요"),
                           juce::dontSendNotification);
    }
    else
    {
        poseLabel.setText (webcam ? juce::String::fromUTF8("상대 자세   새로운 얼굴 자세를 기다리는 중")
                                  : juce::String::fromUTF8("상대 자세   새 기준 자세를 기다리는 중"),
                           juce::dontSendNotification);
    }

    auto samples = juce::String::fromUTF8("표본   ") + juce::String (current.source.acceptedSamples)
                 + juce::String::fromUTF8("개 수신   ") + juce::String (current.source.rejectedSamples)
                 + juce::String::fromUTF8("개 거부");
    if (current.source.latestPose.has_value())
        samples << juce::String::fromUTF8("   경과 ") << juce::String (current.sampleAgeSeconds * 1000.0, 0) << " ms";
    packetLabel.setText (samples, juce::dontSendNotification);

    recenterButton.setEnabled (
        current.state == head_tracking::HeadTrackingRuntimeState::tracking);
    clearCenterButton.setEnabled (current.hasReferencePose);
}

void HeadTrackingStatusComponent::setSpatialProcessingState (bool headTrackingModeActive,
                                                              juce::String detail)
{
    if (isHeadTrackingModeActive == headTrackingModeActive
        && spatialProcessingDetail == detail)
        return;
    isHeadTrackingModeActive = headTrackingModeActive;
    spatialProcessingDetail = std::move (detail);
    refreshSpatialProcessingNotice();
}

void HeadTrackingStatusComponent::refreshSpatialProcessingNotice()
{
    if (! isHeadTrackingModeActive)
    {
        telemetryNotice.setText (
            {},
            juce::dontSendNotification);
        telemetryNotice.setColour (juce::Label::textColourId,
                                   ui::textColour().withAlpha (0.78f));
        return;
    }

    telemetryNotice.setText (
        spatialProcessingDetail.isNotEmpty()
            ? spatialProcessingDetail
            : juce::String::fromUTF8("개인화 추적 · 좌우 위치별 측정 BRIR 묶음을 기다리는 중."),
        juce::dontSendNotification);
    telemetryNotice.setColour (juce::Label::textColourId, ui::accentColour());
}
} // namespace xtc
