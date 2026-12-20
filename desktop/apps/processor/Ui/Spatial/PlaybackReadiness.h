#pragma once
#include "Audio/Engine/AudioEngine.h"
#include "Routing/PlaybackOutputState.h"

namespace xtc
{
enum class PlaybackRecoveryAction { none, audioDevices, outputReview, renderer, outputAssignments, audioStatus, project, headphoneConnections, roomMeasurement, headphoneWornMeasurement };
enum class PlaybackMeasurementOwner { none, unknown, room, headphoneWorn };

// UI object identities are control-thread observations, never callback state.
// A busy lease with no positive match must not open a guessed measurement page.
inline PlaybackMeasurementOwner playbackMeasurementOwner(const MeasurementAudioEngine& session,
    const void* room,const void* omni,const void* headphoneWorn)
{
    if(!session.isMeasurementWorkflowBusy())return PlaybackMeasurementOwner::none;
    if(session.isMeasurementWorkflowOwnedBy(headphoneWorn))return PlaybackMeasurementOwner::headphoneWorn;
    if(session.isMeasurementWorkflowOwnedBy(room)||session.isMeasurementWorkflowOwnedBy(omni))return PlaybackMeasurementOwner::room;
    return PlaybackMeasurementOwner::unknown;
}

// Refine only an output-setup hold. Device/fault/Project owners keep priority.
// These are cached authored connections, not a device scan or an approval gate.
inline PlaybackRecoveryAction playbackOutputRecoveryAction(PlaybackRecoveryAction current,
    const PlaybackOutputState& state,int availableOutputs,bool rendererRetryAvailable=false)
{
    if(current!=PlaybackRecoveryAction::outputReview)return current;
    if(availableOutputs<=0)return PlaybackRecoveryAction::audioDevices;
    const auto& bank=state.active();
    const bool headphones=state.selected==PlaybackOutputType::headphones;
    if(headphones&&(bank.headphoneLeft<0||bank.headphoneRight<0
        ||bank.headphoneLeft>=availableOutputs||bank.headphoneRight>=availableOutputs
        ||bank.headphoneLeft==bank.headphoneRight))return PlaybackRecoveryAction::headphoneConnections;
    bool speakers=false;
    for(size_t i=0;i<state.layout.outputChannels.size();++i)
    {
        const auto role=state.layout.outputChannels[i].role;
        speakers|=role==OutputRole::speaker;
        const bool includedAux=(role==OutputRole::lfe&&bank.includeSubs)||(role==OutputRole::tr&&bank.includeTr);
        if(headphones&&includedAux&&((int)i==bank.headphoneLeft||(int)i==bank.headphoneRight))
            return PlaybackRecoveryAction::headphoneConnections;
        if((int)i>=availableOutputs&&(includedAux||(!headphones&&role==OutputRole::speaker)))
            return PlaybackRecoveryAction::audioDevices;
    }
    if(!headphones&&!speakers)return PlaybackRecoveryAction::outputAssignments;
    if(rendererRetryAvailable&&bank.configured&&bank.correctionReviewed)return PlaybackRecoveryAction::renderer;
    return current; // Review, topology, correction and unknown holds remain explicit.
}

inline juce::String playbackRecoveryCaption(PlaybackRecoveryAction action)
{
    switch(action)
    {
        case PlaybackRecoveryAction::outputReview:return juce::String::fromUTF8("출력 설정 확인...");
        case PlaybackRecoveryAction::audioDevices:return juce::String::fromUTF8("오디오 장치 열기...");
        case PlaybackRecoveryAction::renderer:return juce::String::fromUTF8("공간 편집기 열기...");
        case PlaybackRecoveryAction::outputAssignments:return juce::String::fromUTF8("출력 채널 열기...");
        case PlaybackRecoveryAction::audioStatus:return juce::String::fromUTF8("오디오 상태 열기...");
        case PlaybackRecoveryAction::project:return juce::String::fromUTF8("프로젝트 열기...");
        case PlaybackRecoveryAction::headphoneConnections:return juce::String::fromUTF8("헤드폰 채널 설정...");
        case PlaybackRecoveryAction::roomMeasurement:return juce::String::fromUTF8("실내 측정 보기...");
        case PlaybackRecoveryAction::headphoneWornMeasurement:return juce::String::fromUTF8("헤드폰 SUB 측정 보기...");
        case PlaybackRecoveryAction::none:return {};
    }
    return {};
}

// Select navigation from structured snapshots, never from translated status text.
inline PlaybackRecoveryAction playbackRecoveryAction(const RealtimeAudioDiagnostics& d,
    bool projectTransaction,bool callbacksStalled,bool fixedMakeupPending,bool rendererInstalled,
    bool inputDisconnected=false,bool renderBlocked=false,
    PlaybackMeasurementOwner measurement=PlaybackMeasurementOwner::none)
{
    if(renderBlocked)return PlaybackRecoveryAction::audioStatus;
    if(!d.audioRunning||!d.outputRateReady)return PlaybackRecoveryAction::audioDevices;
    if(d.spatialFaultCode||d.outputMatrixFaultCode)return PlaybackRecoveryAction::audioStatus;
    if(projectTransaction)return PlaybackRecoveryAction::project;
    if(measurement==PlaybackMeasurementOwner::room)return PlaybackRecoveryAction::roomMeasurement;
    if(measurement==PlaybackMeasurementOwner::headphoneWorn)return PlaybackRecoveryAction::headphoneWornMeasurement;
    if(measurement==PlaybackMeasurementOwner::unknown)return PlaybackRecoveryAction::audioStatus;
    if(d.playbackOutputHeld)return PlaybackRecoveryAction::outputReview;
    if(d.programSuppressed)return PlaybackRecoveryAction::audioStatus;
    if(callbacksStalled)return PlaybackRecoveryAction::audioDevices;
    if(fixedMakeupPending)return PlaybackRecoveryAction::audioStatus;
    if(inputDisconnected)return PlaybackRecoveryAction::audioDevices;
    if(!rendererInstalled)return PlaybackRecoveryAction::renderer;
    if(d.primaryDevicePeakDb>-150)return PlaybackRecoveryAction::none;
    if(d.spatialWarmupSamples>0||d.outputMatrixWarmupSamples>0)return PlaybackRecoveryAction::audioStatus;
    if(d.inputPeakDb>-150&&d.programBusPeakDb<=-150)return PlaybackRecoveryAction::renderer;
    if(d.programBusPeakDb>-150)return PlaybackRecoveryAction::outputAssignments;
    return PlaybackRecoveryAction::none;
}

class PlaybackCallbackProgress
{
public:
    bool stalled (const RealtimeAudioDiagnostics& d, std::uint32_t now) noexcept
    {
        if (!d.audioRunning) { observed = false; return false; }
        if (!observed || d.callbackCount != count)
        { observed = true; count = d.callbackCount; changedMs = now; return false; }
        return (std::uint32_t) (now - changedMs) >= 1000;
    }
private:
    bool observed = false;
    std::uint64_t count = 0;
    std::uint32_t changedMs = 0;
};
// Snapshot interpretation only. No device queries, audio control or peak inference
// beyond the independently sampled software taps published by the Engine.
inline juce::String playbackReadiness (const RealtimeAudioDiagnostics& d, bool projectTransaction,
    bool callbacksStalled = false, bool fixedMakeupPending = false)
{
    if (!d.audioRunning) return juce::String::fromUTF8("출력 장치가 멈췄습니다. 실제 재생은 확인되지 않았습니다.");
    if (!d.outputRateReady) return juce::String::fromUTF8("출력 차단: 환경 설정에서 48 kHz 장치를 선택하세요.");
    if (d.spatialFaultCode || d.outputMatrixFaultCode)
        return juce::String::fromUTF8("재생 오류: 공간 처리 ") + juce::String(d.spatialFaultCode)
            + juce::String::fromUTF8("; 출력 배분 ") + juce::String(d.outputMatrixFaultCode) + ".";
    if (projectTransaction) return juce::String::fromUTF8("재생 보류: 프로젝트의 필터와 출력 경로를 복원하고 있습니다.");
    if(d.playbackOutputHeld)return juce::String::fromUTF8("선택한 출력 설정 적용 대기 중");
    if (d.programSuppressed) return juce::String::fromUTF8("재생 보류: 음원 신호가 억제되었습니다. 진행 중인 측정이나 XTC 전환을 확인하세요.");
    if (callbacksStalled) return juce::String::fromUTF8("출력 처리가 1초 이상 진행되지 않았습니다. 표시된 피크는 이전 값입니다. 환경 설정에서 출력 장치를 확인하세요.");
    if (fixedMakeupPending) return juce::String::fromUTF8("고정 레벨 보상 게인 계산 중");
    // A replacement may warm while the previous graph keeps playing. Delivery
    // takes precedence over warmup; do not diagnose that normal state as silence.
    if (d.primaryDevicePeakDb > -150)
        return juce::String::fromUTF8("신호가 소프트웨어 출력 버퍼에 도달했습니다. 실제 장치 연결과 소리는 별도로 확인해야 합니다.")
            + juce::String(d.spatialWarmupSamples > 0 || d.outputMatrixWarmupSamples > 0 ? juce::String::fromUTF8(" 교체 필터를 예열하고 있습니다.") : "");
    if (d.spatialWarmupSamples > 0 || d.outputMatrixWarmupSamples > 0)
        return juce::String::fromUTF8("재생 준비 중 · 출력 필터 예열");
    if (d.inputPeakDb > -150 && d.programBusPeakDb <= -150)
        return juce::String::fromUTF8("입력은 감지되지만 현재 관측에서 입력·공간 처리 진입 후 음원 신호가 없습니다. 입력 음소거·음량과 적용된 필터를 확인하세요.");
    if (d.programBusPeakDb > -150)
        return juce::String::fromUTF8("음원 신호는 감지되지만 현재 관측에서 소프트웨어 출력 버퍼에 신호가 없습니다. 공간·출력 배분과 출력 음소거를 확인하세요.");
    return juce::String::fromUTF8("출력 장치 동작 중 · 입력 신호 대기");
}
}
