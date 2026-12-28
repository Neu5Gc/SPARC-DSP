#pragma once
#include "JuceIncludes.h"
#include <string_view>

namespace xtc::ui::korean
{
// Display-only vocabulary. Never pass persisted keys, IDs or file paths here.
inline juce::String text(juce::String value)
{
    static const std::pair<const char*,const char*> phrases[] = {
        {"Original response", "원본 응답"},
        {"Estimate response", "예측 응답"},
        {"Ipsilateral Response Error", "동측 응답 오차"},
        {"Cross/Direct Ratio", "교차음 / 직접음 비율"},
        {"Maximum Coloration", "최대 음색 변화"},
        {"Filter Gain", "필터 게인"},
        {"Generator Regularization", "생성기 정규화"},
        {"Static Solver Regularization", "정적 해법 정규화"},
        {"Speaker Row Diagnostics", "스피커 행 진단"},
        {"Raw Filter H", "원시 필터 H"},
        {"Installed FIR impulse", "적용된 FIR 임펄스"},
        {"Installed FIR RMS envelope", "적용된 FIR RMS 포락선"},

        {"Filter type", "필터 형식"},
        {"Matrix and target", "행렬·목표"},
        {"MIMO upper transition (Hz)", "MIMO 상한 전환 (Hz)"},
        {"Correction lower edge (Hz)", "보정 하한 (Hz)"},
        {"Target bass roll-off (Hz)", "목표 저역 롤오프 (Hz)"},
        {"Regularization", "정규화"},
        {"Timing", "타이밍"},
        {"Baked reference delay (48 kHz samples)", "필터에 포함된 기준 지연 (48 kHz 샘플)"},
        {"New processing buffer budget (48 kHz samples)", "새 처리 버퍼 한도 (48 kHz 샘플)"},
        {"Total added delay limit (48 kHz samples)", "총 추가 지연 한도 (48 kHz 샘플)"},
        {"Helper path additional delay (ms)", "보조 경로 추가 지연 (ms)"},
        {"Drive limits", "구동 한도"},
        {"Helper isolation", "보조 경로 분리"},
        {"Coherent row sum limit (dB)", "위상 일치 행 합산 한도 (dB)"},
        {"Individual path limit (dB)", "개별 경로 한도 (dB)"},
        {"Helper path limit (dB)", "보조 경로 한도 (dB)"},
        {"Helper stop-band limit (dB)", "보조 저지 대역 한도 (dB)"},
        {"FIR / IIR realization", "FIR / IIR 구현"},
        {"FIR basis count", "FIR 기저 개수"},
        {"FIR basis spacing (samples)", "FIR 기저 간격 (샘플)"},
        {"Correction low-pass taps", "보정 저역통과 탭 수"},
        {"Parallel IIR sections", "병렬 IIR 섹션 수"},
        {"IIR pole placement", "IIR 극점 배치"},
        {"Maximum IIR decay (ms)", "최대 IIR 감쇠 시간 (ms)"},
        {"Direct sound EQ", "직접음 EQ"},
        {"Include direct-sound EQ", "직접음 EQ 포함"},
        {"Maximum EQ boost (dB)", "최대 EQ 부스트 (dB)"},
        {"Maximum EQ cut (dB)", "최대 EQ 감쇄 (dB)"},
        {"Direct EQ lower edge (Hz)", "직접음 EQ 하한 (Hz)"},
        {"Direct EQ upper edge (Hz)", "직접음 EQ 상한 (Hz)"},
        {"Direct EQ FIR taps", "직접음 EQ FIR 탭 수"},
        {"Direct EQ IIR sections", "직접음 EQ IIR 섹션 수"},
        {"Joint direct PEQ refinement", "직접음 PEQ 공동 정밀화"},
        {"Early / late objectives", "초기·후기 최적화 목표"},
        {"Early window start from arrival (ms)", "도달 후 초기 창 시작 (ms)"},
        {"Early window end (ms)", "초기 창 끝 (ms)"},
        {"Late window start (ms)", "후기 창 시작 (ms)"},
        {"Late window end (ms)", "후기 창 끝 (ms)"},
        {"Early window objective weight", "초기 창 목표 가중치"},
        {"Late window objective weight", "후기 창 목표 가중치"},
        {"Position protection", "위치 보호"},
        {"Normalize objective across measured positions", "측정 위치 간 목표 정규화"},
        {"Protect worst training position", "가장 불리한 학습 위치 보호"},
        {"Maximum position regression (dB)", "위치별 최대 악화 (dB)"},
        {"Solver", "해법"},
        {"ADMM penalty", "ADMM 페널티"},
        {"Maximum solver iterations", "최대 반복 횟수"},
        {"Solver stopping tolerance", "해법 종료 허용 오차"},
        {"Acceptance criteria", "승인 기준"},
        {"Maximum magnitude RMS error (dB)", "최대 크기 RMS 오차 (dB)"},
        {"Maximum phase RMS error (degrees)", "최대 위상 RMS 오차 (도)"},
        {"Maximum position worsening (dB)", "최대 위치 악화 (dB)"},
        {"Maximum direct EQ RMS error (dB)", "최대 직접음 EQ RMS 오차 (dB)"},

        {"No installed Renderer", "적용된 공간 처리 없음"},
        {"No pending changes", "변경 없음"},
        {"Changes not applied; review Renderer", "미적용 변경 · 공간 편집기에서 검토"},
        {"Switching to prepared filters", "준비된 필터로 전환 중"},
        {"Preparing changes; installed filters retained", "변경 준비 중 · 기존 필터 유지"},
        {"Preparing the first Renderer", "첫 공간 필터 준비 중"},
        {"New setup failed; installed filters retained. Review / retry in Renderer.", "새 설정 준비 실패 · 기존 필터 유지. 공간 편집기에서 검토·재시도하세요."},
        {"Preparation failed; no installed Renderer. Review / retry in Renderer.", "준비 실패 · 적용된 공간 필터 없음. 공간 편집기에서 검토·재시도하세요."},
        {"Speakers", "스피커"}, {"Headphones", "헤드폰"},
        {"Playback: ", "재생: "}, {"Installed: ", "현재 적용: "},
        {"Editing: ", "편집 중: "}, {"Spatial bypass", "공간 처리 우회"},
        {"Renderer muted", "공간 출력 음소거"}, {"Runtime fault - open Audio Status", "실행 오류 · 오디오 상태 확인"},
        {"Preparing changes", "변경 준비 중"}, {"Changes not applied", "미적용 변경"},
        {"New setup failed", "새 설정 준비 실패"}, {"Transitioning", "전환 중"},
        {"Speaker Virtualization", "가상 스피커"}, {"Multichannel speakers", "다채널 스피커"},
        {"Stereo", "스테레오"}, {"Headphone correction", "헤드폰 보정"},
        {"No installed Renderer path. Choose processing and prepare its filters.", "적용된 경로 없음 · 처리 방식을 선택하고 필터를 준비하세요."},
        {"Input / programme gain", "입력 / 프로그램 게인"}, {"Output routing / RC", "출력 배분 / 보정"}, {"Hardware", "장치"},
        {"Choose and review this output's device/channels, then use Review output setup in Playback.", "이 출력의 장치·채널을 지정한 뒤 ‘출력 설정 검토’를 완료하세요."},
        {"Output devices/channels changed. Check their connections, then use Review output setup in Playback.", "출력 장치·채널이 변경되었습니다. 연결을 확인하고 출력 설정을 다시 검토하세요."},
        {"Review the correction settings, then use Review output setup in Playback.", "보정 설정을 확인한 뒤 출력 설정을 검토하세요."},
        {"An included output is unavailable. Reconnect its device or exclude SUB/TR in Playback.", "포함된 출력을 사용할 수 없습니다. 장치를 다시 연결하거나 재생에서 SUB/TR을 제외하세요."},
        {"Choose two different headphone output channels in Preferences.", "장치·환경에서 서로 다른 헤드폰 좌·우 채널을 선택하세요."},
        {"Assign the speaker outputs in Room Correction > Output assignments.", "출력·보정의 ‘출력 채널 지정’에서 스피커 출력을 배정하세요."}
    };
    for (const auto& phrase : phrases)
        if (value == phrase.first) return juce::String::fromUTF8(phrase.second);
    // Stable presentation prefixes, leaving technical detail intact.
    for (const auto& phrase : phrases)
        if (std::string_view{phrase.first}.ends_with(": ") && value.startsWith(phrase.first))
            return juce::String::fromUTF8(phrase.second) + value.substring((int)juce::String(phrase.first).length());
    return value;
}
}
