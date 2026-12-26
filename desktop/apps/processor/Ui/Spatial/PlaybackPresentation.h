#pragma once
#include "Spatialization/SpatialConfiguration.h"
#include "Ui/Xtc/XtcSessionStatus.h"

namespace xtc
{
// Pure, bounded presentation: never serialise drafts or inspect FIR coefficients.
struct PlaybackPresentation { juce::String title, detail, signalPath, installedText, changeText; std::uint64_t editRevision=0; juce::String mutedReason; };
// Only structured observations drive these labels. Fault values remain in the
// diagnostics report; input loss does not establish the cause of a graph fault.
inline juce::String playbackRuntimeProblem(int spatialFault,int matrixFault=0)
{
    juce::String result;
    if(spatialFault==2)result=juce::String::fromUTF8("출력 배정 불일치가 감지되어 공간 출력이 보류되어 있습니다.");
    else if(spatialFault!=0)result=juce::String::fromUTF8("공간 처리 실행 중 오류가 감지되었습니다.");
    if(matrixFault!=0)
    {
        if(result.isNotEmpty())result+="\n";
        result+=matrixFault==2?juce::String::fromUTF8("출력 배분 변경에 실패해 이전 경로를 복원했습니다.")
            :juce::String::fromUTF8("새 출력 배분을 처리하는 중 오류가 감지되었습니다.");
    }
    return result;
}
struct PlaybackProblemFacts
{
    bool inputDisconnected=false,inputBlocked=false,outputRunning=true,outputRateReady=true;
    bool callbacksStalled=false,headphonesUnmapped=false,headphonesLost=false,preparationFailed=false,rendererInstalled=false,draftUnapplied=false;
    int spatialFault=0,matrixFault=0;
    bool mat21Muted=false;
    juce::String missingFilter; // names the file playback waits for
    juce::String speakerXtcMuted; // PlaybackPresentation::mutedReason
};
struct PlaybackProblemText {juce::String headline,detail;};
inline PlaybackProblemText playbackProblemText(const PlaybackProblemFacts& f)
{
    PlaybackProblemText p;const auto fault=playbackRuntimeProblem(f.spatialFault,f.matrixFault);
    if(f.inputDisconnected){p.headline=juce::String::fromUTF8("입력 장치 연결 끊김");p.detail=juce::String::fromUTF8("SPARC Virtual AVR 입력이 연결되지 않았습니다.");}
    else if(f.mat21Muted){p.headline=juce::String::fromUTF8("MAT 2.1 수신 · 음소거");p.detail=juce::String::fromUTF8("Windows 입력을 다채널 PCM으로 변경하고 재생을 다시 시작하세요.");}
    else if(f.inputBlocked){p.headline=juce::String::fromUTF8("입력 렌더링 보류");p.detail=juce::String::fromUTF8("현재 입력을 렌더링할 수 없어 입력 재생이 보류되었습니다.");}
    else if(!f.outputRunning){p.headline=juce::String::fromUTF8("출력 장치 정지");p.detail=juce::String::fromUTF8("출력 오디오 장치가 동작하지 않습니다.");}
    else if(!f.outputRateReady){p.headline=juce::String::fromUTF8("출력 형식 불일치");p.detail=juce::String::fromUTF8("현재 출력이 필요한 48 kHz 형식으로 준비되지 않았습니다.");}
    else if(f.missingFilter.isNotEmpty()){p.headline=juce::String::fromUTF8("필터 파일 없음 · 재생 보류");p.detail=f.missingFilter;return p;}
    else if(f.spatialFault==2)p.headline=juce::String::fromUTF8("출력 배정 변경 · 공간 필터 재적용 필요");
    else if(f.spatialFault!=0)p.headline=juce::String::fromUTF8("공간 처리 실행 오류");
    else if(f.matrixFault!=0)p.headline=juce::String::fromUTF8("출력 배분 변경 실패");
    else if(f.callbacksStalled){p.headline=juce::String::fromUTF8("출력 처리 응답 없음");p.detail=juce::String::fromUTF8("출력 처리가 1초 이상 진행되지 않았습니다. 표시된 피크는 이전 값입니다.");}
    else if(f.headphonesUnmapped){p.headline=juce::String::fromUTF8("헤드폰 좌우 출력 미배정");p.detail=juce::String::fromUTF8("서로 다른 장치 출력에 헤드폰 왼쪽·오른쪽 배정이 완료되지 않았습니다.");}
    else if(f.headphonesLost){p.headline=juce::String::fromUTF8("헤드폰 출력 연결 안 됨");p.detail=juce::String::fromUTF8("헤드폰에 배정한 출력이 현재 장치에 없습니다.");}
    else if(f.speakerXtcMuted.isNotEmpty()){p.headline=juce::String::fromUTF8("스피커 출력 음소거");p.detail=f.speakerXtcMuted;}
    else if(f.preparationFailed){p.headline=f.draftUnapplied?juce::String::fromUTF8("새 재생 설정 준비 실패"):juce::String::fromUTF8("마지막 준비·적용 실패");p.detail=f.rendererInstalled?juce::String::fromUTF8("마지막 시도가 완료되지 않았습니다. 기존 공간 필터는 유지됩니다."):juce::String::fromUTF8("마지막 시도가 완료되지 않았으며 적용된 공간 필터가 없습니다.");}
    if(fault.isNotEmpty()){if(p.detail.isNotEmpty())p.detail+="\n";p.detail+=fault;}
    return p;
}
inline juce::String installedSignalPath (const spatial::SpatialConfiguration* c)
{
    if (!c) return juce::String::fromUTF8("적용된 공간 처리 경로가 없습니다. 처리 방식을 고르고 필터를 준비하세요.");
    const auto input = juce::String(juce::String::fromUTF8("입력 / 음원 게인 -> "));
    const auto output = juce::String(juce::String::fromUTF8(" -> 출력 배분 / 실내 보정 -> 장치"));
    if (c->spatialBypassed)
        return input + (c->destination == spatial::RenderDestination::headphones
            ? juce::String::fromUTF8("PCM FL / FR (공간 처리 우회)") : juce::String::fromUTF8("이름별 PCM 채널 (공간 처리 우회)"))
            + (c->destination == spatial::RenderDestination::headphones && c->rawHeadphoneEqEnabled ? juce::String::fromUTF8(" -> 헤드폰 EQ") : "") + output;
    if (c->stereoXtc)
        return input + (c->destination == spatial::RenderDestination::headphones
            ? juce::String::fromUTF8("FL / FR -> 가상 스피커 BRIR + XTC") : juce::String::fromUTF8("FL / FR -> 스피커 XTC"))
            + (c->destination == spatial::RenderDestination::headphones && c->rawHeadphoneEqEnabled ? juce::String::fromUTF8(" -> 헤드폰 EQ") : "") + output;
    if(c->destination==spatial::RenderDestination::headphones&&c->rendererMode==spatial::RendererMode::direct&&!c->stereoListening)
        return juce::String::fromUTF8("저장된 헤드폰 + BED 직접 출력은 유효하지 않습니다. 적용 상태를 확인하고 유효한 공간 처리 방식을 선택하세요.");
    if (c->rendererMode == spatial::RendererMode::direct)
        return input + (c->stereoListening ? juce::String::fromUTF8("PCM FL / FR 직접 출력") : juce::String::fromUTF8("BED·객체 -> 실제 스피커 렌더링")) + output;
    return input + (c->destination == spatial::RenderDestination::headphones
        ? juce::String(juce::String::fromUTF8("장면 -> 가상 음장 / 두 귀 다운믹스")) + (spatial::isVirtualXtc(*c) ? juce::String::fromUTF8(" -> 가상 스피커 BRIR + XTC") : juce::String{}) + (c->rawHeadphoneEqEnabled ? juce::String::fromUTF8(" -> 헤드폰 EQ") : "")
        : juce::String(juce::String::fromUTF8("장면 -> 스피커 렌더링")) + (spatial::rendererUsesXtc(*c) ? " + XTC" : "")) + output;
}
inline juce::String playbackModeName (const spatial::SpatialConfiguration& c)
{
    if(c.spatialBypassed)return juce::String::fromUTF8("공간 우회 / 이름별 PCM > 출력 보정");
    if(c.stereoXtc)return c.destination==spatial::RenderDestination::headphones?juce::String::fromUTF8("스테레오 XTC / 가상 FL FR > 헤드폰"):juce::String::fromUTF8("스테레오 XTC / FL FR 스피커");
    if(c.destination==spatial::RenderDestination::headphones&&c.rendererMode==spatial::RendererMode::direct&&!c.stereoListening)return juce::String::fromUTF8("저장된 헤드폰 경로 · 유효한 공간 처리 선택 필요");
    if(c.rendererMode==spatial::RendererMode::direct)return c.stereoListening?juce::String::fromUTF8("스테레오"):juce::String::fromUTF8("일반 스피커 / BED·객체 / 룸 보정");
    if(c.rendererMode==spatial::RendererMode::xtcOnly)return c.stereoListening?juce::String::fromUTF8("스테레오 / 스테레오 XTC"):juce::String::fromUTF8("XTC 단독 (기존 방식)");
    if(spatial::isVirtualXtc(c))return juce::String::fromUTF8("헤드폰 가상 XTC / 다채널·객체 다운믹스");
    if(c.field.enabled)return c.destination==spatial::RenderDestination::speakers?(spatial::rendererUsesXtc(c)?juce::String::fromUTF8("공간 / 스피커 XTC"):juce::String::fromUTF8("공간 / 스피커")):juce::String::fromUTF8("공통 음장 > 헤드폰");
    if (c.destination == spatial::RenderDestination::speakers) return juce::String::fromUTF8("스테레오 XTC");
    return juce::String::fromUTF8("가상 스피커");
}
inline juce::String virtualSpeakerProcessingName (const spatial::SpatialConfiguration& c)
{
    juce::ignoreUnused (c);
    return juce::String::fromUTF8("헤드폰 보정");
}
inline PlaybackPresentation makePlaybackPresentation (
    const spatial::SpatialConfiguration& draft, const spatial::SpatialConfiguration* installed,
    bool enabled, int fault, bool transition, bool preparing,
    const juce::String& preparationDetail, const XtcSessionStatus& xtc, bool unappliedSettings = false, bool preparationFailed = false)
{
    PlaybackPresentation p;
    // The engine keeps a scene silent while its XTC filter is missing or replaced.
    const bool muted = installed && enabled && fault == 0 && spatial::rendererUsesXtc (*installed)
        && xtc.playback == XtcPlayback::muted;
    if (muted) p.mutedReason = xtc.mutedReason;
    p.signalPath = installedSignalPath (installed);
    p.title = fault==2 ? juce::String::fromUTF8("재생: 출력 배정 변경 · 공간 필터 재적용 필요")
        : fault != 0 ? juce::String::fromUTF8("재생: 공간 처리 실행 오류")
        : !installed ? juce::String::fromUTF8("재생: 적용된 공간 처리 없음")
        : !enabled ? juce::String::fromUTF8("재생: 공간 처리 음소거")
        : muted ? juce::String::fromUTF8("재생: 스피커 출력 음소거 · ") + playbackModeName (*installed)
        : juce::String::fromUTF8("재생: ") + playbackModeName (*installed);
    if(preparationFailed)p.title+=unappliedSettings?juce::String::fromUTF8(" | 새 설정 준비 실패"):juce::String::fromUTF8(" | 마지막 준비·적용 실패");
    else if (transition) p.title += juce::String::fromUTF8(" | 전환 중");
    else if (preparing) p.title += juce::String::fromUTF8(" | 변경 준비 중");
    else if (unappliedSettings) p.title += juce::String::fromUTF8(" | 미적용 변경 있음");
    if (installed)
    {
        p.detail = juce::String::fromUTF8("적용됨: ") + playbackModeName (*installed);
        if (installed->destination == spatial::RenderDestination::headphones && installed->rawHeadphoneEqEnabled)
            p.detail += " / " + virtualSpeakerProcessingName (*installed);
        if (spatial::rendererUsesXtc(*installed))
            p.detail += xtc.hasInstalledFilters ? " / " + xtc.installedModeName
                + juce::String::fromUTF8(" (공간 처리에 포함)") : juce::String::fromUTF8(" / 적용된 XTC 설계 없음");
    }
    else p.detail = juce::String::fromUTF8("채널 배분은 사용할 수 있습니다. 소스와 처리 방식을 선택하세요.");
    const bool differentMode = !installed || draft.rendererMode != installed->rendererMode || draft.destination != installed->destination
        || draft.spatialBypassed!=installed->spatialBypassed || draft.stereoXtc!=installed->stereoXtc
        || draft.stereoListening!=installed->stereoListening || draft.speakerXtcEnabled!=installed->speakerXtcEnabled
        || draft.headphoneRoom.mode != installed->headphoneRoom.mode || draft.enabled != installed->enabled;
    if (differentMode) p.detail += juce::String::fromUTF8(" | 편집 중: ") + playbackModeName (draft)
        + (draft.destination == spatial::RenderDestination::headphones && draft.rawHeadphoneEqEnabled
            ? " / " + virtualSpeakerProcessingName(draft) : juce::String())
        + (draft.enabled ? "" : juce::String::fromUTF8(" (음소거)"));
    else if(unappliedSettings && !muted) p.detail += juce::String::fromUTF8(" | 설정 편집 중 · 재생은 기존 적용 필터 사용");
    if (draft.destination == spatial::RenderDestination::speakers &&
        (xtc.preparing || xtc.queued || xtc.transitioning || xtc.needsUpdate))
        p.detail += "\nXTC: " + xtc.stateText + ". " + xtc.detail;
    if (preparationDetail.isNotEmpty()) p.detail += "\n" + preparationDetail;
    p.installedText=installed?playbackModeName(*installed):juce::String::fromUTF8("적용된 공간 처리 없음");
    p.changeText=muted?juce::String::fromUTF8("스피커 출력 음소거")+(preparationFailed?juce::String::fromUTF8(" · 새 설정 준비 실패"):transition||preparing?juce::String::fromUTF8(" · 새 필터 준비 중"):juce::String())
        :preparationFailed?(installed?(unappliedSettings?juce::String::fromUTF8("새 설정 준비 실패 · 기존 필터 유지"):juce::String::fromUTF8("마지막 준비·적용 실패 · 기존 필터 유지")):juce::String::fromUTF8("준비 실패 · 적용된 공간 필터 없음"))
        :transition?juce::String::fromUTF8("준비된 필터로 전환 중")
        :preparing?(installed?juce::String::fromUTF8("변경 준비 중 · 기존 필터 유지"):juce::String::fromUTF8("첫 공간 필터 준비 중"))
        :unappliedSettings||differentMode?juce::String::fromUTF8("미적용 변경 있음"):juce::String::fromUTF8("변경 없음");
    if(p.mutedReason.isNotEmpty())p.detail=p.mutedReason+"\n"+p.detail;
    const auto runtimeProblem=playbackRuntimeProblem(fault);
    if(runtimeProblem.isNotEmpty())p.detail=runtimeProblem+"\n"+p.detail;
    p.detail=p.changeText+"\n"+p.detail;
    return p;
}
}
