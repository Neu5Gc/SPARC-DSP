#pragma once
#include "JuceIncludes.h"
#include "PlatformText.h"
#include "Persistence/AppStateStore.h"
#include "UiTheme.h"
#include <array>
#include <vector>
#include <algorithm>
#include <cmath>

namespace xtc
{
inline int setupStartupTab(int savedIndex,int savedLayout,bool offer,int tabCount) noexcept
{
    // Public indices0..6 stay stable; old index7 belonged to the optional Debug tab.
    if(offer&&tabCount>7)return 7;
    if(savedIndex>=7&&(savedLayout<4||!offer))savedIndex=0;
    return juce::jlimit(0,juce::jmax(0,tabCount-1),savedIndex);
}
// Read before a project session starts. After the first run of a new user this is true as well.
inline bool setupHasEarlierSettings(const AppStateStore& store)
{return store.loadAudioDeviceStateXml().isNotEmpty()||store.recentProjectFile().existsAsFile()||store.loadWindowState().isNotEmpty();}
enum class SetupAction { input, connections, renderer, correction, playback, outputReview, openProject, saveProject };
struct SetupSnapshot
{
    bool inputReady=false,deviceReady=false,connectionsReady=false,rendererReady=false,outputReviewed=false,locked=false;
    bool headphones=false;
    juce::String input,connections,installed,editing,output,next;
};

struct SetupReturnPresentation
{
    bool active=false,ready=false,locked=false;
    juce::String text;
};

// Presentation-only return context. Its snapshot is consumed after activation,
// never from the parent tab-change callback, and it stops polling when hidden.
class SetupReturnBanner final : public juce::Component, private juce::Timer,
                                private juce::AsyncUpdater
{
public:
    SetupReturnBanner()
    {
        setComponentID("setup.returnBanner");
        message.setComponentID("setup.returnMessage");message.setFont(juce::FontOptions(16.f));
        message.setMinimumHorizontalScale(1.f);message.setColour(juce::Label::textColourId,ui::textColour());
        back.setButtonText(juce::String::fromUTF8("설정 안내로"));back.setComponentID("setup.return");
        next.setButtonText(juce::String::fromUTF8("확인하고 계속"));next.setComponentID("setup.returnContinue");
        pause.setButtonText(juce::String::fromUTF8("시작 시 안내 숨기기"));pause.setComponentID("setup.returnPause");
        ui::styleSecondaryButton(back);ui::stylePrimaryButton(next);ui::styleSecondaryButton(pause);
        for(auto* child:std::initializer_list<juce::Component*>{&message,&back,&next,&pause})addAndMakeVisible(*child);
        back.onClick=[this]{if(onReturn)onReturn();};
        next.onClick=[this]{if(next.isEnabled()&&onContinue)onContinue();};
        pause.onClick=[this]{if(onPause)onPause();};
        next.setEnabled(false);
    }
    ~SetupReturnBanner() override {shutdown();}
    std::function<SetupReturnPresentation()> read;
    std::function<void()> onReturn,onContinue,onPause;
    int getPreferredHeight(int width) const noexcept {return width<1050?104:64;}
    void activatePage(){triggerAsyncUpdate();}
    void refresh()
    {
        const auto value=read?read():SetupReturnPresentation{};
        if(message.getText()!=value.text)message.setText(value.text,juce::dontSendNotification);
        next.setEnabled(value.active&&value.ready&&!value.locked);
        back.setEnabled(value.active);pause.setEnabled(value.active);
        next.setTooltip(value.locked?juce::String::fromUTF8("진행 중인 프로젝트 작업이나 측정을 먼저 마치세요."):value.ready?
            juce::String::fromUTF8("필요한 준비가 끝났을 때 설정 안내로 돌아가 계속하세요."):value.text);
    }
    void shutdown()
    {stopTimer();cancelPendingUpdate();read=nullptr;onReturn=nullptr;onContinue=nullptr;onPause=nullptr;}
    void paint(juce::Graphics& g) override {g.fillAll(ui::cardColour());}
    void resized() override
    {
        auto area=getLocalBounds().reduced(14,8);
        auto actions=getWidth()<1050?area.removeFromBottom(36):area.removeFromRight(540);
        pause.setBounds(actions.removeFromLeft(std::min(166,actions.getWidth()/3)));actions.removeFromLeft(8);
        next.setBounds(actions.removeFromRight(220));actions.removeFromRight(8);
        back.setBounds(actions);
        if(getWidth()>=1050)area.removeFromRight(12);
        message.setBounds(area);
    }
private:
    void visibilityChanged() override
    {if(isShowing()){triggerAsyncUpdate();startTimer(500);}else{stopTimer();cancelPendingUpdate();}}
    void handleAsyncUpdate() override {if(isShowing())refresh();}
    void timerCallback() override {if(isShowing())refresh();else stopTimer();}
    juce::Label message;juce::TextButton back,next,pause;
};
// Isolated guide metadata; no Project/settings migration and no audio setters.
struct SetupProgress
{
    int step=0,path=0,current=0;bool started=false,completed=false,dismissed=false,pathChosen=false;
    // Recorded at the first start, because closing the app already leaves settings behind.
    bool newUser=false;
    static SetupProgress load(const juce::File& file)
    {
        SetupProgress p;const auto v=juce::JSON::parse(file);
        if(!v.isObject()||(int)v.getProperty("version",0)!=1)return p;
        p.step=juce::jlimit(0,5,(int)v.getProperty("step",0));p.path=juce::jlimit(0,2,(int)v.getProperty("path",0));
        p.current=juce::jlimit(0,p.step,(int)v.getProperty("current",p.step));
        // Existing v1 progress contains an intentional route; fresh guides
        // follow the actual output until the user chooses or starts.
        p.pathChosen=(bool)v.getProperty("pathChosen",true);
        p.started=(bool)v.getProperty("started",false);p.completed=(bool)v.getProperty("completed",false);p.dismissed=(bool)v.getProperty("dismissed",false);
        p.newUser=(bool)v.getProperty("newUser",false);return p;
    }
    juce::var serialise() const
    {
        auto* o=new juce::DynamicObject();o->setProperty("version",1);o->setProperty("step",step);o->setProperty("path",path);
        o->setProperty("current",current);o->setProperty("pathChosen",pathChosen);o->setProperty("started",started);o->setProperty("completed",completed);o->setProperty("dismissed",dismissed);o->setProperty("newUser",newUser);return juce::var(o);
    }
    bool shouldOffer() const noexcept{return newUser&&!completed&&!dismissed;}
};

class SetupAssistant final : public juce::Component,private juce::Timer,private juce::AsyncUpdater
{
public:
    explicit SetupAssistant(juce::File progressFile,bool hasEarlierSettings)
        :file(std::move(progressFile)),progress(SetupProgress::load(file))
    {
        if(!hasEarlierSettings&&!progress.newUser&&!progress.completed){progress.newUser=true;storeProgress();}
        offer=progress.shouldOffer();
        setComponentID("setup.assistant");
        for(auto* l:{&heading,&hint,&saved})
        {addAndMakeVisible(*l);l->setJustificationType(juce::Justification::topLeft);l->setMinimumHorizontalScale(1.f);}
        saved.setFont(juce::FontOptions(14.f));heading.setFont(juce::FontOptions(23.f,juce::Font::bold));body.setFont(juce::FontOptions(16.f));body.setReadOnly(true);body.setMultiLine(true);body.setScrollbarsShown(true);body.setComponentID("setup.purpose");addAndMakeVisible(body);hint.setFont(juce::FontOptions(16.f));
        hint.setComponentID("setup.requirement");saved.setComponentID("setup.saved");
        summary.setReadOnly(true);summary.setMultiLine(true);summary.setScrollbarsShown(true);summary.setFont(juce::FontOptions(14.f));summary.setComponentID("setup.summary");addAndMakeVisible(summary);
        details.setReadOnly(true);details.setMultiLine(true);details.setScrollbarsShown(true);details.setFont(juce::FontOptions(16.f));details.setComponentID("setup.details.text");addChildComponent(details);
        detailsToggle.setComponentID("setup.details");detailsToggle.setButtonText(juce::String::fromUTF8("자세한 연결·설정 설명 펼치기"));ui::styleSecondaryButton(detailsToggle);addAndMakeVisible(detailsToggle);
        detailsToggle.onClick=[this]{detailsExpanded=!detailsExpanded;details.setVisible(detailsExpanded);detailsToggle.setButtonText(detailsExpanded?juce::String::fromUTF8("자세한 설명 접기"):juce::String::fromUTF8("자세한 연결·설정 설명 펼치기"));updateContentLayout();};
        const juce::String names[]={juce::String::fromUTF8("1  연결"),juce::String::fromUTF8("2  공간·출력 선택"),juce::String::fromUTF8("3  준비 상태 확인")};
        for(size_t i=0;i<steps.size();++i){auto& b=steps[i];b.setButtonText(names[i]);ui::styleSecondaryButton(b);addAndMakeVisible(b);
            b.setComponentID("setup.phase."+juce::String((int)i));b.onClick=[this,i]{refresh();if(!snapshot.locked&&phaseFirst((int)i)<=progress.step){goTo(i==0?(progress.started?1:0):phaseFirst((int)i));queueSave();refresh();}};}
        routeLabel.setText(juce::String::fromUTF8("안내 목표 · 출력 방식"),juce::dontSendNotification);routeLabel.setComponentID("setup.routeLabel");
        routeLabel.setFont(juce::FontOptions(16.f,juce::Font::bold));routeLabel.setBorderSize(juce::BorderSize<int>(0));
        routeLabel.setJustificationType(juce::Justification::centredLeft);routeLabel.setMinimumHorizontalScale(1.f);addAndMakeVisible(routeLabel);
        path.addItem(juce::String::fromUTF8("헤드폰"),1);path.addItem(juce::String::fromUTF8("AVR에 연결한 스피커"),2);path.addItem(juce::String::fromUTF8("오디오 인터페이스에 연결한 스피커"),3);
        path.setComponentID("setup.path");path.setSelectedId(progress.path+1,juce::dontSendNotification);ui::styleComboBox(path);addAndMakeVisible(path);
        path.onChange=[this]{if(read&&read().locked){refresh();return;}if(progress.path!=path.getSelectedId()-1&&current<=2)progress.step=juce::jmin(2,progress.step);progress.path=path.getSelectedId()-1;progress.pathChosen=true;progress.completed=false;queueSave();refresh();};
        start.setButtonText(juce::String::fromUTF8("설정 시작 / 이어서"));start.setComponentID("setup.start");start.onClick=[this]{refresh();if(snapshot.locked)return;progress.started=true;progress.completed=false;progress.pathChosen=true;goTo(nextUnready(snapshot,0));queueSave();refresh();};
        open.setComponentID("setup.open");open.setButtonText(juce::String::fromUTF8("프로젝트 열기…"));open.onClick=[this]{refresh();if(!snapshot.locked)act(SetupAction::openProject);};
        startupToggle.setComponentID("setup.pause");startupToggle.onClick=[this]{refresh();if(snapshot.locked)return;if(progress.dismissed){progress.dismissed=false;queueSave();}else pauseEditorGuidance();refresh();};
        action.setComponentID("setup.action");action.onClick=[this]
        {
            // Re-resolve prerequisites after editing, including a stale caption.
            refresh();if(snapshot.locked)return;
            const int required=requiredStep(snapshot);
            if(required>0&&required<current)
            {goTo(required);queueSave();refresh();}
            showStepDetails();
        };
        previous.setButtonText(juce::String::fromUTF8("이전 단계"));previous.setComponentID("setup.previous");previous.onClick=[this]{refresh();if(snapshot.locked)return;goTo(previousStep());queueSave();refresh();};
        next.setComponentID("setup.next");next.onClick=[this]
        {
            refresh();if(!next.isEnabled())return;
            if(current==5){progress.completed=true;progress.newUser=false;clearEditorReturnContext();queueSave();refresh();}
            else{goTo(nextUnready(snapshot,current));progress.started=true;queueSave();refresh();}
        };
        saveProject.setButtonText(juce::String::fromUTF8("프로젝트 저장…"));saveProject.setComponentID("setup.saveProject");saveProject.onClick=[this]{refresh();if(!snapshot.locked)act(SetupAction::saveProject);};
        optionalCorrection.setComponentID("setup.optionalCorrection");optionalCorrection.setButtonText(juce::String::fromUTF8("보정 안내 보기"));ui::styleSecondaryButton(optionalCorrection);addAndMakeVisible(optionalCorrection);
        optionalCorrection.onClick=[this]{refresh();if(snapshot.locked)return;const int required=requiredStep(snapshot);if(required>0){goTo(required);queueSave();refresh();showStepDetails();return;}goTo(4);queueSave();refresh();showStepDetails();};
        for(auto* b:{&start,&open,&startupToggle,&action,&previous,&next,&saveProject}){addAndMakeVisible(*b);ui::styleSecondaryButton(*b);}
        path.setTitle(routeLabel.getText());body.setTitle(juce::String::fromUTF8("이 단계에서 할 일"));
        details.setTitle(juce::String::fromUTF8("자세한 연결·설정 설명"));summary.setTitle(juce::String::fromUTF8("현재 시스템 상태"));
        ui::stylePrimaryButton(next);ui::stylePrimaryButton(start);ui::applyThemeRecursively(*this);
        body.setColour(juce::TextEditor::backgroundColourId,ui::bodyColour());body.setColour(juce::TextEditor::outlineColourId,juce::Colours::transparentBlack);body.setColour(juce::TextEditor::focusedOutlineColourId,juce::Colours::transparentBlack);
        current=progress.started&&!progress.completed?progress.current:0;refresh();
    }
    ~SetupAssistant() override{stopTimer();cancelPendingUpdate();if(dirty)writeProgress();}
    int getPreferredContentHeight(int width) const {return measureLayout(width).height;}
    void setPreferredContentSizeChangedCallback(std::function<void()> callback){onPreferredSizeChanged=std::move(callback);}
    bool shouldOfferOnStartup() const noexcept{return offer;}
    std::function<SetupSnapshot()> read;
    std::function<void(SetupAction)> onAction;
    std::function<void()> onReturnContextChanged;
    bool isEditorReturnActive() const noexcept {return editorReturn&&progress.started&&!progress.completed&&!progress.dismissed;}
    bool isCompleted() const noexcept {return progress.completed;}
    void clearEditorReturnContext()
    {if(editorReturn){editorReturn=false;if(onReturnContextChanged)onReturnContextChanged();}}
    void pauseEditorGuidance()
    {progress.dismissed=true;clearEditorReturnContext();queueSave();}
    void resumeFromEditor(bool continueWhenReady)
    {
        clearEditorReturnContext();refresh();
        if(continueWhenReady&&next.isEnabled()&&next.onClick)next.onClick();
    }
    SetupReturnPresentation editorReturnPresentation() const
    {
        SetupReturnPresentation p;p.active=isEditorReturnActive();if(!p.active)return p;
        const auto value=read?read():SetupSnapshot{};p.ready=canContinue(value);p.locked=value.locked;
        const juce::String names[]={juce::String::fromUTF8("시작"),juce::String::fromUTF8("오디오 입출력"),juce::String::fromUTF8("연결"),juce::String::fromUTF8("듣는 방식"),juce::String::fromUTF8("보정"),juce::String::fromUTF8("출력 확인")};
        p.text=juce::String::fromUTF8("설정 ")+juce::String(phaseFor(current)+1)+juce::String::fromUTF8(" / 3 — ")+names[current]+". "
            +(value.locked?juce::String(juce::String::fromUTF8("작업 중입니다. 작업을 중단하지 않고 안내로 돌아갈 수 있습니다.")):
                p.ready?juce::String(juce::String::fromUTF8("준비가 끝났습니다. 안내로 돌아가거나 계속하세요.")):requirement(value));
        return p;
    }
    void activatePage(){activationPending=true;triggerAsyncUpdate();if(isShowing())startTimer(500);}
    void refresh()
    {
        snapshot=read?read():SetupSnapshot{};
        if(read&&!progress.started&&!progress.completed&&!progress.pathChosen)
        {
            progress.path=snapshot.headphones?0:2;
            path.setSelectedId(progress.path+1,juce::dontSendNotification);
        }
        const bool welcome=current==0;
        routeLabel.setVisible(welcome||current==2);start.setButtonText(progress.started&&!progress.completed?juce::String::fromUTF8("설정 이어서"):juce::String::fromUTF8("설정 시작"));
        start.setVisible(welcome);open.setVisible(welcome);path.setVisible(welcome||current==2);
        // The guide opens at start only for a new user, until it is finished once.
        startupToggle.setVisible(progress.newUser);startupToggle.setEnabled(!snapshot.locked);
        startupToggle.setButtonText(juce::String::fromUTF8(progress.dismissed?"시작 시 안내 다시 표시":"시작 시 안내 숨기기"));
        action.setVisible(!welcome);previous.setVisible(!welcome);next.setVisible(!welcome);saveProject.setVisible(current==5);
        optionalCorrection.setVisible(current==3);optionalCorrection.setEnabled(!snapshot.locked&&canContinue());
        previous.setEnabled(!snapshot.locked);next.setEnabled(!snapshot.locked&&!progress.completed&&canContinue());
        action.setEnabled(!snapshot.locked);start.setEnabled(!snapshot.locked);open.setEnabled(!snapshot.locked);path.setEnabled(!snapshot.locked);saveProject.setEnabled(!snapshot.locked);
        const juce::String mode=progress.path==0?juce::String::fromUTF8("헤드폰"):progress.path==1?juce::String::fromUTF8("AVR 스피커"):juce::String::fromUTF8("오디오 인터페이스 스피커");
        const juce::String titles[]={juce::String::fromUTF8("무엇으로 들으시나요?"),juce::String::fromUTF8("소리가 들어오고 나갈 장치 연결"),juce::String::fromUTF8("선택 출력의 채널 연결"),juce::String::fromUTF8("원하는 공간과 듣는 방식 선택"),juce::String::fromUTF8("필요한 보정만 선택"),juce::String::fromUTF8("준비 상태를 확인하고 시작")};heading.setText(titles[current],juce::dontSendNotification);
        juce::String text;
        switch(current)
        {
            case 0:text=juce::String::fromUTF8("먼저 설정할 출력 방식을 고르세요. 다른 출력도 같은 프로젝트에 나중에 추가할 수 있습니다.\n\n이 안내의 버튼은 설정 위치와 순서를 여기서 설명합니다. 설정 변경은 왼쪽 메뉴에서 직접 선택하세요. 듣는 방식, 필터, 음량은 자동으로 바꾸지 않습니다.\n\n저장한 전체 설정을 다시 쓰려면 프로젝트를 여세요.");break;
            case 1:text=ui::platformText("1. 소리를 들을 장치를 고르세요.\n오디오 장치에서 작동 중인 48 kHz 출력 장치를 먼저 고른 뒤 입력을 설정하세요.\n\n2. 소리가 들어올 곳을 고르세요.\nWindows 소리: SPARC Virtual AVR로 지원 입력 형식과 내장 디코딩을 쓰거나, 루프백으로 Windows 재생 장치의 소리를 받으세요.\n외부 소스: 출력과 같은 오디오 인터페이스의 물리 입력을 쓰세요.\n\n3. 익숙한 소리로 수신 형식을 확인하세요.\n입력이 조용해도 괜찮습니다. Atmos 선택은 입력 형식만 지정하며 스피커나 헤드폰을 선택하지 않습니다.\n\n왼쪽 메뉴의 장치·환경 설정에서 입출력 장치를 직접 설정하세요. 시작·설정 안내에서 이어서 확인하세요.",
                "1. 소리를 들을 장치를 고르세요.\n오디오 장치에서 작동 중인 48 kHz 출력 장치를 먼저 고른 뒤 입력을 설정하세요.\n\n2. 소리가 들어올 곳을 고르세요.\n컴퓨터 소리: 시스템 재생음 (Core Audio Tap)을 고르세요. 처음 쓸 때 macOS가 오디오 녹음 권한을 물으면 허용을 누르세요. 거절했다면 시스템 설정의 개인정보 보호 및 보안에서 허용으로 바꾸세요.\n외부 소스: 출력과 같은 오디오 인터페이스의 물리 입력 (Core Audio)을 쓰세요.\n\n3. 익숙한 소리로 수신 형식을 확인하세요.\n입력이 조용해도 괜찮습니다.\n\n왼쪽 메뉴의 장치·환경 설정에서 입출력 장치를 직접 설정하세요. 시작·설정 안내에서 이어서 확인하세요.");break;
            case 2:text=mode+juce::String::fromUTF8("\n\n상단 청취 영역에서 스피커 또는 헤드폰을 고르세요. 장치는 장치·환경 설정에서, 선택한 출력의 좌우 채널과 스피커 / SUB / TR 역할은 재생 환경·출력 배정에서 설정하세요.\n\n헤드폰을 선택하면 스피커의 좌우 채널을 함께 쓸 수 있습니다. 켠 SUB / TR은 헤드폰 채널과 겹치면 안 됩니다.");break;
            case 3:text=juce::String::fromUTF8("렌더러에서 직접 재생, 가상 공간 재생, 헤드폰 가상 XTC, 실제 스피커 XTC 중 하나를 고르세요.\n\n원하는 공간은 함께 사용하므로 듣는 장치를 바꿀 때 새 프로젝트를 만들 필요가 없습니다. 선택한 방식에 응답 데이터가 필요할 때만 가져오거나 측정하세요. 실제 스피커 XTC에는 유효한 별도 설계가 필요합니다.\n\n요약에는 현재 적용된 경로와 아직 준비 중인 변경이 나뉘어 표시됩니다.");break;
            case 4:text=progress.path==0?juce::String::fromUTF8("헤드폰 보정을 확인하세요. 헤드폰을 쓰면서 SUB / TR도 사용한다면 룸 보정에서 해당 출력과 보정을 설정하세요.\n\n출력 구성에서 SUB / TR 사용 여부를 정하세요. 사용 여부와 보정은 스피커 설정과 별개입니다. 보정은 선택 사항입니다."):progress.path==1?juce::String::fromUTF8("AVR에서 이미 룸 보정, 크로스오버, 저음 관리를 하는지 확인하세요. 두 장치에서 함께 켜기 전에 AVR과 SPARC DSP가 각각 맡을 처리를 정하세요.\n\n앱에서는 AVR의 외부 설정을 확인할 수 없습니다. SPARC DSP의 룸 보정을 쓰거나 앱 보정을 사용하지 않아도 됩니다. 출력 구성에서 SUB / TR을 따로 확인하세요."):juce::String::fromUTF8("스피커 역할과 배치를 확인하고, 필요하면 측정하거나 데이터를 가져와 룸 보정을 적용하세요. 사용하는 크로스오버, SUB 통합과 TR 보정도 확인하세요.\n\nSUB / TR 사용 여부는 출력 구성에서, 음량은 상단 청취 영역에서 조절하세요. 보정은 선택 사항입니다.");break;
            default:text=juce::String::fromUTF8("출력 채널을 변경했으면 적용을 누르세요. 프로젝트 저장으로 현재 구성을 보관할 수 있습니다.");break;
        }
        const juce::String locations[]={
            juce::String::fromUTF8("설정 변경은 왼쪽 메뉴에서 직접 선택하세요."),
            juce::String::fromUTF8("설정 위치: 왼쪽 장치·환경 설정"),
            juce::String::fromUTF8("설정 위치: 상단 청취 출력 선택 → 왼쪽 재생 환경·출력 배정"),
            juce::String::fromUTF8("설정 위치: 왼쪽 공간 구성"),
            juce::String::fromUTF8("설정 위치: 왼쪽 측정 → 출력 보정 설계"),
            juce::String::fromUTF8("재생 환경·출력 배정")};
        text=locations[current]+"\n\n"+text;
        if(details.getText()!=text)details.setText(text,false);
        const juce::String purposes[]={
            juce::String::fromUTF8("안내 목표를 바꿔도 실제 출력이나 음량은 바뀌지 않습니다."),
            juce::String::fromUTF8("소리가 들어올 입력과 소리를 내보낼 장치를 준비합니다.\n\n왼쪽 메뉴의 장치·환경 설정에서 입출력을 직접 설정하세요. 시작·설정 안내에서 이어서 확인하세요. 조용한 입력도 사용할 수 있으면 통과합니다."),
            mode+juce::String::fromUTF8("에 사용할 출력 채널을 연결합니다.\n\n상단에서 실제 출력을 고르고 왼쪽 재생 환경·출력 배정에서 채널 연결을 확인하세요. SUB / TR은 사용할 때만 연결하며 헤드폰 채널과 겹치면 안 됩니다."),
            juce::String::fromUTF8("왼쪽 공간 구성에서 직접 재생, 가상 공간, XTC 중 원하는 방식을 직접 선택하세요.\n\n계산이 필요하면 마지막 정상 적용 상태를 유지한 채 준비합니다. 보정은 필요한 경우에만 선택하세요."),
            juce::String::fromUTF8("보정은 선택 사항입니다. 현재 보정을 그대로 사용해도 됩니다.\n\n새 보정은 왼쪽 측정의 출력 보정 설계에서 직접 선택하세요. AVR의 외부 보정은 앱에서 확인할 수 없습니다."),
            juce::String::fromUTF8("선택한 출력의 연결 상태를 확인하세요.")};
        if(body.getText()!=purposes[current])body.setText(purposes[current],false);
        const juce::String actions[]={"",juce::String::fromUTF8("오디오 장치 위치 확인"),juce::String::fromUTF8("출력 연결 위치 확인"),juce::String::fromUTF8("듣는 방식 위치 확인"),juce::String::fromUTF8("보정 위치 확인"),juce::String::fromUTF8("출력 확인 위치 보기")};
        const int required=requiredStep(snapshot);action.setButtonText(actions[required>0?required:current]);
        next.setButtonText(current==5?juce::String::fromUTF8(progress.completed?"설정 완료":"설정 마치기"):current==4?juce::String::fromUTF8("현재 보정으로 계속"):juce::String::fromUTF8("다음 단계"));
        juce::String nextHint;
        if(snapshot.locked)nextHint=juce::String::fromUTF8("진행 중인 프로젝트 작업이나 측정을 먼저 마치세요.");
        else if(welcome)nextHint=juce::String::fromUTF8("현재 설정으로 시작하거나 저장한 프로젝트를 불러오세요.");
        else if(required>0)nextHint=juce::String::fromUTF8("다음: ")+requirement();
        else if(current==1)nextHint=juce::String::fromUTF8("오디오 입출력을 사용할 수 있습니다. 준비된 항목을 건너뛰고 다음 확인으로 갑니다.");
        else if(current==2)nextHint=juce::String::fromUTF8("출력 채널이 연결되었습니다. 준비된 공간 설정은 다시 거치지 않습니다.");
        else if(current==3)nextHint=juce::String::fromUTF8("선택한 듣기 경로가 준비되었습니다. 필요하면 보정을 선택하거나 출력 확인으로 계속하세요.");
        else if(current==4)nextHint=juce::String::fromUTF8("보정은 선택 사항입니다. 현재 보정으로 계속하거나 보정 화면에서 바꾸세요.");
        else nextHint=progress.completed?juce::String::fromUTF8("설정 안내를 마쳤습니다. 현재 설정은 이 화면에서 계속 확인할 수 있습니다."):juce::String::fromUTF8("출력과 필요한 항목을 확인했습니다. 설정을 마쳐도 이 화면에서 결과를 확인할 수 있습니다.");
        hint.setText(nextHint,juce::dontSendNotification);
        action.setTooltip(required>0?juce::String::fromUTF8("아직 필요한 항목의 설정 위치를 이 화면에서 설명합니다. ")+requirement():juce::String::fromUTF8("이 단계의 설정 위치를 이 화면에서 설명합니다. 실제 설정은 왼쪽 메뉴에서 직접 선택하세요."));
        next.setTooltip(nextHint);
        const auto setRole=[](juce::TextButton& button,bool primary)
        {
            const auto role=primary?ui::ButtonRole::primary:ui::ButtonRole::secondary;
            if((int)button.getProperties()["sparc.buttonRole"]!=(int)role)ui::styleButton(button,role);
        };
        setRole(action,!welcome&&!snapshot.locked&&required>0);
        setRole(next,!welcome&&!snapshot.locked&&required==0);
        juce::String status=juce::String::fromUTF8("현재 시스템\n안내 목표: ")+mode
            +juce::String::fromUTF8("\n\n실제 선택 출력: ")+(snapshot.headphones?juce::String::fromUTF8("헤드폰"):juce::String::fromUTF8("스피커"))
            +juce::String::fromUTF8("\n출력 연결: ")+snapshot.connections
            +juce::String::fromUTF8("\n출력 장치: ")+(snapshot.deviceReady?juce::String::fromUTF8("48 kHz 출력 작동 중"):juce::String::fromUTF8("장치 설정 확인 필요"))
            +juce::String::fromUTF8("\n\n신호 입력: ")+snapshot.input
            +juce::String::fromUTF8("\n입력 상태: ")+(snapshot.inputReady?juce::String::fromUTF8("사용 가능"):juce::String::fromUTF8("연결 또는 설정 필요"))
            +juce::String::fromUTF8("\n\n현재 적용: ")+snapshot.installed+juce::String::fromUTF8("\n준비 중인 변경: ")+snapshot.editing
            +juce::String::fromUTF8("\n\n재생 준비 상태: ")+snapshot.output+juce::String::fromUTF8("\n다음: ")+snapshot.next;
        if(summary.getText()!=status)summary.setText(status,false);
        for(size_t i=0;i<steps.size();++i){steps[i].setEnabled(phaseFirst((int)i)<=progress.step&&!snapshot.locked);steps[i].setToggleState((int)i==phaseFor(current),juce::dontSendNotification);}
        updateContentLayout();
    }
    void paint(juce::Graphics& g) override{g.fillAll(ui::bodyColour());}
    void focusOfChildComponentChanged(FocusChangeType) override
    {
        auto* focused=juce::Component::getCurrentlyFocusedComponent();if(!focused||!isParentOf(focused))return;
        for(auto* parent=getParentComponent();parent;parent=parent->getParentComponent())if(auto* view=dynamic_cast<juce::Viewport*>(parent))
        {
            auto* content=view->getViewedComponent();if(!content)continue;const auto target=content->getLocalArea(focused,focused->getLocalBounds());const auto visible=view->getViewArea();
            if(!visible.contains(target))view->setViewPosition(view->getViewPositionX(),target.getBottom()>visible.getBottom()?target.getBottom()-visible.getHeight():target.getY());
        }
    }
    void resized() override
    {
        if(getWidth()>0)
        {
            const bool compact=getWidth()-32<660;
            const juce::String compactNames[]={juce::String::fromUTF8("1 연결"),juce::String::fromUTF8("2 방식"),juce::String::fromUTF8("3 확인")};
            const juce::String fullNames[]={juce::String::fromUTF8("1  연결"),juce::String::fromUTF8("2  공간·출력 선택"),juce::String::fromUTF8("3  준비 상태 확인")};
            for(size_t i=0;i<steps.size();++i)steps[i].setButtonText(compact?compactNames[i]:fullNames[i]);
        }
        const auto layout=measureLayout(getWidth());lastPreferredHeight=layout.height;
        heading.setBounds(layout.heading);
        for(size_t i=0;i<steps.size();++i)steps[i].setBounds(layout.phases[i]);
        routeLabel.setBounds(layout.routeLabel);path.setBounds(layout.path);body.setBounds(layout.purpose);hint.setBounds(layout.hint);
        if(current==0){start.setBounds(layout.first);open.setBounds(layout.second);}
        else{action.setBounds(layout.first);next.setBounds(layout.second);}
        previous.setBounds(layout.previous);startupToggle.setBounds(layout.startupToggle);saveProject.setBounds(layout.save);
        detailsToggle.setBounds(layout.detailsToggle);optionalCorrection.setBounds(layout.correction);details.setBounds(layout.details);
        summary.setBounds(layout.summary);saved.setBounds(layout.saved);saved.setVisible(saved.getText().isNotEmpty());
    }
private:
    struct ContentLayout
    {
        juce::Rectangle<int> heading,routeLabel,path,purpose,hint,first,second,previous,startupToggle,save,
            detailsToggle,correction,details,summary,saved;
        std::array<juce::Rectangle<int>,3> phases;
        int height=0;
    };
    static int labelHeight(const juce::Label& label,int width)
    {
        const auto border=label.getBorderSize();
        return std::max(24,(int)std::ceil(ui::calculateTextHeight(label.getText(),(float)std::max(1,width-border.getLeftAndRight()),label.getFont(),ui::textColour()))+border.getTopAndBottom()+8);
    }
    static int editorHeight(const juce::TextEditor& editor,int width)
    {
        const auto border=editor.getBorder();
        const int textWidth=std::max(1,width-border.getLeftAndRight()-2*editor.getLeftIndent()-16);
        return std::max(32,(int)std::ceil(ui::calculateTextHeight(editor.getText(),(float)textWidth,editor.getFont(),ui::textColour()))+16);
    }
    ContentLayout measureLayout(int width) const
    {
        ContentLayout layout;
        const int contentWidth=std::min(1180,std::max(288,width-32));
        const int x=16;int y=16;
        const auto row=[&](int height){auto bounds=juce::Rectangle<int>(x,y,contentWidth,height);y+=height;return bounds;};
        // The mounted 860px window leaves about 600px for this page. Keep
        // phase navigation on one row so its first decision stays in view.
        const bool compact=contentWidth<660;
        auto navigation=row(44);const int phaseGap=compact?8:12;
        const int phaseWidth=(contentWidth-2*phaseGap)/3;
        for(auto& phase:layout.phases){phase=navigation.removeFromLeft(phaseWidth);navigation.removeFromLeft(phaseGap);}
        y+=compact?8:16;
        const int gap=current==0&&compact?8:12;
        const int top=y;const bool columns=contentWidth>=1040;const int mainWidth=columns?contentWidth-344:std::min(840,contentWidth);
        const int mainX=x;
        const auto mainRow=[&](int height){auto bounds=juce::Rectangle<int>(mainX,y,mainWidth,height);y+=height;return bounds;};
        layout.heading=mainRow(labelHeight(heading,mainWidth));y+=gap;
        if(routeLabel.isVisible()){layout.routeLabel=mainRow(labelHeight(routeLabel,mainWidth));y+=4;}
        if(path.isVisible()){layout.path=mainRow(36);y+=gap;}
        layout.purpose=mainRow(editorHeight(body,mainWidth));y+=gap;
        layout.hint=mainRow(labelHeight(hint,mainWidth));y+=gap;
        if(current==0)
        {
            if(mainWidth<500){layout.first=mainRow(44);y+=8;layout.second=mainRow(44);}
            else{auto actions=mainRow(44);layout.first=actions.removeFromLeft((mainWidth-12)/2);actions.removeFromLeft(12);layout.second=actions;}
        }
        else
        {
            layout.first=mainRow(44).removeFromLeft(std::min(mainWidth,248));
            y+=gap;
            auto navigationRow=mainRow(44);
            const int navWidth=std::min(164,(mainWidth-12)/2);
            layout.previous=navigationRow.removeFromLeft(navWidth);
            layout.second=navigationRow.removeFromRight(navWidth);
            if(current==5){y+=gap;layout.save=mainRow(44).removeFromLeft(std::min(mainWidth,200));}
        }
        if(startupToggle.isVisible()){y+=gap;layout.startupToggle=mainRow(44).removeFromLeft(std::min(mainWidth,212));}
        if(saved.getText().isNotEmpty()){y+=8;layout.saved=mainRow(labelHeight(saved,mainWidth));}
        y+=16;auto explanation=mainRow(44);
        if(optionalCorrection.isVisible()){layout.correction=explanation.removeFromRight(150);explanation.removeFromRight(12);}
        layout.detailsToggle=explanation;
        if(detailsExpanded){y+=12;layout.details=mainRow(std::clamp(editorHeight(details,mainWidth),120,260));}
        const int summaryWidth=columns?320:mainWidth;
        const int summaryHeight=std::clamp(editorHeight(summary,summaryWidth),160,columns?260:180);
        if(columns)layout.summary={x+mainWidth+24,top,summaryWidth,summaryHeight};
        else{y+=16;layout.summary={mainX,y,summaryWidth,summaryHeight};y+=summaryHeight;}
        layout.height=std::max(y,layout.summary.getBottom())+16;
        return layout;
    }
    void updateContentLayout()
    {
        // Polling can update button enablement without remeasuring stable copy.
        // Parent sizing is deferred and only requested when content height changes.
        const auto key=juce::String(current)+"|"+juce::String((int)detailsExpanded)+juce::String((int)startupToggle.isVisible())+"|"+heading.getText()+"|"+body.getText()+"|"+hint.getText()+"|"+summary.getText()+"|"+saved.getText()+(detailsExpanded?details.getText():juce::String{});
        if(key==layoutKey)return;
        layoutKey=key;const int previousHeight=lastPreferredHeight;resized();
        if(lastPreferredHeight!=previousHeight){layoutDirty=true;if(!handlingUpdate)triggerAsyncUpdate();}
    }
    // Persisted v1 indices retain their meanings. Only the visible grouping and
    // user-driven continuation change; refreshing never rewrites old progress.
    static int phaseFor(int step) noexcept {return step<=2?0:step<=4?1:2;}
    static int phaseFirst(int phase) noexcept {return phase==0?0:phase==1?3:5;}
    void goTo(int step)
    {
        if(step>current)visited.push_back(current);
        else while(!visited.empty()&&visited.back()>=step)visited.pop_back();
        current=step;progress.step=juce::jmax(progress.step,step);progress.current=step;
    }
    // Back to the page shown before. A resumed guide has no history and moves by one
    // step; from the final check it skips the optional correction page.
    int previousStep() const noexcept
    {
        if(current==4)return 3;
        if(!visited.empty())return visited.back();
        return current==5?3:juce::jmax(0,current-1);
    }
    int nextUnready(const SetupSnapshot& value,int after) const
    {
        if(after<1&&(!value.deviceReady||!value.inputReady))return 1;
        if(after<2&&(!value.connectionsReady||value.headphones!=(progress.path==0)))return 2;
        if(after<3&&!value.rendererReady)return 3;
        return 5; // Output review and Finish remain explicit, even when ready.
    }
    void showStepDetails()
    {
        // The rail owns page navigation. Guide actions only expand local help.
        detailsExpanded=true;details.setVisible(true);
        detailsToggle.setButtonText(juce::String::fromUTF8("자세한 설명 접기"));
        updateContentLayout();
    }
    void act(SetupAction a)
    {
        // File operations retain their owner; no guide control opens a page.
        if((a==SetupAction::saveProject||a==SetupAction::openProject)&&onAction)onAction(a);
    }
    bool canContinue() const {return canContinue(snapshot);}
    bool canContinue(const SetupSnapshot& value) const
    {
        return requiredStep(value)==0;
    }
    int requiredStep(const SetupSnapshot& value) const
    {
        if(current>=1&&(!value.deviceReady||!value.inputReady))return 1;
        if(current>=2&&(!value.connectionsReady||value.headphones!=(progress.path==0)))return 2;
        if(current>=3&&!value.rendererReady)return 3;
        if(current==5&&!value.outputReviewed)return 5;
        return 0; // Optional correction never becomes a new playback gate.
    }
    juce::String requirement() const {return requirement(snapshot);}
    juce::String requirement(const SetupSnapshot& value) const
    {
        const int required=requiredStep(value);
        if(required==1)return !value.deviceReady?juce::String::fromUTF8("왼쪽 장치·환경 설정에서 작동 중인 48 kHz 출력 장치를 고르세요."):juce::String::fromUTF8("왼쪽 장치·환경 설정에서 소리 입력을 연결하세요. 조용해도 사용 가능하면 통과합니다.");
        if(required==2)return juce::String::fromUTF8("상단에서 ")+juce::String(progress.path==0?juce::String::fromUTF8("헤드폰"):juce::String::fromUTF8("스피커"))+juce::String::fromUTF8("를 선택하고 왼쪽 재생 환경·출력 배정에서 채널 연결을 확인하세요.");
        if(required==3)return juce::String::fromUTF8("왼쪽 공간 구성에서 필요한 계산과 적용을 마치세요. 마지막 정상 적용 상태는 유지됩니다.");
        return value.next.isNotEmpty()?value.next:juce::String::fromUTF8("선택한 출력 채널을 지정하고 적용하세요.");
    }
    void visibilityChanged() override{if(isShowing())activatePage();else stopTimer();}
    void timerCallback() override{if(isShowing())refresh();else stopTimer();}
    void queueSave(){dirty=true;triggerAsyncUpdate();}
    void handleAsyncUpdate() override{const juce::ScopedValueSetter<bool> guard(handlingUpdate,true);const bool activate=activationPending;activationPending=false;if(isShowing()||activate)refresh();writeProgress();if(layoutDirty){layoutDirty=false;if(onPreferredSizeChanged)onPreferredSizeChanged();}}
    bool storeProgress() const
    {return file.getParentDirectory().createDirectory().wasOk()&&file.replaceWithText(juce::JSON::toString(progress.serialise()));}
    void writeProgress()
    {
        if(!dirty)return;
        const bool ok=storeProgress();
        dirty=!ok;saved.setText(ok?juce::String::fromUTF8("안내 진행 상황을 저장했습니다. 오디오 설정은 프로젝트에서 저장하세요."):juce::String::fromUTF8("안내 진행 상황을 저장하지 못했습니다. 프로젝트와 오디오 설정은 바뀌지 않았습니다."),juce::dontSendNotification);
        updateContentLayout();
    }
    juce::File file;SetupProgress progress;SetupSnapshot snapshot;bool offer=false,dirty=false,editorReturn=false,detailsExpanded=false,layoutDirty=false;int current=0;std::vector<int> visited;
    std::function<void()> onPreferredSizeChanged;juce::String layoutKey;int lastPreferredHeight=0;bool handlingUpdate=false,activationPending=false;
    juce::Label heading,hint,saved,routeLabel;juce::TextEditor summary,body,details;juce::ComboBox path;
    std::array<juce::TextButton,3> steps;juce::TextButton start,open,startupToggle,action,previous,next,saveProject,detailsToggle,optionalCorrection;
};
}
