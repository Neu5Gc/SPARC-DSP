#include "AudioStatusComponent.h"
#include "PlatformText.h"
#include "UiTheme.h"
#include "HeadTracking/TrackingMessageText.h"
#include "Ui/Spatial/PlaybackReadiness.h"
#include <cmath>
#include <algorithm>

namespace xtc
{
namespace
{
juce::String samples(int count,double rate)
{
    if(count<0||!std::isfinite(rate)||rate<=0)return juce::String::fromUTF8("확인 불가");
    return juce::String(1000.0*count/rate,2)+" ms ("+juce::String(count)+juce::String::fromUTF8(" 샘플)");
}
juce::String milliseconds(double value)
{return std::isfinite(value)&&value>=0?juce::String(value,3)+" ms":juce::String(juce::String::fromUTF8("확인 불가"));}
juce::String decibels(double value)
{return std::isfinite(value)?juce::String(value,1)+" dB":juce::String(juce::String::fromUTF8("확인 불가"));}
juce::String peak(float value)
{return !std::isfinite(value)?juce::String::fromUTF8("유효하지 않음"):value<=-150.0f?"-inf dBFS":juce::String(value,1)+" dBFS";}
}

AudioStatusComponent::AudioStatusComponent(AudioEngine& source):engine(source)
{
    setComponentID("audioStatus");addAndMakeVisible(viewport);viewport.setViewedComponent(&content,false);
    viewport.setScrollBarsShown(true,true);
    content.addAndMakeVisible(copyButton);ui::styleSecondaryButton(copyButton);copyButton.setComponentID("audioStatus.copy");
    copyButton.onClick=[this]{juce::SystemClipboard::copyTextToClipboard(diagnosticText());};
    content.addAndMakeVisible(advancedButton);ui::styleSecondaryButton(advancedButton);
    advancedButton.setComponentID("audioStatus.advanced");
    advancedButton.setClickingTogglesState(true);
    advancedButton.onClick=[this]{setAdvancedExpanded(advancedButton.getToggleState());};
    content.addChildComponent(inputSettingsButton);
    inputSettingsButton.setComponentID("audioStatus.openInputSettings");
    inputSettingsButton.onClick=[this]{if(!ui::usesCanonicalNavigation(*this)&&onOpenInputSettings)onOpenInputSettings();};
    const auto add=[&](juce::Label& label,const juce::String& id)
    {
        content.addAndMakeVisible(label);label.setComponentID(id);
        label.setColour(juce::Label::textColourId,ui::textColour());label.setFont(juce::FontOptions(16.0f));
        label.setJustificationType(juce::Justification::topLeft);
    };
    add(inputStatus,"audioStatus.input");add(outputStatus,"audioStatus.output");
    add(inputDetails,"audioStatus.inputDetails");add(help,"audioStatus.help");add(callback,"audioStatus.callback");add(signal,"audioStatus.signal");
    add(transport,"audioStatus.transport");add(loopback,"audioStatus.loopback");add(warmup,"audioStatus.warmup");add(gain,"audioStatus.gain");
    add(flow,"audioStatus.flow");add(gates,"audioStatus.gates");
    add(readiness,"audioStatus.readiness");
    add(trim,"audioStatus.trim");add(health,"audioStatus.health");add(history,"audioStatus.history");add(footnote,"audioStatus.footnote");
    inputStatus.setFont(juce::FontOptions(18.0f,juce::Font::bold));
    outputStatus.setFont(juce::FontOptions(18.0f,juce::Font::bold));
    help.setText(juce::String::fromUTF8("입력 연결과 출력 처리 상태를 따로 확인합니다."),juce::dontSendNotification);
    help.setTooltip(juce::String::fromUTF8("입력 장치와 연결은 왼쪽 ‘장치·환경 설정’에서 선택할 수 있습니다."));
    inputStatus.setTooltip(help.getTooltip());
    const juce::String names[]{juce::String::fromUTF8("렌더러 / 음원 배치"),juce::String::fromUTF8("렌더러 / 음장"),juce::String::fromUTF8("렌더러 / 출력 매핑"),juce::String::fromUTF8("렌더러 / 헤드폰 보정"),juce::String::fromUTF8("렌더러 / 스피커 XTC"),juce::String::fromUTF8("룸 / 컨볼루션·라우팅"),juce::String::fromUTF8("룸 / 장치 처리")};
    const juce::String headings[]{juce::String::fromUTF8("처리 구성 요소"),juce::String::fromUTF8("상태"),juce::String::fromUTF8("컨볼루션 / 기준 지연"),juce::String::fromUTF8("블록당 CPU"),juce::String::fromUTF8("샘플 피크")};
    for(size_t column=0;column<headers.size();++column)
    {
        add(headers[column],"audioStatus.header."+juce::String((int)column));headers[column].setFont(juce::FontOptions(16.0f,juce::Font::bold));
        headers[column].setText(headings[column],juce::dontSendNotification);
    }
    for(size_t row=0;row<rows.size();++row)for(size_t column=0;column<rows[row].size();++column)
    {
        add(rows[row][column],"audioStatus.stage."+juce::String((int)row)+"."+juce::String((int)column));
        if(column==0)rows[row][column].setText(names[row],juce::dontSendNotification);
    }
    footnote.setText(juce::String::fromUTF8("포함: 통합 Scene + EQ에서 처리하며 개별 시간·피크는 측정하지 않습니다. 컨볼루션·기준 지연은 FIR/IIR의 주파수별 군지연을 제외합니다. C/D는 분할 지연만, 최종 출력은 주 전송 지연만 표시하며 추가 출력 DSP 지연은 알 수 없습니다. 주 장치 버퍼 피크는 소프트웨어 전달만 확인하며 DAC·헤드폰의 실제 소리를 보장하지 않습니다. 드라이버·버퍼 수치는 추정값이며 실측 종단 간 지연이 아닙니다. 값은 독립적으로 수집해 인접 블록일 수 있으며 단계별 CPU 합계는 전체 콜백과 다를 수 있습니다."),juce::dontSendNotification);
    updateReadout({});
    setAdvancedExpanded(false);
}
AudioStatusComponent::~AudioStatusComponent(){stopTimer();viewport.setViewedComponent(nullptr,false);}
void AudioStatusComponent::put(juce::Label& label,const juce::String& value)
{
    if(label.getText()!=value){label.setText(value,juce::dontSendNotification);++presentationRevision;}
}
void AudioStatusComponent::updateReadout(const RealtimeAudioDiagnostics& value)
{
    const auto mode=engine.getInputSourceMode();
    updateReadoutSnapshot(value,mode,mode==ProcessorInputSourceMode::virtualAvr?engine.getVirtualAvrDiagnostics():avr::Diagnostics{},
        (mode==ProcessorInputSourceMode::wasapiSystemLoopback||mode==ProcessorInputSourceMode::wasapiPhysicalInput)
            ?engine.getLoopbackCaptureDiagnostics():LoopbackCaptureDiagnostics{},engine.getActiveInputChannelCount());
}
void AudioStatusComponent::updateReadoutSnapshot(const RealtimeAudioDiagnostics& value,ProcessorInputSourceMode mode,
    const avr::Diagnostics& input,const LoopbackCaptureDiagnostics& capture,int activeInputChannels)
{
    const auto previousRevision=presentationRevision;
    const bool haveCallback=value.sampleRateHz>0&&std::isfinite(value.sampleRateHz)&&value.callbackBudgetMs>0;
    const double filterRate=48000.0;
    put(callback,haveCallback?juce::String::fromUTF8("콜백 CPU ")+milliseconds(value.callbackDurationMs)+juce::String::fromUTF8(" / 허용 시간 ")+milliseconds(value.callbackBudgetMs)
        +(value.callbackLate?juce::String::fromUTF8("  |  시간 초과"):juce::String::fromUTF8("  |  최근 블록 허용 시간 이내"))+juce::String::fromUTF8("  |  장치 ")+juce::String(value.sampleRateHz,0)+" Hz"
        +juce::String::fromUTF8("\n장치 시작 이후: 최대 콜백 ")+milliseconds(value.callbackMaximumMs)+juce::String::fromUTF8(" | 시간 초과 ")+juce::String((juce::int64)value.callbackLateCount)+juce::String::fromUTF8("회")
        :juce::String::fromUTF8("콜백 데이터 대기 중입니다. 콜백 CPU와 장치 샘플레이트 추정값이 없습니다."));
    const int spatialTransport=std::max(0,value.spatialLatencySamples-value.spatialReferenceSamples-value.spatialPluginLatencySamples);
    put(signal,juce::String::fromUTF8("공간 경로 합계 ")+samples(value.spatialLatencySamples,filterRate)
        +juce::String::fromUTF8("\n필터 기준 지연 ")+samples(value.spatialReferenceSamples,filterRate)
        +juce::String::fromUTF8("  +  처리 경로 ")+samples(spatialTransport,filterRate)
        +juce::String::fromUTF8("  +  플러그인 ")+samples(value.spatialPluginLatencySamples,filterRate));
    put(transport,juce::String::fromUTF8("공통 출력 재생 지연: ")+samples(value.commonPresentationFrames,value.sampleRateHz)
        +juce::String::fromUTF8("  |  주 출력 추가 전송 지연: ")+samples(value.primaryTransportDelayFrames,value.sampleRateHz)
        +juce::String::fromUTF8("\n주 버퍼 ")+juce::String(value.lastPrimaryBufferFrames)+juce::String::fromUTF8(" 프레임; 드라이버 보고 ")+samples(value.lastPrimaryDriverLatencyFrames,value.sampleRateHz));
    put(loopback,value.loopbackActive?juce::String::fromUTF8("루프백 사용 중  |  버퍼 ")+milliseconds(value.loopbackBufferedMs)+juce::String::fromUTF8(" / 목표 ")+milliseconds(value.loopbackTargetMs)
        :juce::String::fromUTF8("루프백을 사용하지 않습니다. 활성 루프백 버퍼 지연은 여기에 포함되지 않습니다."));
    put(warmup,juce::String::fromUTF8("남은 예열: 공간 ")+samples(value.spatialWarmupSamples,filterRate)+juce::String::fromUTF8("; 출력 라우팅 ")+samples(value.outputMatrixWarmupSamples,filterRate)
        +(value.spatialTransitionActive?juce::String::fromUTF8("  |  전환 중"):juce::String::fromUTF8("  |  공간 전환 없음")));
    put(gain,juce::String::fromUTF8("적용된 공간 게인 ")+decibels(value.spatialGainDb)+juce::String::fromUTF8("  |  필터 헤드룸 추정 ")+decibels(value.spatialHeadroomDb));
    put(flow,juce::String::fromUTF8("신호 피크: 입력 ")+peak(value.inputPeakDb)+juce::String::fromUTF8(" | 프로그램 ")+peak(value.programBusPeakDb)
        +(value.unifiedScene?juce::String::fromUTF8(" | 렌더러 전송 "):juce::String::fromUTF8(" | XTC 이후 "))+peak(value.postXtcPeakDb)
        +juce::String::fromUTF8("\nDSP 출력 (전송 전) ")+peak(value.renderedOutputPeakDb)
        +juce::String::fromUTF8(" | 주 장치 버퍼 (전송 후) ")+peak(value.primaryDevicePeakDb));
    put(gates,juce::String::fromUTF8("장치 ")+juce::String(value.audioRunning?juce::String::fromUTF8("실행 중"):juce::String::fromUTF8("중지"))
        +juce::String::fromUTF8(" | 48 kHz 출력 ")+juce::String(value.outputRateReady?juce::String::fromUTF8("준비됨"):juce::String::fromUTF8("차단됨"))
        +juce::String::fromUTF8(" | 프로그램 억제 ")+juce::String(value.programSuppressed?juce::String::fromUTF8("켜짐"):juce::String::fromUTF8("꺼짐"))
        +juce::String::fromUTF8(" | 완료된 콜백 ")+juce::String((juce::int64)value.callbackCount)
        +"\n"+head_tracking::trackingStatusText(engine.getFixedRmsStatus()+"\n"+engine.getSceneTrackingStatus()));
    const bool stale=callbackProgress.stalled(value,juce::Time::getMillisecondCounter());
    auto readinessText=playbackReadiness(value,engine.isSystemPresetTransactionActive(),stale,engine.isFixedRmsCalibrationPending());
    if(value.playbackOutputHeld && readOutputHoldReason)
    {
        const auto reason=readOutputHoldReason();
        if(reason.isNotEmpty())readinessText=juce::String::fromUTF8("재생 보류 · ")+reason;
    }
    const bool avrInput=mode==ProcessorInputSourceMode::virtualAvr;
    const bool capturedInput=mode==ProcessorInputSourceMode::wasapiSystemLoopback||mode==ProcessorInputSourceMode::wasapiPhysicalInput;
    const bool inputDisconnected=avrInput?!input.connected:capturedInput?!capture.running:activeInputChannels<=0;
    const bool inputBlocked=avrInput&&input.renderBlocked;
    const auto source=avrInput?juce::String("SPARC Virtual AVR")
        :mode==ProcessorInputSourceMode::wasapiSystemLoopback?juce::String::fromUTF8("시스템 재생음")
        :mode==ProcessorInputSourceMode::wasapiPhysicalInput?ui::separateInputName()
        :juce::String::fromUTF8("오디오 장치 입력");
    const auto inputState=inputBlocked?juce::String::fromUTF8("렌더링 차단")
        :inputDisconnected?(avrInput&&input.connecting?juce::String::fromUTF8("연결 중")
            :!avrInput&&!capturedInput?juce::String::fromUTF8("사용 채널 없음"):juce::String::fromUTF8("연결 안 됨"))
        :avrInput&&!input.receiving?juce::String::fromUTF8("연결됨 · 수신 대기")
        :value.inputPeakDb>-150?juce::String::fromUTF8("신호 감지")
        :avrInput||capturedInput?juce::String::fromUTF8("연결됨 · 신호 대기"):juce::String::fromUTF8("채널 사용 중 · 신호 대기");
    put(inputStatus,juce::String::fromUTF8("입력 · ")+inputState+"\n"+source);
    inputStatus.setColour(juce::Label::textColourId,inputBlocked||inputDisconnected?ui::dangerColour():ui::textColour());
    const auto outputState=!value.audioRunning?juce::String::fromUTF8("중지됨")
        :!value.outputRateReady?juce::String::fromUTF8("샘플레이트 차단")
        :stale?juce::String::fromUTF8("처리 응답 없음"):juce::String::fromUTF8("처리 중");
    put(outputStatus,juce::String::fromUTF8("출력 · ")+outputState
        +(haveCallback?juce::String::fromUTF8 (" · ")+juce::String(value.sampleRateHz/1000.0,1)+" kHz":juce::String())
        +juce::String::fromUTF8("\n소프트웨어 처리 상태 · 실제 소리 확인 필요"));
    outputStatus.setColour(juce::Label::textColourId,!value.audioRunning||!value.outputRateReady||stale?ui::dangerColour():ui::textColour());
    // Processing and Project holds take precedence over a missing-input hint.
    const bool processingHold=!value.audioRunning||!value.outputRateReady||value.spatialFaultCode||value.outputMatrixFaultCode
        ||engine.isSystemPresetTransactionActive()||value.playbackOutputHeld||value.programSuppressed||stale||engine.isFixedRmsCalibrationPending();
    if(inputBlocked)
        readinessText+=juce::String::fromUTF8("\n입력 렌더링이 차단되었습니다. 입력 설정과 아래 진단에서 원인을 확인하세요.");
    else if(inputDisconnected)
    {
        const auto hint=juce::String::fromUTF8(!avrInput&&!capturedInput
            ?"선택한 입력 채널이 없습니다. 입력 설정에서 사용할 소스와 채널을 확인하세요."
            :"입력이 연결되지 않았습니다. 입력 설정에서 사용할 소스와 연결 상태를 확인하세요.");
        readinessText=processingHold?readinessText+"\n"+hint:hint;
    }
    if(!value.spatialFaultCode&&!value.outputMatrixFaultCode&&std::any_of(value.stages.begin(),value.stages.end(),[](const auto& stage){return stage.state==3;}))
        readinessText+=juce::String::fromUTF8("\n처리 단계 오류가 보고되었습니다. 진단에서 해당 단계를 확인하세요.");
    if(value.nonFiniteInputSamples||value.nonFiniteOutputSamples||value.protectedOutputSamples)
        readinessText+=juce::String::fromUTF8("\n잘못된 샘플 또는 출력 보호 처리 이력이 있습니다. 진단에서 횟수를 확인하세요.");
    if(value.callbackLate)
        readinessText+=juce::String::fromUTF8("\n최근 콜백이 허용 시간을 초과했습니다. 진단에서 처리 시간을 확인하세요.");
    if(avrInput)
        put(inputDetails,"AVR: connected "+juce::String(input.connected?"yes":"no")+" | receiving "+juce::String(input.receiving?"yes":"no")
            +" | rendering blocked "+juce::String(input.renderBlocked?"yes":"no")
            +" | buffer "+juce::String(input.bufferMs,2)+" ms | clock "+juce::String((input.readRatio-1)*1.e6,2)+" ppm\n"
            +"AVR status: "+juce::String(input.message)+(input.renderBlocked?" | "+juce::String(input.renderBlockReason):juce::String())+"\n"
            +"AVR counters: packets "+juce::String((juce::int64)input.packets)+" | decoded frames "+juce::String((juce::int64)input.decodedFrames)
            +" | underruns "+juce::String((juce::int64)input.underruns)+" | overruns "+juce::String((juce::int64)input.overruns)
            +" | driver drops "+juce::String((juce::int64)input.driverDrops)+" | resets "+juce::String((juce::int64)input.resets)
            +" | generation "+juce::String((juce::int64)input.generation)+" | sequence "+juce::String((juce::int64)input.sequence));
    else if(capturedInput)
        put(inputDetails,(mode==ProcessorInputSourceMode::wasapiSystemLoopback?ui::systemCaptureName():ui::separateInputName())+": running "+juce::String(capture.running?"yes":"no")+" | device "+capture.deviceName
            +" | channels "+juce::String(capture.sourceChannels)+"\nCapture error: "+capture.lastError);
    else put(inputDetails,juce::String::fromUTF8("입력 장치 활성 채널: ")+juce::String(activeInputChannels));
    put(readiness,readinessText);
    const juce::String states[]{juce::String::fromUTF8("비활성"),juce::String::fromUTF8("활성"),juce::String::fromUTF8("예열 중"),juce::String::fromUTF8("오류"),juce::String::fromUTF8("포함")};
    put(rows[1][0],value.unifiedScene?juce::String::fromUTF8("렌더러 / 통합 Scene + EQ"):juce::String::fromUTF8("렌더러 / 음장"));
    put(rows[4][0],value.unifiedScene?juce::String::fromUTF8("통합 렌더러에 XTC 포함"):juce::String::fromUTF8("렌더러 / 스피커 XTC"));
    put(rows[5][0],value.unifiedScene?juce::String::fromUTF8("출력단 전달"):juce::String::fromUTF8("룸 / 컨볼루션·라우팅"));
    for(size_t index=0;index<rows.size();++index)
    {
        const auto& stage=value.stages[index];const bool validState=stage.state>=0&&stage.state<=4;
        put(rows[index][1],validState?states[stage.state]:juce::String::fromUTF8("알 수 없음"));
        const bool separate=stage.state!=0&&stage.state!=4;
        put(rows[index][2],!separate?"--":samples(stage.latencySamples,index==6?value.sampleRateHz:filterRate));
        put(rows[index][3],!separate||!haveCallback?"--":milliseconds(stage.processMs));
        put(rows[index][4],!separate||!haveCallback?"--":peak(stage.peakDb));
        const auto colour=stage.state==3?ui::dangerColour():ui::textColour();
        if(rows[index][1].findColour(juce::Label::textColourId)!=colour)rows[index][1].setColour(juce::Label::textColourId,colour);
    }
    put(trim,juce::String::fromUTF8("BRIR 앞부분: 권장 ")+samples(value.suggestedBrirTrimSamples,filterRate)+juce::String::fromUTF8("; 적용 ")+samples(value.appliedBrirTrimSamples,filterRate)
        +juce::String::fromUTF8("\n저음 대체 응답 앞부분: 권장 제거 ")+samples(value.suggestedTargetTrimSamples,filterRate)+juce::String::fromUTF8("; 적용 제거 ")+samples(value.appliedTargetTrimSamples,filterRate));
    put(health,juce::String::fromUTF8("오류 코드: 공간 ")+juce::String(value.spatialFaultCode)+juce::String::fromUTF8("; 출력 라우팅 ")+juce::String(value.outputMatrixFaultCode)
        +juce::String::fromUTF8("  |  유효하지 않은 입력 / 출력 샘플 ")+juce::String(value.nonFiniteInputSamples)+" / "+juce::String(value.nonFiniteOutputSamples)
        +juce::String::fromUTF8("  |  보호 처리된 출력 샘플 ")+juce::String(value.protectedOutputSamples));
    put(history,juce::String::fromUTF8("전송 이력: 초기화 ")+juce::String((juce::int64)value.transportHistoryResets)
        +juce::String::fromUTF8("; 유지 ")+juce::String((juce::int64)value.transportHistoryPreserves)
        +juce::String::fromUTF8("; 콜백 구간 초기화 ")+juce::String((juce::int64)value.transportCallbackEpochResets));
    if(getWidth()>0&&previousRevision!=presentationRevision)resized();
}
void AudioStatusComponent::setAdvancedExpanded(bool expanded)
{
    advancedExpanded=expanded;
    advancedButton.setToggleState(expanded,juce::dontSendNotification);
    advancedButton.setButtonText(juce::String::fromUTF8(expanded?"진단 세부 정보 접기":"진단 세부 정보 펼치기"));
    advancedButton.setTooltip(juce::String::fromUTF8("콜백 시간, 처리 단계, 지연과 보호 처리 진단을 표시합니다. 오디오 설정은 바뀌지 않습니다."));
    for(auto* label:{&inputDetails,&flow,&callback,&signal,&transport,&loopback,&warmup,&gain,&gates,&trim,&health,&history,&footnote})label->setVisible(expanded);
    for(auto& header:headers)header.setVisible(expanded);
    for(auto& row:rows)for(auto& cell:row)cell.setVisible(expanded);
    const auto position=viewport.getViewPosition();
    resized();
    viewport.setViewPosition(expanded?position:juce::Point<int>{0,position.y});
}
void AudioStatusComponent::activatePage(){updateActivity();}
void AudioStatusComponent::updateActivity()
{
    if(!isShowing()){stopTimer();return;}
    if(!isTimerRunning()){refresh();startTimerHz(4);}
}
void AudioStatusComponent::refresh(){updateReadout(engine.getRealtimeAudioDiagnostics());}
void AudioStatusComponent::timerCallback(){if(isShowing())refresh();else stopTimer();}
namespace
{
int wrappedLabelHeight(const juce::Label& label,int width)
{
    auto& mutableLabel=const_cast<juce::Label&>(label);
    const auto font=label.getLookAndFeel().getLabelFont(mutableLabel);
    const auto border=label.getLookAndFeel().getLabelBorderSize(mutableLabel);
    juce::AttributedString text;text.append(label.getText(),font);
    juce::TextLayout layout;layout.createLayout(text,(float)std::max(1,width-border.getLeftAndRight()));
    return juce::roundToInt(std::ceil(layout.getHeight()+font.getHeight()))+border.getTopAndBottom();
}
}
int AudioStatusComponent::getPreferredContentHeight(int width)const
{
    return const_cast<AudioStatusComponent*>(this)->layoutContent(width,false);
}
// The preferred extent and actual placement share measured label wrapping.
int AudioStatusComponent::layoutContent(int width,bool apply)
{
    constexpr int margin=16,gap=10;
    const int textWidth=std::max(1,width-2*margin);
    int y=margin;
    const auto label=[&](juce::Label& item)
    {
        const int height=wrappedLabelHeight(item,textWidth);
        if(apply)item.setBounds(margin,y,textWidth,height);
        y+=height+gap;
    };
    const auto button=[&](juce::TextButton& item,int preferredWidth)
    {
        if(apply)item.setBounds(margin,y,std::min(textWidth,preferredWidth),32);
        y+=32+gap;
    };
    label(help);
    if(textWidth>=600)
    {
        const int columnWidth=(textWidth-gap)/2;
        const int height=std::max(wrappedLabelHeight(inputStatus,columnWidth),wrappedLabelHeight(outputStatus,columnWidth));
        if(apply){inputStatus.setBounds(margin,y,columnWidth,height);outputStatus.setBounds(margin+columnWidth+gap,y,columnWidth,height);}
        y+=height+gap;
    }
    else {label(inputStatus);label(outputStatus);}
    if(apply)inputSettingsButton.setVisible(!ui::usesCanonicalNavigation(*this));
    if(!ui::usesCanonicalNavigation(*this))button(inputSettingsButton,180);
    button(copyButton,150);
    label(readiness);
    button(advancedButton,220);
    if(!advancedExpanded)return y+margin;
    for(auto* item:{&inputDetails,&flow,&callback,&signal,&transport,&loopback,&warmup,&gain,&gates})label(*item);
    const auto tableRow=[&](auto& cells)
    {
        const int widths[]{std::max(210,textWidth-472),92,172,108,100};
        int height=0;
        for(size_t i=0;i<cells.size();++i)height=std::max(height,wrappedLabelHeight(cells[i],widths[i]-6));
        int x=margin;
        for(size_t i=0;i<cells.size();++i){if(apply)cells[i].setBounds(x+3,y,widths[i]-6,height);x+=widths[i];}
        y+=height+gap;
    };
    tableRow(headers);for(auto& row:rows)tableRow(row);
    for(auto* item:{&trim,&health,&history,&footnote})label(*item);
    return y+margin;
}
void AudioStatusComponent::paint(juce::Graphics& g){g.fillAll(ui::bodyColour());}
juce::String AudioStatusComponent::diagnosticText() const
{
    juce::String text="SPARC DSP / Audio Status\nVersion " SPARC_DSP_VERSION_STRING "\n";
    for(const auto* label:{&inputStatus,&outputStatus,&inputDetails,&help,&callback,&signal,&transport,&loopback,&warmup,&gain,&flow,&gates,&readiness})text+=label->getText()+"\n";
    for(const auto& row:rows){for(const auto& cell:row)text+=cell.getText()+"\t";text+="\n";}
    for(const auto* label:{&trim,&health,&history,&footnote})text+=label->getText()+"\n";
    const auto fir=engine.getRealtimeAudioDiagnostics();
    text+="Current Scene FIR worker: "+juce::String(fir.sceneWorkers)+" | submitted "+juce::String((juce::int64)fir.sceneWorkerSubmitted)+" | consumed "+juce::String((juce::int64)fir.sceneWorkerConsumed)+" | serial fallback "+juce::String((juce::int64)fir.sceneWorkerFallback)+" (totals reset on graph replacement; full FIR retained)\n";
    text+="Atmos programme level: "+juce::String(engine.getAtmosProgrammeGainDb(),1)+" dB (decoded Atmos only; PCM unchanged)\n";
    const auto matrix=engine.matrixCorrectionStatus();
    text+="Output matrix correction: "+juce::String(matrix.active?matrix.fault?"FAULT":"active":"off")
        +" | processing + baked reference "+juce::String(matrix.latency)+" samples | warmup "+juce::String(matrix.warmup)
        +" samples"+(matrix.active?" | named mono EQ/FIR bypassed; DirectEQ included once":"")+"\n";
    return text;
}
void AudioStatusComponent::resized()
{
    auto bounds=getLocalBounds();bounds.setWidth(std::min(1100,bounds.getWidth()));
    viewport.setBounds(bounds);viewport.setScrollBarsShown(true,advancedExpanded);
    const int width=std::max(advancedExpanded?760:1,viewport.getWidth()-viewport.getScrollBarThickness());
    content.setSize(width,layoutContent(width,false));
    layoutContent(width,true);
}
}
