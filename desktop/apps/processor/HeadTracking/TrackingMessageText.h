// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "JuceIncludes.h"

namespace xtc::head_tracking
{
// Korean sentences for the English states and errors of the tracking service, the
// webcam helper and the XTC runtime. Callers keep the original in a tooltip.
namespace message_text
{
struct Entry { const char* english; const char* korean; };

inline bool hasKorean (const juce::String& text)
{
    for (auto p = text.getCharPointer(); ! p.isEmpty(); ++p)
        if (*p >= 0xac00 && *p <= 0xd7a3)
            return true;
    return false;
}

template <size_t size>
juce::String find (const juce::String& text, const Entry (&entries)[size])
{
    for (const auto& entry : entries)
        if (text.startsWith (entry.english))
            return juce::String::fromUTF8 (entry.korean);
    return {};
}

inline juce::String quotedName (const juce::String& text)
{
    return text.fromFirstOccurrenceOf ("''", false, false).upToLastOccurrenceOf ("''", false, false);
}

inline juce::String integerAfter (const juce::String& text, const char* label)
{
    return juce::String (text.fromFirstOccurrenceOf (label, false, false).getLargeIntValue());
}
}

/** What went wrong and what to do next, in one short Korean text. */
inline juce::String trackingErrorText (const juce::String& raw)
{
    using namespace message_text;
    const auto text = raw.trim();
    if (text.isEmpty() || hasKorean (text))
        return text;

    if (text.startsWith ("Managed webcam reconfiguration failed; the previous configuration was restored: "))
        return juce::String::fromUTF8 ("이전 카메라 설정으로 되돌렸습니다. ")
             + trackingErrorText (text.fromFirstOccurrenceOf ("restored: ", false, false));
    if (text.startsWith ("Managed webcam reconfiguration failed: "))
        return trackingErrorText (text.fromFirstOccurrenceOf ("failed: ", false, false)
                                      .upToFirstOccurrenceOf (" Rollback also failed", false, false));
    if (text.startsWith ("OpenSeeFace receiver failed while waiting for a pose: "))
        return trackingErrorText (text.fromFirstOccurrenceOf ("pose: ", false, false));
    if (text.startsWith ("The saved camera named "))
        return juce::String::fromUTF8 ("저장된 카메라를 찾을 수 없습니다: ") + quotedName (text)
             + juce::String::fromUTF8 (". 카메라를 연결하거나 머리 추적 입력 설정에서 다시 선택하세요.");
    if (text.startsWith ("More than one camera has the saved name "))
        return juce::String::fromUTF8 ("이름이 같은 카메라가 둘 이상입니다: ") + quotedName (text)
             + juce::String::fromUTF8 (". 머리 추적 입력 설정에서 쓸 카메라를 선택하고 적용하세요.");
    if (text.startsWith ("Could not bind OpenTrack UDP receiver to "))
        return juce::String::fromUTF8 ("UDP 포트 ") + text.fromLastOccurrenceOf (":", false, false).trimCharactersAtEnd (".")
             + juce::String::fromUTF8 ("을(를) 열 수 없습니다. 같은 포트를 쓰는 앱을 닫거나 머리 추적 입력 설정에서 다른 포트를 적용하세요.");

    static constexpr Entry entries[] {
#if JUCE_WINDOWS
        { "Built-in camera tracking files", "웹캠 트래커 파일이 없거나 바뀌었습니다. 머리 추적 입력 설정에서 트래커를 다시 설치하세요." },
        { "OpenSeeFace executable", "웹캠 트래커 파일이 없습니다. 머리 추적 입력 설정에서 트래커를 다시 설치하세요." },
        { "OpenSeeFace model", "웹캠 트래커의 모델 파일이 없습니다. 머리 추적 입력 설정에서 트래커를 다시 설치하세요." },
#else
        { "Built-in camera tracking files", "웹캠 트래커는 Windows에서만 동작합니다. 머리 추적 입력 설정에서 OpenTrack 입력을 적용하세요." },
        { "OpenSeeFace executable", "웹캠 트래커는 Windows에서만 동작합니다. 머리 추적 입력 설정에서 OpenTrack 입력을 적용하세요." },
        { "OpenSeeFace model", "웹캠 트래커는 Windows에서만 동작합니다. 머리 추적 입력 설정에서 OpenTrack 입력을 적용하세요." },
#endif
        { "Select the packaged OpenSeeFace", "웹캠 트래커 파일이 없습니다. 머리 추적 입력 설정에서 트래커를 다시 설치하세요." },
        { "Managed OpenSeeFace is currently supported only on Windows", "웹캠 트래커는 Windows에서만 동작합니다. 머리 추적 입력 설정에서 OpenTrack 입력을 적용하세요." },
        { "No camera is selected", "선택한 카메라가 없습니다. 머리 추적 입력 설정에서 카메라를 선택하고 적용하세요." },
        { "Head tracking requires", "추적 입력 설정값이 범위를 벗어났습니다. 머리 추적 입력 설정에서 값을 확인하고 적용하세요." },
        { "OpenSeeFace numeric configuration", "추적 입력 설정값이 범위를 벗어났습니다. 머리 추적 입력 설정에서 값을 확인하고 적용하세요." },
        { "A newer head tracking configuration request", "더 새로운 입력 설정을 적용했습니다." },
        { "Head tracking configuration was cancelled", "입력 시작을 취소했습니다." },
        { "Managed webcam reconfiguration was cancelled", "입력 시작을 취소했습니다." },
        { "OpenSeeFace readiness wait was cancelled", "입력 시작을 취소했습니다." },
        { "OpenSeeFace could not open the selected camera", "카메라를 열 수 없습니다. 카메라 연결을 확인하고 카메라를 쓰는 다른 앱을 닫은 뒤 다시 시도하세요." },
        { "OpenSeeFace did not report any cameras", "카메라를 찾지 못했습니다. 카메라를 연결하고 새로 고침하세요." },
        { "OpenSeeFace camera listing", "카메라 목록을 읽지 못했습니다. 카메라 연결을 확인하고 새로 고침하세요." },
        { "Could not enumerate managed-webcam cameras", "카메라 목록을 읽지 못했습니다. 카메라 연결을 확인하고 새로 고침하세요." },
        { "Select a camera from the current camera list", "카메라를 선택한 뒤 적용하세요." },
        { "The selected camera index", "선택한 카메라를 찾을 수 없습니다. 카메라 목록을 새로 고침하고 다시 선택하세요." },
        { "The helper returned duplicate entries", "카메라를 구분할 수 없습니다. 카메라 목록을 새로 고침하고 다시 선택하세요." },
        { "OpenSeeFace exited", "웹캠 트래커가 멈췄습니다. 카메라 연결을 확인하고 입력을 다시 시작하세요." },
        { "Managed webcam helper or loopback receiver", "웹캠 트래커가 실행 중이 아닙니다. 입력을 다시 시작하세요." },
        { "OpenTrack receiver is not listening", "OpenTrack 수신이 멈췄습니다. 입력을 다시 시작하세요." },
        { "Pose timing or values are invalid", "받은 자세 값이 올바르지 않습니다. 추적 앱을 확인하고 입력을 다시 시작하세요." },
        { "A fresh pose with a lateral coordinate", "받은 자세가 없습니다. 추적 입력을 확인한 뒤 다시 누르세요." },
        { "The head-tracking source changed", "추적 입력이 바뀌었습니다. 다시 누르세요." },
        { "Fresh tracking input is required", "받은 자세가 없습니다. 추적 입력을 확인한 뒤 다시 누르세요." },
        { "No previous center is available", "복원할 이전 기준이 없습니다. 중앙 맞추기를 누르세요." },
        { "Audio device disconnected.", "검토용 화면에서는 추적 입력을 시작하지 않습니다." }
    };
    const auto known = find (text, entries);
    return known.isNotEmpty() ? known
        : juce::String::fromUTF8 ("추적 입력을 시작하거나 유지하지 못했습니다. 입력을 다시 시작하세요.");
}

/** Held filter reasons, position estimate notes and runtime states. */
inline juce::String trackingStatusText (const juce::String& raw)
{
    using namespace message_text;
    if (raw.containsChar ('\n'))
    {
        juce::StringArray lines;
        for (const auto& line : juce::StringArray::fromLines (raw))
            if (line.trim().isNotEmpty())
                lines.add (trackingStatusText (line));
        return lines.joinIntoString ("\n");
    }
    const auto text = raw.trim();
    if (text.isEmpty() || hasKorean (text))
        return text;

    static const juce::String fieldNote (" World-locked field rotation is independent of C availability.");
    if (text.endsWith (fieldNote.trim()))
        return trackingStatusText (text.dropLastCharacters (fieldNote.trim().length()))
             + juce::String::fromUTF8 (" 음장은 머리 회전을 계속 따라갑니다.");

    static constexpr Entry entries[] {
        { "Disabled", "사용 안 함" },
        { "Tracking (recentered)", "추적 중 · 기준 설정됨" },
        { "Tracking off; returning", "추적 꺼짐 · 중앙 필터로 돌아갑니다." },
        { "Tracking input is missing or stale", "추적 신호 대기 · 마지막 머리 방향을 유지합니다." },
        { "Starting the saved tracking input", "저장된 추적 입력을 시작하는 중" },
        { "Changing tracking input", "추적 입력 변경 중 · 새 연결을 기다립니다." },
        { "Waiting for a face pose from the built-in webcam", "얼굴을 기다리는 중 · 카메라 앞에 앉으면 추적을 시작합니다." },
        { "Waiting for OpenTrack pose data", "OpenTrack 자세 입력을 기다리는 중" },
        { "Pose data is stale", "자세 입력이 오래되었습니다" },
        { "Fresh tracking and Recenter are required", "최신 추적 입력과 중앙 맞추기가 필요합니다." },
        { "a fresh pose and Recenter reference are required", "최신 추적 입력과 중앙 맞추기가 필요합니다." },
        { "OpenTrack coordinates in cm", "OpenTrack 좌표 단위는 cm이며 축은 송신기 기준입니다." },
        { "No camera position reference", "카메라 위치 기준이 없습니다. 웹캠이 켜진 상태에서 중앙을 맞추세요." },
        { "Invalid camera orientation", "카메라 방향이 유효하지 않습니다." },
        { "Estimated face width is outside", "추정 얼굴 너비가 5~35 cm 범위를 벗어났습니다." },
        { "Invalid camera position", "카메라 위치가 유효하지 않습니다." },
        { "Camera depth branch changed", "카메라 깊이 추정이 바뀌었습니다. 추적이 안정되면 중앙을 다시 맞추세요." },
        { "Nose-to-head-centre offset is outside", "코와 머리 중심 간격이 0~20 cm 범위를 벗어났습니다." },
        { "Estimated head-centre position", "추정 머리 중심 위치입니다. +X는 사용자 오른쪽, +Y는 위, +Z는 카메라 방향입니다. 귀 위치는 측정하지 않습니다." },
        { "Estimated head-centre lateral motion", "추정 머리 중심의 좌우 이동을 사용합니다. 귀 위치는 측정하지 않습니다." },
        { "Camera position exceeds", "카메라 위치가 지원 범위인 기준점 2 m를 벗어났습니다." },
        { "A valid lateral range is required", "좌우 이동 범위를 청취자 설정에서 확인하세요." },
        { "valid yaw in degrees is required", "회전 범위와 방향을 청취자 설정에서 확인하세요." },
        { "calibrate a known rightward displacement", "청취자 설정 · 보정에서 오른쪽 이동 거리를 보정하세요." },
        { "valid calibrated lateral coordinates are required", "청취자 설정 · 보정에서 오른쪽 이동 거리를 다시 보정하세요." },
        { "non-finite pose was rejected", "받은 자세 값이 올바르지 않습니다." },
        { "the tracker does not match", "측정할 때 쓴 추적 입력과 다릅니다. 같은 입력을 선택하세요." },
        { "Stereo XTC / current-pose BRIR + XTC", "스테레오 XTC / 현재 자세 BRIR + XTC" },
        { "Modelled BRIR / head rotation", "모델 BRIR / 머리 회전" },
        { "World-locked field / physical speaker XTC bank", "공간 고정 음장 / 스피커 XTC 필터 묶음" },
        { "Head tracking is off; the model stays", "추적 꺼짐 · 정면 방향을 유지합니다." },
        { "Head tracking is disabled; centre (C) filter is active", "추적 꺼짐 · 중앙 필터를 사용합니다." },
        { "Head tracking is disabled; returning", "추적 꺼짐 · 중앙 필터로 돌아가는 중입니다." },
        { "Face forward and press Recenter", "정면을 보고 중앙 맞추기를 누르세요." },
        { "Face forward at the reference seat", "기준 좌석에서 정면을 보고 중앙을 맞춘 뒤 ±15 cm 안에서 천천히 움직이세요. 머리 중심 척도는 BRIR 제공자 정보나 수동 입력으로 추정하며 귀의 실제 측정값이 아닙니다. 가상 스피커 거리는 가정값입니다." },
        { "face forward and Recenter", "정면을 보고 중앙 맞추기를 누르세요." },
        { "sit at centre, face forward", "청취 중앙에서 정면을 보고 중앙 맞추기를 누르세요." },
        { "Sit at the listening center", "청취 중앙에서 중앙 맞추기를 누르세요." },
        { "Sound sources and the virtual room stay", "머리를 돌려도 소리의 위치와 가상 공간이 그대로 유지됩니다." },
        { "Field rotation keeps its listening centre", "음장은 회전만 따라가고, 스피커 XTC는 선택한 축의 움직임만 따라갑니다." },
        { "Fixed listening centre", "청취 중심은 고정됩니다. 중앙 맞추기로 정면을 정하며 머리의 좌우 이동은 모델링하지 않습니다." },
        { "Waiting for fresh tracking input", "최신 추적 입력을 기다리는 중입니다." },
        { "Outside the calibrated range", "보정 범위를 벗어나 현재 필터를 유지합니다." },
        { "pose is outside the calibrated bank coverage", "보정 범위를 벗어났습니다." },
        { "Referenced yaw motion", "기준에 대한 좌우 회전을 사용합니다." },
        { "Calibrated lateral motion", "보정한 좌우 이동을 사용합니다." },
        { "Pose matches the measured lateral bundle", "측정한 좌우 위치 묶음과 맞습니다." },
        { "This processing mode does not follow", "이 처리 방식은 머리 움직임을 따라가지 않습니다." },
        { "Renderer is selected. This Stereo XTC bank", "렌더러를 사용 중입니다. 이 스테레오 XTC 필터는 소리에 쓰이지 않습니다." },
        { "Spatial bypass:", "공간 처리를 우회 중입니다. BRIR과 XTC를 적용하지 않습니다." },
        { "Downmix OFF:", "좌우 앞 채널만 재생합니다. 해당 채널이 없으면 소리가 나지 않습니다." },
        { "Pose-adaptive Stereo XTC: rotation", "머리 회전과 추정 이동에 맞춰 필터를 바꿉니다." },
        { "Pose-adaptive Stereo XTC holds", "마지막 필터를 유지합니다. 정면에서 중앙을 맞추고 기준에서 15 cm 안에 앉으세요." },
        { "Unified Renderer holds", "이 렌더러는 XTC 위치를 고정합니다. 고정 XTC 방식을 선택하세요." },
        { "Physical C is held; bank tracking", "스피커 XTC 필터를 유지합니다. 필터 준비가 끝나면 추적을 시작합니다." },
        { "Physical C is held; this Scene", "스피커 XTC 필터를 유지합니다. 현재 필터 묶음과 맞지 않으니 XTC를 다시 계산하세요." },
        { "tracking pose is missing", "추적 신호가 없거나 오래되었습니다." },
        { "pose is missing or stale", "추적 신호가 없거나 오래되었습니다." },
        { "lateral position ", "추적 범위를 벗어났습니다." },
        { "lateral selector rejected", "받은 자세 값이 올바르지 않습니다." },
        { "waiting for a confirmed lateral anchor", "위치를 확인하는 중입니다." },
        { "enable XTC bypass for", "XTC 우회를 켜면 새 필터를 설치합니다." },
        { "preparing ", "다음 필터를 준비하는 중입니다." },
        { "finishing the current FIR transition", "필터 전환을 마치는 중입니다." },
        { "audio geometry changed", "오디오 설정이 바뀌어 필터를 다시 준비합니다." },
        { "warmed old-to-new transition", "필터를 전환하는 중입니다." },
        { "the requested FIR transition was cancelled", "필터 전환을 취소했습니다." },
        { "C filter ready;", "중앙 필터 준비됨 · 청취 중앙에서 정면을 보고 중앙 맞추기를 누르세요." },
        { "Load a measured lateral BRIR bundle", "좌우 위치별로 측정한 BRIR 묶음을 불러오세요." },
        { "The five-position", "다섯 위치 필터가 아직 준비되지 않았습니다. 현재 소리를 유지합니다." },
        { "Generating the replacement Head Tracking bank", "추적 필터를 만드는 중입니다. 준비될 때까지 출력을 막아 둡니다." },
        { "Filter bank generation failed; XTC", "추적 필터를 만들지 못했습니다. XTC를 우회합니다. 설정을 확인하고 다시 계산하세요." },
        { "Filter bank generation failed; the last", "추적 필터를 만들지 못해 이전 필터를 유지합니다. 설정을 확인하고 다시 계산하세요." },
        { "Holding the previous FIR; enable XTC bypass", "이전 필터 유지 · XTC 우회를 켜면 새 추적 필터를 설치합니다." },
        { "Holding the previous bank", "이전 필터 유지 · 새 중앙 필터를 준비하는 중입니다." },
        { "Holding the current FIR until clean bypass", "현재 필터 유지 · 우회 전환이 끝나면 새 필터를 설치합니다." },
        { "Holding the current filter", "현재 필터 유지 · 새 중앙 필터로 전환하는 중입니다." },
        { "Waiting for clean bypass", "우회 전환이 끝나면 새 추적 필터를 설치합니다." },
        { "Waiting for the active FIR", "우회 전환이 끝나기를 기다리는 중입니다." },
        { "Prepared filter unavailable", "준비된 필터가 없어 현재 필터를 유지합니다." },
        { "Fixed RMS: inactive", "음량 보정 사용 안 함" },
        { "Fixed RMS / input ceiling unavailable", "음량 보정을 계산하지 못했습니다. 필터를 다시 계산하세요." },
        { "Fixed makeup: preparing", "바뀐 필터의 음량 보정을 준비하는 중입니다." },
        { "Fixed makeup: prepared", "헤드폰 EQ를 포함한 음량 보정 준비됨 · 필터 전환 중에도 재생합니다." },
        { "Fixed makeup: retained", "이전 음량 보정을 유지합니다. 헤드폰 EQ를 확인하세요." },
        { "Informational only. Check Runtime Peak", "참고값입니다. 실제 최대 출력은 처리 화면에서 확인하세요." },
        { "Input gain recommendation:", "권장 입력 볼륨은 재생 설정의 입력 음량에서 확인하세요." }
    };

    const auto cell = [&] (const char* before)
    { return text.fromFirstOccurrenceOf (before, false, false).initialSectionContainingOnly ("LCR-?"); };
    const auto axisValue = [&]
    {
        const auto value = text.fromLastOccurrenceOf (text.contains ("normalized yaw") ? "normalized yaw " : "normalized lateral ", false, false)
                               .upToFirstOccurrenceOf (" |", false, false);
        return juce::String::fromUTF8 (text.contains ("normalized yaw") ? " · 좌우 회전 " : " · 좌우 위치 ") + value;
    };
    // Named cells first: the generic "Holding the ..." sentences have no cell.
    if (text.startsWith ("Holding ") && cell ("Holding ").isNotEmpty())
        return juce::String::fromUTF8 ("필터 ") + cell ("Holding ") + juce::String::fromUTF8 (" 유지 · ")
             + trackingStatusText (text.fromFirstOccurrenceOf ("; ", false, false));
    if (text.startsWith ("C held; "))
        return juce::String::fromUTF8 ("스피커 XTC 필터 유지 · ") + trackingStatusText (text.substring (8));
    if (text.startsWith ("Scene C target "))
        return juce::String::fromUTF8 ("스피커 XTC 필터 ") + cell ("Scene C target ") + axisValue();
    if (text.startsWith ("Target ") && text.contains ("normalized"))
        return juce::String::fromUTF8 ("필터 ") + cell ("Target ") + juce::String::fromUTF8 (" 준비 중") + axisValue();
    if (text.startsWith ("Active filter "))
        return juce::String::fromUTF8 ("필터 ") + cell ("Active filter ")
             + juce::String::fromUTF8 (text.contains ("bypassed") ? " 준비됨 · XTC 우회 중" : " 사용 중");
    if (text.startsWith ("Active ") && text.contains ("normalized"))
        return juce::String::fromUTF8 ("필터 ") + cell ("Active ") + juce::String::fromUTF8 (" 사용 중") + axisValue();
    if (text.startsWith ("Saved five-position FIR bank restored"))
        return juce::String::fromUTF8 ("저장된 추적 필터를 불러왔습니다 · 필터 ")
             + cell ("active ") + juce::String::fromUTF8 (" 사용 중");
    if (text.contains ("; applied ") && text.contains ("requests "))
        return juce::String::fromUTF8 ("필터 갱신 요청 ") + integerAfter (text, "requests ")
             + juce::String::fromUTF8 (" · 적용 ") + integerAfter (text, "; applied ")
             + juce::String::fromUTF8 (" · 거부 ") + integerAfter (text, "; rejected ")
             + juce::String::fromUTF8 (" · 실패 ") + integerAfter (text, "; worker failures ");
    if (text.startsWith ("Preamp "))
        return juce::String::fromUTF8 ("프리앰프 ") + text.fromFirstOccurrenceOf ("Preamp ", false, false)
                                                          .upToFirstOccurrenceOf (" |", false, false)
             + juce::String::fromUTF8 (" | 최악의 경우 예상값 ")
             + text.fromFirstOccurrenceOf ("Worst-case estimate ", false, false);
    if (text.startsWith ("Fixed makeup: ") && text.contains (" dB ("))
        return juce::String::fromUTF8 ("음량 보정 ") + text.fromFirstOccurrenceOf (": ", false, false)
                                                            .upToFirstOccurrenceOf (" (", false, false)
             + juce::String::fromUTF8 (text.contains ("limit reached") ? " · 상한에 도달" : "");
    // "Tracking" alone would also match the longer sentences above.
    if (text == "Tracking")
        return juce::String::fromUTF8 ("추적 중");

    const auto known = find (text, entries);
    return known.isNotEmpty() ? known : text;
}
} // namespace xtc::head_tracking
