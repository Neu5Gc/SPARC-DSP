#include "HeadTrackingMonitorComponent.h"

#include "UiTheme.h"
#include "HeadTracking/TrackingPositionEstimate.h"

#include <array>
#include <cmath>
#include <utility>
#include <vector>

namespace xtc
{
namespace
{
// Translate controlled display text without changing backend values.
juce::String trackingDisplayText (const juce::String& value)
{
    if (value == "Disabled") return juce::String::fromUTF8("사용 안 함");
    if (value == "Tracking") return juce::String::fromUTF8("추적 중");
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


constexpr auto errorColour = 0xffae473f;
constexpr auto warningColour = 0xff9c6719;

bool freshPose (const head_tracking::HeadTrackingRuntimeSnapshot& value)
{
    return value.state == head_tracking::HeadTrackingRuntimeState::tracking
        && value.freshness.isUsable() && value.source.latestPose.has_value()
        && head_tracking::isFinite (value.source.latestPose->pose);
}

juce::String stateText (head_tracking::HeadTrackingRuntimeState state)
{
    using State = head_tracking::HeadTrackingRuntimeState;
    switch (state)
    {
        case State::tracking: return juce::String::fromUTF8("최신 자세 수신");
        case State::listening: return juce::String::fromUTF8("자세 입력 대기");
        case State::stale: return juce::String::fromUTF8("입력이 오래됨");
        case State::error: return juce::String::fromUTF8("입력 오류");
        case State::disabled: return juce::String::fromUTF8("입력 꺼짐");
    }
    return juce::String::fromUTF8("사용 불가");
}

juce::String angles (const head_tracking::Pose6D& pose)
{
    return "Y " + juce::String (pose.yawDegrees, 1)
        + "   P " + juce::String (pose.pitchDegrees, 1)
        + "   R " + juce::String (pose.rollDegrees, 1) + " deg";
}

void styleLabel (juce::Label& label, float fontSize = 16.0f, bool bold = false)
{
    label.setFont (juce::FontOptions (fontSize, bold ? juce::Font::bold : juce::Font::plain));
    label.setJustificationType (juce::Justification::centredLeft);
    label.setMinimumHorizontalScale (0.9f);
    label.setColour (juce::Label::textColourId, ui::textColour());
}
}

// OpenSeeFace v1.20.4 uses an image row/column PnP basis. With this
// glyph's frontal projection, Camera=(-Y,-P,+R), Mirror=(+Y,-P,-R).
// This conversion is presentation-only: source angles and acoustic anchors stay native.
head_tracking::Pose6D HeadTrackingMonitorComponent::displayAngles (
    head_tracking::Pose6D pose, bool mirror) noexcept
{
    pose.yawDegrees *= mirror ? 1.0 : -1.0;
    pose.pitchDegrees *= -1.0;
    pose.rollDegrees *= mirror ? -1.0 : 1.0;
    return pose;
}

class HeadTrackingMonitorComponent::LandmarkView final : public juce::Component
{
public:
    LandmarkView() { setComponentID ("head-tracking-monitor-landmarks"); }

    void setSnapshot (const head_tracking::HeadTrackingRuntimeSnapshot& value, bool mirrorView)
    {
        const auto nextFresh = freshPose (value);
        const auto webcam = value.config.inputSource == head_tracking::HeadTrackingInputSource::managedWebcam;
        const auto nextSequence = value.source.latestPose ? value.source.latestPose->sequence : 0;
        auto nextReference = juce::Point<double> (0.5, 0.5);
        const auto hasImageReference = value.hasReferencePose && value.referenceSample && value.referenceSample->cameraPose
            && std::isfinite (value.referenceSample->cameraPose->imageCentreX)
            && std::isfinite (value.referenceSample->cameraPose->imageCentreY);
        if (hasImageReference)
            nextReference = { value.referenceSample->cameraPose->imageCentreX, value.referenceSample->cameraPose->imageCentreY };
        const auto nextMessage = ! webcam ? juce::String::fromUTF8("웹캠을 연결하면 얼굴 특징점이 표시됩니다.")
            : ! nextFresh ? stateText (value.state) + juce::String::fromUTF8(" · 얼굴 특징점 대기 중")
            : ! value.source.webcamFrame ? juce::String (juce::String::fromUTF8("최신 자세를 받았지만 얼굴 특징점 영상은 없습니다."))
            : juce::String::fromUTF8("얼굴 ") + juce::String (value.source.webcamFrame->faceId)
                + juce::String::fromUTF8(" · ") + juce::String (value.source.webcamFrame->cameraWidth, 0) + " x "
                + juce::String (value.source.webcamFrame->cameraHeight, 0)
                + juce::String::fromUTF8(" · 얼굴 특징점 66개");
        const auto nextSourceIdentity = head_tracking::headTrackingSourceIdentity (value)
            + ";pid=" + (value.source.processId ? juce::String (*value.source.processId) : juce::String ("none"));
        if (nextSourceIdentity == sourceIdentity && nextSequence == sequence && message == nextMessage
            && mirror == mirrorView && referenceCentre == nextReference && centred == hasImageReference
            && usable == (nextFresh && webcam && value.source.webcamFrame.has_value()))
            return;
        sequence = nextSequence; sourceIdentity = nextSourceIdentity;
        mirror = mirrorView; referenceCentre = nextReference; centred = hasImageReference;
        message = nextMessage;
        frame = value.source.webcamFrame;
        usable = nextFresh && webcam && frame.has_value() && frame->got3D
            && std::isfinite (frame->cameraWidth) && std::isfinite (frame->cameraHeight)
            && frame->cameraWidth > 0.0f && frame->cameraHeight > 0.0f;
        if (usable)
            for (const auto& point : frame->imageLandmarks)
                usable = usable && std::isfinite (point[0]) && std::isfinite (point[1]);
        if (nextFresh && webcam && frame && ! usable)
            message = juce::String::fromUTF8("얼굴 특징점 좌표가 유효하지 않아 투영도를 숨깁니다.");
        rebuildPaths();
        repaint();
    }

    void setProjectionWidth (int width)
    {
        if (projectionWidth == width) return;
        projectionWidth = width; rebuildPaths(); repaint();
    }
    void resized() override { rebuildPaths(); }

    void paint (juce::Graphics& g) override
    {
        ui::paintCard (g, getLocalBounds(), 16.0f);
        g.setColour (ui::textColour());
        g.setFont (juce::FontOptions (18.0f, juce::Font::bold));
        xtc::ui::drawText (g, mirror ? juce::String::fromUTF8("얼굴 특징점 · 거울 보기") : juce::String::fromUTF8("얼굴 특징점 · 카메라 보기"), getLocalBounds().reduced (16).removeFromTop (24), juce::Justification::centredLeft);
        auto canvas = getLocalBounds().reduced (16).withTrimmedTop (34).withTrimmedBottom (72);
        ui::paintRoundedPanel (g, canvas, ui::controlBackgroundColour(), ui::textColour().withAlpha (0.12f), 10.0f);
        {
            juce::Graphics::ScopedSaveState savedState (g);
            g.reduceClipRegion (canvas.reduced (2));
            if (usable)
            {
                g.setColour (ui::accentColour());
                g.strokePath (lines, juce::PathStrokeType (1.5f));
                g.setColour (ui::accentColour().withAlpha (0.7f));
                g.fillPath (dots);
            }
            else
            {
                g.setColour (ui::textColour().withAlpha (0.5f));
                g.setFont (juce::FontOptions (18.0f));
                xtc::ui::drawText (g, juce::String::fromUTF8("실시간 얼굴 특징점 없음"), canvas, juce::Justification::centred);
            }
        }
        g.setColour (usable ? ui::textColour().withAlpha (0.78f) : juce::Colour (warningColour));
        g.setFont (juce::FontOptions (16.0f));
        xtc::ui::drawFittedText (g, message + (centred ? juce::String::fromUTF8("\n저장된 청취 기준을 중심으로 표시합니다. 원래 배율이므로 가장자리가 잘릴 수 있습니다.")
                                            : juce::String::fromUTF8("\n중앙 맞추기로 표시 중심을 정하세요. 원래 배율이므로 가장자리가 잘릴 수 있습니다.")),
                          getLocalBounds().reduced (16).removeFromBottom (64), juce::Justification::topLeft, 4);
    }

private:
    void rebuildPaths()
    {
        lines.clear(); dots.clear();
        if (! usable || getWidth() <= 0 || getHeight() <= 0) return;
        auto canvas = getLocalBounds().reduced (24).withTrimmedTop (34).withTrimmedBottom (72).toFloat();
        // Keep the former full-width, 888 px panel's projection size. The
        // compact viewport crops it instead of shrinking the face.
        const auto scale = juce::jmin ((float) juce::jmax (0, projectionWidth - 48) / frame->cameraWidth,
                                      (888.0f - 48.0f - 34.0f - 72.0f) / frame->cameraHeight);
        if (! std::isfinite (scale) || scale <= 0.0f)
        {
            usable = false;
            message = juce::String::fromUTF8("얼굴 특징점 좌표가 유효하지 않아 투영도를 숨깁니다.");
            return;
        }
        const auto origin = canvas.getCentre();
        std::array<juce::Point<float>, head_tracking::OpenSeeFacePacketParser::faceLandmarkCount> projected;
        for (size_t i = 0; i < projected.size(); ++i)
        {
            const auto& raw = frame->imageLandmarks[i];
            projected[i] = origin + juce::Point<float> (
                (raw[0] - (float) referenceCentre.x * frame->cameraWidth) * scale * (mirror ? -1.0f : 1.0f),
                (raw[1] - (float) referenceCentre.y * frame->cameraHeight) * scale);
            // Reject overflowing or extreme projections before passing geometry to JUCE.
            if (! std::isfinite (projected[i].x) || ! std::isfinite (projected[i].y)
                || std::abs (projected[i].x) > 1.0e6f || std::abs (projected[i].y) > 1.0e6f)
            {
                usable = false;
                message = juce::String::fromUTF8("얼굴 특징점 좌표가 유효하지 않아 투영도를 숨깁니다.");
                return;
            }
        }
        for (const auto& point : projected)
            dots.addEllipse (point.x - 1.7f, point.y - 1.7f, 3.4f, 3.4f);
        const auto connect = [&] (int first, int last, bool closed)
        {
            lines.startNewSubPath (projected[(size_t) first]);
            for (int i = first + 1; i <= last; ++i) lines.lineTo (projected[(size_t) i]);
            if (closed) lines.closeSubPath();
        };
        connect (0, 16, false); connect (17, 21, false); connect (22, 26, false);
        connect (27, 30, false); connect (31, 35, false);
        connect (36, 41, true); connect (42, 47, true);
        // OpenSeeFace uses a 66-point face topology, then two optional pupils.
        connect (48, 57, true); connect (58, 65, true);
    }
    std::optional<head_tracking::OpenSeeFaceFrame> frame;
    std::uint64_t sequence = 0;
    int projectionWidth = 0;
    bool mirror = true, centred = false;
    juce::Point<double> referenceCentre { 0.5, 0.5 };
    juce::String sourceIdentity;
    bool usable = false;
    juce::String message { juce::String::fromUTF8("입력이 꺼져 얼굴 특징점을 숨깁니다.") };
    juce::Path lines, dots;
};

class HeadTrackingMonitorComponent::OrientationView final : public juce::Component
{
public:
    OrientationView()
    {
        setComponentID ("head-tracking-monitor-orientation");
        absoluteLabel.setComponentID ("head-tracking-monitor-absolute-pose");
        relativeLabel.setComponentID ("head-tracking-monitor-relative-pose");

        basisLabel.setComponentID ("head-tracking-monitor-orientation-basis");
        for (auto* label : { &absoluteLabel, &relativeLabel, &basisLabel })
        {
            styleLabel (*label, 16.0f);
            addAndMakeVisible (*label);
        }
        for (auto* label : { &basisLabel })
            label->setJustificationType (juce::Justification::topLeft);
        absoluteLabel.setTooltip (juce::String::fromUTF8("추적기의 절대 좌우 회전(Y), 상하 회전(P), 기울기(R). 단위는 도입니다."));
        relativeLabel.setTooltip (juce::String::fromUTF8("청취 기준 대비 좌우 회전(Y), 상하 회전(P), 기울기(R). 단위는 도입니다."));

    }

    void setSnapshot (const head_tracking::HeadTrackingRuntimeSnapshot& value, bool mirrorView, double earSpacingCm)
    {
        const auto fresh = freshPose (value);
        const auto nextEarSpacing = std::isfinite (earSpacingCm) ? juce::jlimit (10.0, 25.0, earSpacingCm) : 17.5;
        const auto prefix = fresh ? juce::String() : juce::String ("Last ");
        absoluteLabel.setText (value.source.latestPose
            ? prefix + juce::String::fromUTF8("원본 절대 각도: ") + angles (value.source.latestPose->pose)
            : juce::String::fromUTF8("절대 각도: 받은 자세 없음"), juce::dontSendNotification);
        relativeLabel.setText (value.relativePose
            ? prefix + juce::String::fromUTF8("원본 상대 각도: ") + angles (*value.relativePose)
            : juce::String::fromUTF8("상대 각도: 중앙 맞추기로 기준을 설정하세요"), juce::dontSendNotification);
        // The service owns the only listening reference. Never zero or align a
        // separate display reference on Recenter/Restore.
        const auto next = displayAngles (value.relativePose ? *value.relativePose
                         : value.source.latestPose ? value.source.latestPose->pose : head_tracking::Pose6D {}, mirrorView);
        const auto nextUsable = fresh && head_tracking::isFinite (next);
        const auto nextCaption = ! nextUsable ? juce::String::fromUTF8("트래커를 연결하면 방향이 표시됩니다")
            : value.relativePose ? juce::String (juce::String::fromUTF8("청취 기준에 대한 상대 방향"))
                                 : juce::String (juce::String::fromUTF8("추적기 절대 자세 · 기준 미설정"));
        basisLabel.setText ((mirrorView ? juce::String (juce::String::fromUTF8("거울 보기")) : juce::String (juce::String::fromUTF8("카메라 보기")))
            + juce::String::fromUTF8(" · 좌우 / 상하 회전 / 기울기\n머리 너비 ") + juce::String (nextEarSpacing, 1) + juce::String::fromUTF8(" cm · 개략도"), juce::dontSendNotification);
        if (usable != nextUsable || next.yawDegrees != pose.yawDegrees || next.pitchDegrees != pose.pitchDegrees
            || next.rollDegrees != pose.rollDegrees || caption != nextCaption || nextEarSpacing != earSpacing)
        {
            usable = nextUsable; pose = next; caption = nextCaption; earSpacing = nextEarSpacing;
            rebuildPaths(); repaint();
        }
    }

    void resized() override
    {
        auto area = getLocalBounds().reduced (16);
        area.removeFromTop (28);
        basisLabel.setBounds (area.removeFromTop (36));
        auto readings = area.removeFromBottom (48);
        absoluteLabel.setBounds (readings.removeFromTop (24));
        relativeLabel.setBounds (readings);
        faceCanvas = area;
        rebuildPaths();
    }

    void paint (juce::Graphics& g) override
    {
        ui::paintCard (g, getLocalBounds(), 16.0f);
        g.setColour (ui::textColour());
        g.setFont (juce::FontOptions (18.0f, juce::Font::bold));
        xtc::ui::drawText (g, juce::String::fromUTF8("머리 회전"), getLocalBounds().reduced (16).removeFromTop (24), juce::Justification::centredLeft);
        ui::paintRoundedPanel (g, faceCanvas, ui::controlBackgroundColour(),
                               ui::textColour().withAlpha (0.12f), 10.0f);
        juce::Graphics::ScopedSaveState savedState (g);
        g.reduceClipRegion (faceCanvas.reduced (2));
        if (usable)
        {
            g.setColour (ui::accentColour().withAlpha (0.08f));
            g.fillPath (headOutline);
            g.setColour (ui::textColour().withAlpha (0.7f));
            g.strokePath (headOutline, juce::PathStrokeType (2.2f));
            g.setColour (ui::accentColour());
            g.strokePath (features, juce::PathStrokeType (2.3f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
            g.fillPath (pupils);
            g.setColour (ui::textColour().withAlpha (0.35f));
            g.strokePath (ears, juce::PathStrokeType (1.8f));
        }
        else
        {
            g.setColour (ui::textColour().withAlpha (0.5f));
            g.setFont (juce::FontOptions (18.0f));
            xtc::ui::drawFittedText (g, juce::String::fromUTF8("현재 머리 방향 없음"), faceCanvas.withTrimmedBottom (40),
                              juce::Justification::centred, 2);
        }
        g.setColour (usable ? ui::textColour().withAlpha (0.76f) : juce::Colour (warningColour));
        g.setFont (juce::FontOptions (16.0f));
        xtc::ui::drawFittedText (g, caption, faceCanvas.reduced (8).removeFromBottom (34), juce::Justification::centred, 2);
    }

private:
    void rebuildPaths()
    {
        headOutline.clear(); features.clear(); pupils.clear(); ears.clear();
        if (! usable || faceCanvas.isEmpty()) return;
        const auto canvas = faceCanvas.reduced (8).withTrimmedBottom (32).toFloat();
        const auto radius = juce::jmin (canvas.getWidth() * 0.45f, canvas.getHeight() * 0.44f);
        if (! std::isfinite (radius) || radius <= 0.0f) return;
        const auto centre = canvas.getCentre();
        const auto yaw = juce::degreesToRadians (pose.yawDegrees);
        const auto pitch = juce::degreesToRadians (pose.pitchDegrees);
        const auto roll = juce::degreesToRadians (pose.rollDegrees);
        const auto rotate = [&] (double x, double y, double z)
        {
            const auto x1 = x * std::cos (yaw) + z * std::sin (yaw);
            const auto z1 = -x * std::sin (yaw) + z * std::cos (yaw);
            const auto y2 = y * std::cos (pitch) - z1 * std::sin (pitch);
            const auto z2 = y * std::sin (pitch) + z1 * std::cos (pitch);
            return std::array<double, 3> { x1 * std::cos (roll) - y2 * std::sin (roll),
                                           x1 * std::sin (roll) + y2 * std::cos (roll), z2 };
        };
        const auto project = [&] (const std::array<double, 3>& p)
        {
            // Orthographic frontal view: no oblique camera/depth offsets.
            return centre + juce::Point<float> ((float) p[0] * radius, (float) -p[1] * radius);
        };
        const auto widthRatio = earSpacing / 17.5;
        const double headX = 0.72 * widthRatio, headY = 1.0, headZ = 0.68;
        const auto xAxis = rotate (headX, 0.0, 0.0);
        const auto yAxis = rotate (0.0, headY, 0.0);
        const auto zAxis = rotate (0.0, 0.0, headZ);
        const auto xx = xAxis[0] * xAxis[0] + yAxis[0] * yAxis[0] + zAxis[0] * zAxis[0];
        const auto xy = xAxis[0] * xAxis[1] + yAxis[0] * yAxis[1] + zAxis[0] * zAxis[1];
        const auto yy = xAxis[1] * xAxis[1] + yAxis[1] * yAxis[1] + zAxis[1] * zAxis[1];
        // The visible ellipsoid outline remains well-formed at side/rear poses.
        for (int i = 0; i <= 72; ++i)
        {
            const auto a = juce::MathConstants<double>::twoPi * (double) i / 72.0;
            const auto ux = std::cos (a), uy = std::sin (a);
            const auto length = std::sqrt (xx * ux * ux + 2.0 * xy * ux * uy + yy * uy * uy);
            const auto point = project ({ (xx * ux + xy * uy) / length,
                                           (xy * ux + yy * uy) / length, 0.0 });
            if (i == 0) headOutline.startNewSubPath (point); else headOutline.lineTo (point);
        }
        headOutline.closeSubPath();

        const auto facePoint = [&] (double x, double y, double noseDepth = 0.0)
        {
            x *= widthRatio;
            const auto z = headZ * std::sqrt (juce::jmax (0.0, 1.0 - (x * x) / (headX * headX) - y * y));
            const auto normal = rotate (x / (headX * headX), y, z / (headZ * headZ));
            return std::pair { project (rotate (x, y, z + noseDepth)), normal[2] > 0.0 };
        };
        const auto featureCurve = [&] (juce::Path& path, auto coordinate, int segments, bool close)
        {
            bool started = false;
            for (int i = 0; i <= segments; ++i)
            {
                const auto p = coordinate ((double) i / (double) segments);
                const auto point = facePoint (p[0], p[1], p[2]);
                if (! point.second) { started = false; continue; }
                if (! started) { path.startNewSubPath (point.first); started = true; }
                else path.lineTo (point.first);
            }
            if (close && started) path.closeSubPath();
        };
        for (double sign : { -1.0, 1.0 })
        {
            featureCurve (features, [sign] (double t)
            {
                const auto a = juce::MathConstants<double>::twoPi * t;
                return std::array<double, 3> { sign * 0.28 + 0.14 * std::cos (a), 0.24 + 0.065 * std::sin (a), 0.0 };
            }, 20, true);
            const auto pupil = facePoint (sign * 0.28, 0.24);
            if (pupil.second) pupils.addEllipse (pupil.first.x - 2.8f, pupil.first.y - 2.8f, 5.6f, 5.6f);
            featureCurve (features, [sign] (double t)
            {
                return std::array<double, 3> { sign * 0.28 + (t - 0.5) * 0.30, 0.39 + 0.035 * std::sin (t * juce::MathConstants<double>::pi), 0.0 };
            }, 12, false);
            const auto ear = project (rotate (sign * 0.74 * widthRatio, -0.02, 0.0));
            const auto earOffset = rotate (0.0, 0.15, 0.0);
            ears.startNewSubPath (ear + juce::Point<float> ((float) earOffset[0] * radius, (float) -earOffset[1] * radius));
            ears.lineTo (ear - juce::Point<float> ((float) earOffset[0] * radius, (float) -earOffset[1] * radius));
        }
        featureCurve (features, [] (double t)
        {
            return std::array<double, 3> { 0.0, 0.15 - 0.28 * t, 0.12 * t };
        }, 12, false);
        featureCurve (features, [] (double t)
        {
            return std::array<double, 3> { (t - 0.5) * 0.16, -0.13 - 0.025 * std::sin (t * juce::MathConstants<double>::pi), 0.08 };
        }, 12, false);
        featureCurve (features, [] (double t)
        {
            return std::array<double, 3> { (t - 0.5) * 0.40, -0.39 - 0.025 * std::sin (t * juce::MathConstants<double>::pi), 0.0 };
        }, 18, false);
    }

    juce::Label absoluteLabel, relativeLabel, basisLabel;
    head_tracking::Pose6D pose;
    bool usable = false;
    double earSpacing = 17.5;
    juce::String caption { juce::String::fromUTF8("입력 꺼짐 · 방향 숨김") };
    juce::Rectangle<int> faceCanvas;
    juce::Path headOutline, features, pupils, ears;
};
class HeadTrackingMonitorComponent::PositionView final : public juce::Component
{
public:
    PositionView()
    {
        setComponentID ("head-tracking-monitor-position");
        reading.setComponentID ("head-tracking-monitor-position-reading");
        detail.setComponentID ("head-tracking-monitor-position-detail");
        scaleLabel.setComponentID ("head-tracking-monitor-position-scale");
        scaleLabel.setText (juce::String::fromUTF8("고정 범위: -20~+20 cm · 눈금 10 cm"), juce::dontSendNotification);
        for (auto* label : { &reading, &detail, &scaleLabel })
        {
            styleLabel (*label, 16.0f); addAndMakeVisible (*label);
            label->setJustificationType (juce::Justification::topLeft);
        }
    }
    void setSnapshot (const head_tracking::HeadTrackingRuntimeSnapshot& snapshot,
                      const shared_dummy_head::TrackingSettings& settings)
    {
        const auto next = head_tracking::estimateTrackingPosition (snapshot, settings);
        const auto nextEarSpacing = std::isfinite (settings.earSpacingCm)
            ? juce::jlimit (10.0, 25.0, settings.earSpacingCm) : 17.5;
        const auto nextText = next.available
            ? "X " + juce::String (next.xCm, 1) + "   Y " + juce::String (next.yCm, 1)
                + "   Z " + juce::String (next.zCm, 1) + " cm"
            : juce::String::fromUTF8 ("위치 정보 없음");
        reading.setText (nextText, juce::dontSendNotification);
        detail.setText (trackingDisplayText (next.detail) + juce::String::fromUTF8("\n머리 모양은 귀 검출 결과가 아닌 개략도입니다."), juce::dontSendNotification);
        if (next.available != value.available || next.estimated != value.estimated
            || next.xCm != value.xCm || next.yCm != value.yCm || next.zCm != value.zCm
            || mirror != settings.mirrorTrackingView || earSpacing != nextEarSpacing)
        {
            value = next; mirror = settings.mirrorTrackingView; earSpacing = nextEarSpacing;
            rebuildHeads(); repaint();
        }
    }
    void resized() override
    {
        auto area = getLocalBounds().reduced (16);
        area.removeFromTop (28);
        reading.setBounds (area.removeFromTop (24));
        detail.setBounds (area.removeFromBottom (42));
        scaleLabel.setBounds (area.removeFromBottom (24));
        canvas = area.withTrimmedBottom (6);
        rebuildGrid(); rebuildHeads();
    }
    void paint (juce::Graphics& g) override
    {
        ui::paintCard (g, getLocalBounds(), 16.0f);
        g.setColour (ui::textColour()); g.setFont (juce::FontOptions (18.0f, juce::Font::bold));
        xtc::ui::drawText (g, juce::String::fromUTF8("머리 위치 · XYZ"), getLocalBounds().reduced (16).removeFromTop (24), juce::Justification::centredLeft);
        ui::paintRoundedPanel (g, canvas, ui::controlBackgroundColour(), ui::textColour().withAlpha (0.12f), 10.0f);
        juce::Graphics::ScopedSaveState savedState (g);
        g.reduceClipRegion (canvas.reduced (2));
        g.setColour (ui::textColour().withAlpha (0.12f)); g.strokePath (grid, juce::PathStrokeType (1.0f));
        g.setColour (ui::textColour().withAlpha (0.45f)); g.strokePath (axes, juce::PathStrokeType (1.0f));
        g.setColour (ui::textColour().withAlpha (0.8f)); g.setFont (juce::FontOptions (15.f));
        for (const auto& tick : tickLabels) xtc::ui::drawText (g, tick.text, tick.bounds, juce::Justification::centred);
        g.setFont (juce::FontOptions (16.0f));
        xtc::ui::drawText (g, mirror ? juce::String::fromUTF8("정면 XY · 거울") : juce::String::fromUTF8("정면 XY | 카메라"), frontPanel.withHeight (20), juce::Justification::centred);
        xtc::ui::drawText (g, juce::String::fromUTF8("측면 ZY · +Z는 카메라 방향"), sidePanel.withHeight (20), juce::Justification::centred);
        if (value.available)
        {
            const std::array<juce::Rectangle<int>, 2> plots { frontPlot, sidePlot };
            for (size_t i = 0; i < plots.size(); ++i)
            {
                juce::Graphics::ScopedSaveState plotClip (g); g.reduceClipRegion (plots[i].expanded (1));
                g.setColour (ui::accentColour().withAlpha (0.16f)); g.fillPath (bodies[i].outline);
                g.setColour (ui::accentColour()); g.strokePath (bodies[i].outline, juce::PathStrokeType (1.8f));
                g.strokePath (bodies[i].features, juce::PathStrokeType (1.5f));
                g.fillPath (bodies[i].centre);
            }
        }
    }
private:
    struct TickLabel { juce::String text; juce::Rectangle<int> bounds; };
    void rebuildGrid()
    {
        grid.clear(); axes.clear(); tickLabels.clear();
        auto area = canvas.reduced (6);
        frontPanel = area.removeFromLeft ((area.getWidth() - 12) / 2);
        area.removeFromLeft (12);
        sidePanel = area;
        const auto preparePlot = [&] (juce::Rectangle<int> panel, bool front)
        {
            auto room = panel.withTrimmedTop (42).withTrimmedLeft (26).withTrimmedRight (12).withTrimmedBottom (28);
            const auto size = juce::jmax (1, juce::jmin (room.getWidth(), room.getHeight()));
            auto plot = juce::Rectangle<int> (size, size).withCentre (room.getCentre());
            for (int step = -2; step <= 2; ++step)
            {
                const auto fraction = (float) (step + 2) * 0.25f;
                const auto x = (float) plot.getX() + fraction * (float) plot.getWidth();
                const auto y = (float) plot.getBottom() - fraction * (float) plot.getHeight();
                auto& path = step == 0 ? axes : grid;
                path.startNewSubPath (x, (float) plot.getY()); path.lineTo (x, (float) plot.getBottom());
                path.startNewSubPath ((float) plot.getX(), y); path.lineTo ((float) plot.getRight(), y);
                axes.startNewSubPath (x, (float) plot.getBottom()); axes.lineTo (x, (float) plot.getBottom() + 3.0f);
                axes.startNewSubPath ((float) plot.getX() - 3.0f, y); axes.lineTo ((float) plot.getX(), y);
                const auto horizontal = step * 10 * (front && ! mirror ? -1 : 1);
                if (size < 105 && std::abs (step) == 1) continue;
                tickLabels.push_back ({ juce::String (horizontal), { juce::roundToInt (x) - 15, plot.getBottom() + 3, 30, 14 } });
                tickLabels.push_back ({ juce::String (step * 10), { plot.getX() - 27, juce::roundToInt (y) - 7, 24, 14 } });
            }
            tickLabels.push_back ({ front ? "X (cm)" : "Z (cm)", { plot.getCentreX() - 25, plot.getBottom() + 17, 50, 14 } });
            tickLabels.push_back ({ "Y (cm)", { plot.getX() - 25, plot.getY() - 18, 42, 14 } });
            return plot;
        };
        frontPlot = preparePlot (frontPanel, true); sidePlot = preparePlot (sidePanel, false);
    }
    void rebuildHeads()
    {
        for (auto& body : bodies) { body.outline.clear(); body.features.clear(); body.centre.clear(); }
        // Mirror changes axis labels as well as the displayed horizontal position.
        if (gridMirror != mirror) { gridMirror = mirror; rebuildGrid(); }
        if (! value.available) return;
        const auto addHead = [&] (juce::Rectangle<int> plot, bool frontal)
        {
            if (plot.isEmpty()) return;
            auto& body = bodies[frontal ? 0 : 1];
            auto& heads = body.outline; auto& features = body.features; auto& centres = body.centre;
            const auto scale = (float) plot.getWidth() / 40.0f;
            const auto centre = plot.toFloat().getCentre() + juce::Point<float> (
                (float) (frontal ? value.xCm * (mirror ? 1.0 : -1.0) : value.zCm) * scale,
                (float) -value.yCm * scale);
            const auto w = (float) earSpacing * scale;
            const auto h = 24.0f * scale;
            const auto p = [&] (float x, float y) { return centre + juce::Point<float> (x * w, y * h); };
            if (frontal)
            {
                heads.addEllipse (centre.x - w * 0.42f, centre.y - h * 0.5f, w * 0.84f, h);
                for (float sign : { -1.0f, 1.0f })
                {
                    heads.addEllipse (centre.x + sign * w * 0.455f - w * 0.045f, centre.y - h * 0.09f, w * 0.09f, h * 0.18f);
                    features.startNewSubPath (p (sign * 0.19f - 0.065f, -0.13f)); features.lineTo (p (sign * 0.19f + 0.065f, -0.13f));
                }
                features.startNewSubPath (p (0.0f, -0.06f)); features.lineTo (p (-0.045f, 0.12f)); features.lineTo (p (0.06f, 0.12f));
                features.startNewSubPath (p (-0.14f, 0.27f)); features.quadraticTo (p (0.0f, 0.31f), p (0.14f, 0.27f));
            }
            else
            {
                // A profile with forehead, projecting nose, lips and chin is
                // deliberately distinct from the frontal head/paired ears.
                heads.startNewSubPath (p (-0.12f, -0.5f));
                heads.cubicTo (p (-0.62f, -0.5f), p (-0.58f, 0.36f), p (-0.2f, 0.46f));
                heads.quadraticTo (p (0.23f, 0.58f), p (0.31f, 0.28f));
                heads.lineTo (p (0.26f, 0.17f)); heads.lineTo (p (0.38f, 0.13f));
                heads.lineTo (p (0.31f, 0.05f)); heads.lineTo (p (0.51f, 0.015f));
                heads.lineTo (p (0.32f, -0.15f));
                heads.cubicTo (p (0.35f, -0.42f), p (0.13f, -0.5f), p (-0.12f, -0.5f)); heads.closeSubPath();
                features.addEllipse (centre.x - w * 0.15f, centre.y - h * 0.085f, w * 0.12f, h * 0.16f);
                features.startNewSubPath (p (0.15f, -0.13f)); features.lineTo (p (0.27f, -0.13f));
            }
            centres.addEllipse (centre.x - 2.5f, centre.y - 2.5f, 5.0f, 5.0f);
        };
        addHead (frontPlot, true); addHead (sidePlot, false);
    }
    juce::Label reading, detail, scaleLabel;
    head_tracking::TrackingPositionEstimate value;
    bool mirror = true, gridMirror = true;
    double earSpacing = 17.5;
    juce::Rectangle<int> canvas, frontPanel, sidePanel, frontPlot, sidePlot;
    struct HeadPaths { juce::Path outline, features, centre; };
    std::array<HeadPaths, 2> bodies;
    juce::Path grid, axes;
    std::vector<TickLabel> tickLabels;
};

class HeadTrackingMonitorComponent::CellView final : public juce::Component
{
public:
    CellView() { setComponentID ("head-tracking-monitor-cells"); }
    void setState (const HeadTrackingMonitorProcessingState& next)
    {
        if (audible == next.audibleCell && pending == next.pendingCell && enabled == next.trackingMode
            && stale == next.bankStale && ready == next.filtersReady && bypassed == next.bypassed&&rotational==next.continuousRotation&&poseAdaptive==next.poseAdaptiveXtc) return;
        audible = next.audibleCell; pending = next.pendingCell; enabled = next.trackingMode;
        stale = next.bankStale; ready = next.filtersReady; bypassed = next.bypassed;rotational=next.continuousRotation;poseAdaptive=next.poseAdaptiveXtc; repaint();
    }
    void paint (juce::Graphics& g) override
    {
        auto area = getLocalBounds().toFloat();
        if(rotational)
        {
            g.setColour(ui::controlBackgroundColour());g.fillRoundedRectangle(area.reduced(1),9);
            g.setColour(ui::textColour());g.setFont(juce::FontOptions(16.f,juce::Font::bold));
            xtc::ui::drawFittedText(g,poseAdaptive?juce::String::fromUTF8("현재 자세 BRIR + XTC\n회전과 추정 머리 중심 이동"):juce::String::fromUTF8("연속 머리 회전\n반사음과 잔향은 가상 공간에 유지"),getLocalBounds().reduced(8),juce::Justification::centred,2);return;
        }
        constexpr float gap = 8.0f;
        const auto width = (area.getWidth() - gap * 4.0f) / 5.0f;
        const std::array<juce::String, 5> names { "-1", "-0.5", juce::String::fromUTF8("중앙"), "+0.5", "+1" };
        for (int i = 0; i < 5; ++i)
        {
            auto cell = area.removeFromLeft (width); area.removeFromLeft (gap);
            const auto active = enabled && ready && i == audible;
            const auto waiting = enabled && i == pending;
            g.setColour (active ? ui::selectionColour().withAlpha (stale || bypassed ? 0.45f : 1.0f) : ui::controlBackgroundColour());
            g.fillRoundedRectangle (cell.reduced (1.0f), 9.0f);
            g.setColour (waiting ? juce::Colour (warningColour) : ui::textColour().withAlpha (0.16f));
            g.drawRoundedRectangle (cell.reduced (1.0f), 9.0f, waiting ? 2.5f : 1.0f);
            g.setColour (active ? juce::Colours::white : ui::textColour().withAlpha (enabled ? 1.0f : 0.4f));
            g.setFont (juce::FontOptions (16.0f, juce::Font::bold));
            xtc::ui::drawText (g, names[(size_t) i], cell.removeFromTop (cell.getHeight() * 0.5f), juce::Justification::centred);
            g.setFont (juce::FontOptions (15.f));
            xtc::ui::drawText (g, active ? juce::String::fromUTF8("적용됨") : waiting ? juce::String::fromUTF8("대기 중") : "", cell, juce::Justification::centred);
        }
    }
private:
    int audible = -1, pending = -1;
    bool enabled = false, stale = false, ready = false, bypassed = true,rotational=false,poseAdaptive=false;
};

class HeadTrackingMonitorComponent::RestartJob final : public juce::ThreadPoolJob
{
public:
    RestartJob (juce::Component::SafePointer<HeadTrackingMonitorComponent> ownerToUse,
                head_tracking::HeadTrackingService& serviceToUse, int generationToUse,
                head_tracking::HeadTrackingConfigRequestToken tokenToUse)
        : juce::ThreadPoolJob ("head-tracking-input-restart"), owner (ownerToUse), service (serviceToUse),
          generation (generationToUse), token (tokenToUse) {}
    JobStatus runJob() override
    {
        if (shouldExit()) return jobHasFinished;
        auto result = service.restartInputRequest (token);
        if (shouldExit()) return jobHasFinished;
        juce::MessageManager::callAsync ([safeOwner = owner, generation = generation, result = std::move (result)] () mutable
        {
            if (safeOwner != nullptr) safeOwner->finishRestart (generation, std::move (result));
        });
        return jobHasFinished;
    }
private:
    juce::Component::SafePointer<HeadTrackingMonitorComponent> owner;
    head_tracking::HeadTrackingService& service;
    int generation;
    head_tracking::HeadTrackingConfigRequestToken token;
};
HeadTrackingMonitorComponent::HeadTrackingMonitorComponent (
    head_tracking::HeadTrackingService& serviceToUse,
    std::function<HeadTrackingMonitorProcessingState()> provider,
    std::function<void()> openGeometry)
    : service (serviceToUse), processingProvider (std::move (provider)), openGeometryCallback (std::move (openGeometry)),
      landmarks (std::make_unique<LandmarkView>()), orientation (std::make_unique<OrientationView>()),
      position (std::make_unique<PositionView>()), cells (std::make_unique<CellView>())
{
    setComponentID ("head-tracking-monitor");
    title.setText (juce::String::fromUTF8("머리 추적"), juce::dontSendNotification);
    inputTitle.setText (juce::String::fromUTF8("입력 상태"), juce::dontSendNotification);
    alignmentTitle.setText (juce::String::fromUTF8("청취 기준"), juce::dontSendNotification);
    processingTitle.setText (juce::String::fromUTF8("공간 처리"), juce::dontSendNotification);
    restartButton.setButtonText (juce::String::fromUTF8("입력 다시 시작"));
    recenterButton.setButtonText (juce::String::fromUTF8("중앙 맞추기"));
    restoreButton.setButtonText (juce::String::fromUTF8("이전 기준 복원"));
    clearButton.setButtonText (juce::String::fromUTF8("기준 지우기"));
    geometryButton.setButtonText (juce::String::fromUTF8("청취자 설정 · 보정"));

    description.setText (juce::String::fromUTF8("받은 추적 결과와 실제 적용된 필터를 확인하고 청취 기준을 맞추세요. 장치는 환경 설정 > 머리 추적 입력에서 선택합니다."), juce::dontSendNotification);
    alignmentInstructions.setText (juce::String::fromUTF8("청취 위치에서 정면을 보고 중앙 맞추기를 누르세요. 복원은 이전 기준을 불러옵니다."), juce::dontSendNotification);
    for (auto* label : { &title, &description, &inputTitle, &inputState, &sourceLabel, &lifecycleLabel,
                         &rateLabel, &qualityLabel, &inputMessage, &alignmentTitle, &alignmentInstructions,
                         &referenceLabel, &actionMessage, &processingTitle, &modeLabel, &filterLabel,
                         &processingDetail, &headroomDetail, &coordinateLabel })
    {
        styleLabel (*label); addAndMakeVisible (*label);
    }
    title.setTooltip(description.getText());
    description.setVisible(false);
    styleLabel (title, 28.0f, true);
    styleLabel (inputState, 20.0f, true);
    styleLabel (modeLabel, 20.0f, true);
    for (auto* label : { &inputTitle, &alignmentTitle, &processingTitle }) styleLabel (*label, 16.0f, true);
    for (auto* label : { &description, &alignmentInstructions, &processingDetail, &headroomDetail, &actionMessage, &inputMessage })
        label->setJustificationType (juce::Justification::topLeft);
    styleLabel (qualityLabel, 16.0f);
    styleLabel (headroomDetail, 16.0f);
    headroomDetail.setJustificationType (juce::Justification::topLeft);
    styleLabel (referenceLabel, 16.0f);
    referenceLabel.setJustificationType (juce::Justification::topLeft);
    styleLabel (actionMessage, 16.0f);
    actionMessage.setJustificationType (juce::Justification::topLeft);
    inputState.setComponentID ("head-tracking-monitor-input-state");
    sourceLabel.setComponentID ("head-tracking-monitor-source");
    lifecycleLabel.setComponentID ("head-tracking-monitor-lifecycle");
    rateLabel.setComponentID ("head-tracking-monitor-received-rate");
    qualityLabel.setComponentID ("head-tracking-monitor-raw-quality");
    inputMessage.setComponentID ("head-tracking-monitor-input-message");
    referenceLabel.setComponentID ("head-tracking-monitor-reference");
    actionMessage.setComponentID ("head-tracking-monitor-action-message");
    modeLabel.setComponentID ("head-tracking-monitor-mode");
    filterLabel.setComponentID ("head-tracking-monitor-filter-state");
    processingDetail.setComponentID ("head-tracking-monitor-processing-detail");
    coordinateLabel.setComponentID ("head-tracking-monitor-model-coordinate");
    headroomDetail.setComponentID ("head-tracking-monitor-headroom-detail");
    const std::array<const char*, 5> ids { "restart", "recenter", "restore-centre", "clear-centre", "geometry" };
    const std::array<juce::TextButton*, 5> buttons { &restartButton, &recenterButton, &restoreButton, &clearButton, &geometryButton };
    for (size_t i = 0; i < buttons.size(); ++i)
    {
        buttons[i]->setComponentID (juce::String ("head-tracking-monitor-") + ids[i]);
        addAndMakeVisible (*buttons[i]); ui::styleSecondaryButton (*buttons[i]);
    }
    ui::styleDangerButton (clearButton);
    addAndMakeVisible (*landmarks); addAndMakeVisible (*orientation); addAndMakeVisible (*position); addAndMakeVisible (*cells);
    addAndMakeVisible(sourceChoice);
    sourceChoice.setComponentID("tracking.source");
    sourceChoice.addItem("OpenTrack",1);sourceChoice.addItem(juce::String::fromUTF8("웹캠"),2);
    sourceChoice.setTitle(juce::String::fromUTF8("머리 추적 소스"));
    sourceChoice.setScrollWheelEnabled(false);
    sourceChoice.setSelectedId(service.config().inputSource==head_tracking::HeadTrackingInputSource::managedWebcam?2:1,juce::dontSendNotification);
    sourceChoice.onChange=[this]{sourceEdited=true;refreshFromService();refreshLayout();};
    addAndMakeVisible(connectButton);ui::stylePrimaryButton(connectButton);
    connectButton.setComponentID("tracking.connect");
    connectButton.setButtonText(juce::String::fromUTF8("트래커 연결"));
    connectButton.onClick=[this]{
        if(!requestTracker||applying||restartBusy)return;
        const auto current=service.config();
        const bool webcam=sourceChoice.getSelectedId()==2;
        const bool enable=!current.enabled||webcam!=(current.inputSource==head_tracking::HeadTrackingInputSource::managedWebcam);
        applying=true;
        const juce::Component::SafePointer<HeadTrackingMonitorComponent> safe(this);
        if(!requestTracker(webcam,enable,[safe](juce::String status,bool error){
            if(!safe)return;
            safe->applying=false;safe->sourceEdited=false;
            safe->setActionMessage(status,error);safe->refreshFromService();
        }))
        {
            applying=false;sourceEdited=false;
            if(showPreferences)showPreferences();
        }
    };
    addAndMakeVisible(diagnostics);
    diagnostics.setComponentID("tracking.diagnostics");
    diagnostics.setClickingTogglesState(true);
    diagnostics.setButtonText(juce::String::fromUTF8("상세 진단  +"));
    diagnostics.onClick=[this]{
        diagnostics.setButtonText(juce::String::fromUTF8(diagnostics.getToggleState()?"상세 진단  −":"상세 진단  +"));
        refreshLayout();
    };
    inputTitle.setVisible(false);
    styleLabel(inputState,15.f,true);
    inputState.setJustificationType(juce::Justification::centred);
    restartButton.setTooltip (juce::String::fromUTF8("백그라운드에서 선택한 입력을 다시 시작합니다. 이후 청취 기준을 다시 설정하세요."));
    restartButton.onClick = [this] { restartInput(); };
    recenterButton.onClick = [this]
    {
        juce::String error;
        const auto success = service.recenter (error);
        setActionMessage (success ? juce::String::fromUTF8("청취 기준을 바꿨습니다. 이전 기준이 있으면 복원할 수 있습니다.")
                                  : juce::String::fromUTF8("중앙 맞추기 실패: ") + error, ! success);
        refreshFromService();
    };
    restoreButton.onClick = [this]
    {
        juce::String error;
        const auto success = service.restorePreviousReference (error);
        setActionMessage (success ? juce::String::fromUTF8("이전 청취 기준을 복원했습니다.") : juce::String::fromUTF8("기준 복원 실패: ") + error, ! success);
        refreshFromService();
    };
    clearButton.onClick = [this]
    {
        service.clearReference(); setActionMessage (juce::String::fromUTF8("청취 기준을 지웠습니다. 중앙을 다시 맞춘 뒤 추적하세요.")); refreshFromService();
    };
    geometryButton.onClick = [this]
    {
        if (processingProvider && processingProvider().listenerSetupAvailable && openGeometryCallback)
            openGeometryCallback();
    };
    ui::applyThemeRecursively (*this);
    description.setColour (juce::Label::textColourId, ui::textColour().withAlpha (0.76f));
    refreshFromService();
}

HeadTrackingMonitorComponent::~HeadTrackingMonitorComponent()
{
    stopTimer(); cancelPendingUpdate(); ++restartGeneration;
    controlPool.removeAllJobs (true, -1);
}

void HeadTrackingMonitorComponent::attachPreferences(HeadTrackingPreferencesComponent& panel)
{
    preferences=&panel;
    addChildComponent(panel);
    addAndMakeVisible(settingsButton);
    settingsButton.setClickingTogglesState(true);
    settingsButton.onClick=[this]{
        if(settingsButton.getToggleState())openPreferences();
        else refreshLayout();
    };
    panel.setPreferredHeightChangedCallback([safe=juce::Component::SafePointer<HeadTrackingMonitorComponent>(this)]{
        if(safe)safe->refreshLayout();
    });
    refreshLayout();
}
void HeadTrackingMonitorComponent::openPreferences()
{
    settingsButton.setToggleState(true,juce::dontSendNotification);
    if(preferences)preferences->activatePage();
    refreshLayout();
}
int HeadTrackingMonitorComponent::getPreferredHeight (int width) const noexcept
{
    const bool wide=width>=680;
    const int monitors=(wide?310:1080)+(sourceChoice.getSelectedId()==2?(wide?434:540):0);
    const int settings=preferences&&settingsButton.getToggleState()?preferences->getPreferredHeight(width-8)+14:0;
    return 140+monitors+228+54+settings+(diagnostics.getToggleState()?476:0);
}

void HeadTrackingMonitorComponent::paint (juce::Graphics& g)
{
    g.fillAll(ui::bodyColour());
    for(const auto& card:{inputCard,alignmentCard,processingCard})if(!card.isEmpty())ui::paintCard(g,card,12.f);
    g.setColour(ui::selectionColour());g.fillRoundedRectangle(inputState.getBounds().toFloat(),16.f);
}

void HeadTrackingMonitorComponent::resized()
{
    auto area=getLocalBounds().reduced(4,6);
    title.setFont(juce::FontOptions(26.f,juce::Font::bold));
    auto heading=area.removeFromTop(42);
    settingsButton.setBounds(heading.removeFromRight(188).withHeight(40));
    title.setBounds(heading);
    inputCard=area.removeFromTop(70);
    auto row=inputCard.reduced(16,15);
    inputState.setBounds(row.removeFromLeft(std::min(108,row.getWidth()/4)).reduced(0,2));
    row.removeFromLeft(12);
    recenterButton.setBounds(row.removeFromRight(114));row.removeFromRight(8);
    connectButton.setBounds(row.removeFromRight(132));row.removeFromRight(12);
    sourceChoice.setBounds(row.removeFromLeft(std::min(240,row.getWidth())));
    area.removeFromTop(14);
    if(preferences)
    {
        preferences->setVisible(settingsButton.getToggleState());
        if(preferences->isVisible())
        {
            preferences->setBounds(area.removeFromTop(preferences->getPreferredHeight(area.getWidth())));
            area.removeFromTop(14);
        }
    }
    const bool webcam=sourceChoice.getSelectedId()==2;
    const bool wide=getWidth()>=680;
    landmarks->setVisible(webcam);landmarks->setProjectionWidth(area.getWidth());
    if(webcam)
    {
        landmarks->setBounds(area.removeFromTop(wide?420:526));area.removeFromTop(14);
    }
    auto pair=area.removeFromTop(wide?296:526);
    if(wide)
    {
        orientation->setBounds(pair.removeFromLeft((pair.getWidth()-14)/2));pair.removeFromLeft(14);
        position->setBounds(pair);
    }
    else
    {
        orientation->setBounds(pair);area.removeFromTop(14);position->setBounds(area.removeFromTop(526));
    }
    area.removeFromTop(14);
    alignmentCard=area.removeFromTop(214);area.removeFromTop(14);
    auto alignment=alignmentCard.reduced(16);
    alignmentTitle.setBounds(alignment.removeFromTop(24));
    alignmentInstructions.setBounds(alignment.removeFromTop(32));
    referenceLabel.setBounds(alignment.removeFromTop(38));
    row=alignment.removeFromTop(40);
    restoreButton.setBounds(row.removeFromLeft(144));row.removeFromLeft(8);
    clearButton.setBounds(row.removeFromLeft(114));row.removeFromLeft(8);
    geometryButton.setBounds(row.removeFromLeft(std::min(206,row.getWidth())));
    alignment.removeFromTop(4);actionMessage.setBounds(alignment);
    diagnostics.setBounds(area.removeFromTop(40));
    const bool expanded=diagnostics.getToggleState();
    for(auto* label:{&sourceLabel,&lifecycleLabel,&rateLabel,&qualityLabel,&inputMessage,&processingTitle,&modeLabel,&filterLabel,&processingDetail,&headroomDetail,&coordinateLabel})
        label->setVisible(expanded);
    cells->setVisible(expanded);restartButton.setVisible(expanded);
    processingCard={};
    if(!expanded)return;
    area.removeFromTop(10);
    auto input=area.removeFromTop(156).reduced(12,2);
    restartButton.setBounds(input.removeFromRight(146).removeFromTop(38));
    sourceLabel.setBounds(input.removeFromTop(24));lifecycleLabel.setBounds(input.removeFromTop(24));
    rateLabel.setBounds(input.removeFromTop(24));qualityLabel.setBounds(input.removeFromTop(24));
    inputMessage.setBounds(input);
    processingCard=area.removeFromTop(290);
    auto processing = processingCard.reduced (16);
    processingTitle.setBounds (processing.removeFromTop (24)); modeLabel.setBounds (processing.removeFromTop (25));
    filterLabel.setBounds (processing.removeFromTop (24)); processingDetail.setBounds (processing.removeFromTop (40));
    headroomDetail.setBounds (processing.removeFromTop (52));
    coordinateLabel.setBounds (processing.removeFromTop (24)); processing.removeFromTop (5);
    cells->setBounds (processing.removeFromTop (48));
}

void HeadTrackingMonitorComponent::activatePage() { updateVisibility(); }
void HeadTrackingMonitorComponent::visibilityChanged() { updateVisibility(); }
void HeadTrackingMonitorComponent::parentHierarchyChanged() { updateVisibility(); }

void HeadTrackingMonitorComponent::updateVisibility()
{
    if (isShowing()) triggerAsyncUpdate();
    else
    {
        stopTimer(); cancelPendingUpdate(); rateWindowStartSeconds = 0.0; receivedRateHz.reset();
    }
}

void HeadTrackingMonitorComponent::handleAsyncUpdate()
{
    if (! isShowing()) return;
    refreshFromService();
    if (! isTimerRunning()) startTimerHz (15);
}

void HeadTrackingMonitorComponent::timerCallback()
{
    if (! isShowing()) { updateVisibility(); return; }
    refreshFromService();
}

void HeadTrackingMonitorComponent::updateReceivedRate (
    const head_tracking::HeadTrackingRuntimeSnapshot& snapshot, double now)
{
    const auto identity = head_tracking::headTrackingSourceIdentity (snapshot);
    const auto samples = snapshot.source.acceptedSamples;
    if (snapshot.state == head_tracking::HeadTrackingRuntimeState::disabled || rateWindowStartSeconds == 0.0
        || ! std::isfinite (now) || now <= rateWindowStartSeconds
        || samples < rateWindowStartSamples || identity != rateSourceIdentity)
    {
        rateWindowStartSeconds = now; rateWindowStartSamples = samples; rateSourceIdentity = identity; receivedRateHz.reset();
        return;
    }
    const auto elapsed = now - rateWindowStartSeconds;
    if (elapsed >= 0.75)
    {
        receivedRateHz = (double) (samples - rateWindowStartSamples) / elapsed;
        rateWindowStartSeconds = now; rateWindowStartSamples = samples;
    }
}

void HeadTrackingMonitorComponent::refreshFromService()
{
    const auto snapshot = service.snapshot();
    const auto processing = processingProvider ? processingProvider() : HeadTrackingMonitorProcessingState {};
    applySnapshot (snapshot, processing, juce::Time::getMillisecondCounterHiRes() * 0.001);
}

void HeadTrackingMonitorComponent::applySnapshot (
    const head_tracking::HeadTrackingRuntimeSnapshot& snapshot,
    const HeadTrackingMonitorProcessingState& processing, double nowSeconds)
{
    const auto fresh = freshPose (snapshot);
    const auto webcam = snapshot.config.inputSource == head_tracking::HeadTrackingInputSource::managedWebcam;
    updateReceivedRate (snapshot, nowSeconds);
    if(!sourceEdited&&sourceChoice.getSelectedId()!=(webcam?2:1))
    {sourceChoice.setSelectedId(webcam?2:1,juce::dontSendNotification);refreshLayout();}
    const bool sameSource=(sourceChoice.getSelectedId()==2)==webcam;
    if(sameSource)sourceEdited=false;
    sourceChoice.setEnabled(!applying&&!restartBusy);
    connectButton.setEnabled(!applying&&!restartBusy);
    connectButton.setButtonText(juce::String::fromUTF8(applying?"연결 변경 중":snapshot.config.enabled&&sameSource?"연결 해제":"트래커 연결"));
    inputState.setText(applying||restartBusy?juce::String::fromUTF8("변경 중"):!sameSource?juce::String::fromUTF8("연결 대기"):
        !snapshot.config.enabled?juce::String::fromUTF8("꺼짐"):stateText(snapshot.state),juce::dontSendNotification);
    inputState.setColour (juce::Label::textColourId, fresh ? ui::accentColour()
        : snapshot.state == head_tracking::HeadTrackingRuntimeState::error ? juce::Colour (errorColour)
        : snapshot.state == head_tracking::HeadTrackingRuntimeState::stale ? juce::Colour (warningColour) : ui::textColour());
    auto device = snapshot.source.deviceName.isNotEmpty() ? snapshot.source.deviceName : snapshot.config.managedWebcam.cameraName;
    if (device.isEmpty()) device = snapshot.config.managedWebcam.cameraIndex >= 0
        ? juce::String::fromUTF8("카메라 ") + juce::String (snapshot.config.managedWebcam.cameraIndex) : juce::String::fromUTF8("선택한 카메라 없음");
    sourceLabel.setText (webcam ? juce::String::fromUTF8("웹캠 | ") + device
        : "OpenTrack | 127.0.0.1:" + juce::String (snapshot.source.boundLoopbackPort > 0
              ? snapshot.source.boundLoopbackPort : snapshot.config.openTrackPort), juce::dontSendNotification);
    sourceLabel.setTooltip (sourceLabel.getText());
    lifecycleLabel.setText (webcam ? juce::String::fromUTF8("추적 도우미 ") + juce::String (snapshot.source.helperRunning ? juce::String::fromUTF8("실행 중") : juce::String::fromUTF8("중지됨"))
                                       + juce::String::fromUTF8(" | 수신기 ") + (snapshot.source.receiverListening ? juce::String::fromUTF8("수신 대기") : juce::String::fromUTF8("중지됨"))
                                 : juce::String::fromUTF8("수신기 ") + juce::String (snapshot.source.receiverListening ? juce::String::fromUTF8("수신 대기") : juce::String::fromUTF8("중지됨")), juce::dontSendNotification);
    rateLabel.setText (juce::String::fromUTF8("수신 ") + (receivedRateHz ? juce::String (*receivedRateHz, 1) + " Hz" : juce::String ("-- Hz"))
        + juce::String::fromUTF8(" | 경과 ") + (snapshot.source.latestPose ? juce::String (snapshot.sampleAgeSeconds * 1000.0, 0) + " ms" : juce::String ("--")),
        juce::dontSendNotification);
    rateLabel.setTooltip (juce::String::fromUTF8("수신 속도는 실제 받은 표본과 경과 시간으로 계산하며 카메라 목표 FPS와 다릅니다."));
    qualityLabel.setText (webcam ? juce::String::fromUTF8("원본 특징점 점수 ") + (snapshot.source.rawLandmarkScore ? juce::String (*snapshot.source.rawLandmarkScore, 3) : juce::String ("--"))
                                    + juce::String::fromUTF8(" | 적합 오차 ") + (snapshot.source.fitError ? juce::String (*snapshot.source.fitError, 3) : juce::String ("--"))
                                 : juce::String::fromUTF8("수신 ") + juce::String (snapshot.source.acceptedSamples)
                                    + juce::String::fromUTF8(" | 거부 ") + juce::String (snapshot.source.rejectedSamples), juce::dontSendNotification);
    qualityLabel.setTooltip (qualityLabel.getText() + juce::String::fromUTF8(". 추적기 원본 점수는 신뢰도 백분율이 아닙니다."));
    inputMessage.setText (trackingDisplayText (snapshot.statusMessage), juce::dontSendNotification);
    landmarks->setSnapshot (snapshot, processing.listenerSettings.mirrorTrackingView);
    orientation->setSnapshot (snapshot, processing.listenerSettings.mirrorTrackingView, processing.listenerSettings.earSpacingCm);
    position->setSnapshot (snapshot, processing.listenerSettings); cells->setState (processing);
    referenceLabel.setText(juce::String::fromUTF8(snapshot.hasReferencePose?"청취 기준이 설정되었습니다.":"트래커를 연결하고 중앙을 맞춰 주세요."),juce::dontSendNotification);
    referenceLabel.setTooltip (trackingDisplayText (processing.alignmentDetail));
    restartButton.setEnabled (! applying && ! restartBusy && snapshot.config.enabled);
    recenterButton.setEnabled (! restartBusy && fresh && snapshot.source.latestPose && snapshot.source.latestPose->lateralCoordinate.has_value());
    restoreButton.setEnabled (! restartBusy && fresh && snapshot.canRestoreReference);
    clearButton.setEnabled (! restartBusy && snapshot.hasReferencePose);
    geometryButton.setEnabled (processing.listenerSetupAvailable && (bool) openGeometryCallback);
    geometryButton.setTooltip (processing.poseAdaptiveXtc?juce::String::fromUTF8("현재 자세 BRIR + XTC에 사용할 청취자 치수와 추정 머리 중심 위치입니다."):processing.continuousRotation?juce::String::fromUTF8("고정 중심 BRIR 회전은 중앙 맞추기를 사용합니다. 이 모드는 좌우 이동 XTC 기하를 쓰지 않습니다."):processing.listenerSetupAvailable ? juce::String::fromUTF8("청취자 치수, 표시 방향과 추적 보정입니다.")
                                                               : juce::String::fromUTF8("추적 모드를 선택하면 청취자 설정을 바꿀 수 있습니다."));
    modeLabel.setText (processing.modeName.isNotEmpty() ? trackingDisplayText (processing.modeName) : juce::String (juce::String::fromUTF8("처리 상태 없음")), juce::dontSendNotification);
    auto filterState = processing.poseAdaptiveXtc
        ?juce::String(!processing.filtersReady?juce::String::fromUTF8("자세 적응 XTC 사용 불가"):processing.bypassed?juce::String::fromUTF8("렌더러 우회 중"):processing.transitioning?juce::String::fromUTF8("BRIR + XTC 전환 중"):juce::String::fromUTF8("현재 자세 BRIR + XTC 사용 중"))
        :processing.continuousRotation
        ?juce::String(!processing.filtersReady?juce::String::fromUTF8("BRIR 묶음 없음"):processing.bypassed?juce::String::fromUTF8("렌더러 우회 중"):processing.transitioning?juce::String::fromUTF8("BRIR 전환 중"):processing.measuredYaw?juce::String::fromUTF8("각도별 실측 BRIR 사용 중"):juce::String::fromUTF8("모델 BRIR 묶음 사용 중"))
        : ! processing.filtersReady ? juce::String (juce::String::fromUTF8("적용된 XTC 필터 없음"))
        : processing.bypassed ? juce::String (juce::String::fromUTF8("XTC 우회 중 | 적용된 필터가 소리에 반영되지 않음"))
        : processing.bankStale ? juce::String (juce::String::fromUTF8("기존 필터 유지 | 묶음 재생성 필요"))
        : processing.transitioning ? juce::String (juce::String::fromUTF8("기존 필터 유지 | 전환 중"))
        : juce::String (juce::String::fromUTF8("XTC 필터 사용 중"));
    filterLabel.setText (filterState, juce::dontSendNotification);
    filterLabel.setTooltip (juce::String(processing.continuousRotation?juce::String::fromUTF8("적용한 머리 자세 갱신 "):juce::String::fromUTF8("필터 묶음 세대 ")) + juce::String (processing.bankGeneration)
        + (processing.bankStale ? juce::String::fromUTF8("; 묶음 갱신 필요") : juce::String::fromUTF8("; 최신 묶음")));
    filterLabel.setColour (juce::Label::textColourId, processing.bankStale || processing.bypassed ? juce::Colour (warningColour) : ui::textColour());
    processingDetail.setText (processing.detail.isNotEmpty() ? trackingDisplayText (processing.detail)
        : processing.trackingMode ? juce::String::fromUTF8("추적 필터 묶음을 기다리는 중입니다.") : juce::String::fromUTF8("이 모드는 머리 위치로 필터를 선택하지 않습니다."), juce::dontSendNotification);
    headroomDetail.setText (processing.headroomDetail, juce::dontSendNotification);
    coordinateLabel.setText (processing.poseAdaptiveXtc?juce::String(juce::String::fromUTF8("회전 + 추정 이동 ±15 cm · 자세가 유효하지 않으면 마지막 유효 H*C 유지"))
        :processing.continuousRotation?juce::String(juce::String::fromUTF8("고정 청취 기준 / 회전만 반영"))
        :processing.normalizedCoordinate ? juce::String::fromUTF8("모델 좌표 ") + juce::String (*processing.normalizedCoordinate, 2) + juce::String::fromUTF8(" | 범위 -1~+1")
        : juce::String::fromUTF8("필터 선택용 모델 좌표 없음"), juce::dontSendNotification);
}

void HeadTrackingMonitorComponent::restartInput()
{
    if (restartBusy || ! service.snapshot().config.enabled) return;
    const auto token = service.reserveConfigRequest();
    restartBusy = true; ++restartGeneration;
    setActionMessage (juce::String::fromUTF8("입력 재시작을 요청했습니다. 백그라운드 작업 후 청취 기준을 다시 설정하세요."));
    controlPool.addJob (new RestartJob (juce::Component::SafePointer<HeadTrackingMonitorComponent> (this), service, restartGeneration, token), true);
    refreshFromService();
}

void HeadTrackingMonitorComponent::finishRestart (int generation, head_tracking::HeadTrackingConfigApplyResult result)
{
    if (generation != restartGeneration) return;
    restartBusy = false; rateWindowStartSeconds = 0.0; receivedRateHz.reset();
    if (result.status == head_tracking::HeadTrackingConfigApplyStatus::superseded)
        setActionMessage (juce::String::fromUTF8("새 입력 설정이 적용되어 이전 재시작 요청을 대체했습니다."));
    else if (result.succeeded())
        setActionMessage (juce::String::fromUTF8("입력을 다시 시작했습니다. 최신 자세를 받은 뒤 청취 위치에서 중앙을 맞추세요."));
    else
        setActionMessage (juce::String::fromUTF8("입력 재시작 실패: ") + result.error, true);
    if (isShowing()) triggerAsyncUpdate();
}

void HeadTrackingMonitorComponent::setActionMessage (juce::String message, bool error)
{
    actionMessage.setText (std::move (message), juce::dontSendNotification);
    actionMessage.setColour (juce::Label::textColourId, error ? juce::Colour (errorColour) : ui::accentColour());
}
} // namespace xtc
