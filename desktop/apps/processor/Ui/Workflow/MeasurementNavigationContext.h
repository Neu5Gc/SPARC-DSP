#pragma once
#include "JuceIncludes.h"
#include "UiTheme.h"
#include "Persistence/UxLabProfile.h"

namespace xtc
{
enum class MeasurementNavigationOrigin { none, correction, playback };
enum class MeasurementNavigationOwner { none, room, headphoneWorn, other };
enum class MeasurementNavigationTarget { none, correction, previousCorrectionPage, playback, room, headphoneWorn, audioStatus };
struct MeasurementNavigationSnapshot
{
    std::uint64_t projectGeneration=0;
    bool headphones=false,projectLocked=false,wornPage=false;
    MeasurementNavigationOwner owner=MeasurementNavigationOwner::none;
};
struct MeasurementNavigationPresentation
{
    juce::String message,returnCaption,activeCaption;
    MeasurementNavigationTarget returning=MeasurementNavigationTarget::correction;
    MeasurementNavigationTarget active=MeasurementNavigationTarget::none;
    int returnTab=-1;
    bool enabled=true;
};
// Transient navigation history only. Capture/result/quality state belongs to the
// child measurement page; nothing here is persisted or changes the output bank.
class MeasurementNavigationContext
{
public:
    void begin(MeasurementNavigationOrigin value,std::uint64_t project,bool headphones,int tab=-1)
    {origin=value;generation=project;phoneBank=headphones;correctionTab=tab;}
    void clear() noexcept {origin=MeasurementNavigationOrigin::none;correctionTab=-1;}
    MeasurementNavigationPresentation present(const MeasurementNavigationSnapshot& s)
    {
        if(s.projectGeneration!=generation||s.headphones!=phoneBank)clear();
        MeasurementNavigationPresentation p;
        const bool playback=origin==MeasurementNavigationOrigin::playback;
        const bool correction=origin==MeasurementNavigationOrigin::correction&&correctionTab>=0;
        p.returning=playback?MeasurementNavigationTarget::playback:correction?
            MeasurementNavigationTarget::previousCorrectionPage:MeasurementNavigationTarget::correction;
        p.returnTab=correction?correctionTab:-1;
        p.returnCaption=playback?juce::String::fromUTF8("재생으로 복귀"):correction?juce::String::fromUTF8("이전 보정 작업으로 복귀"):juce::String::fromUTF8("보정 설계 열기");
        p.message=playback?juce::String::fromUTF8("재생에서 열었습니다."):correction?juce::String::fromUTF8("출력 보정에서 열었습니다."):juce::String::fromUTF8("아래에서 측정 목적을 선택하세요.");
        p.enabled=!s.projectLocked;
        if(s.projectLocked)p.message+=juce::String::fromUTF8(" 프로젝트 작업이 끝날 때까지 기다리세요.");
        else if(s.owner==MeasurementNavigationOwner::other)
        {p.message+=juce::String::fromUTF8(" 다른 측정 작업이 진행 중입니다.");p.active=MeasurementNavigationTarget::audioStatus;p.activeCaption=juce::String::fromUTF8("오디오 상태 열기...");}
        else if(s.owner==MeasurementNavigationOwner::room&&s.wornPage)
        {p.message+=juce::String::fromUTF8(" 방 측정이 진행 중입니다.");p.active=MeasurementNavigationTarget::room;p.activeCaption=juce::String::fromUTF8("진행 중인 방 측정 보기...");}
        else if(s.owner==MeasurementNavigationOwner::headphoneWorn&&!s.wornPage)
        {p.message+=juce::String::fromUTF8(" 헤드폰 착용 SUB 측정이 진행 중입니다.");p.active=MeasurementNavigationTarget::headphoneWorn;p.activeCaption=juce::String::fromUTF8("진행 중인 착용 SUB 측정 보기...");}
        else if(s.owner!=MeasurementNavigationOwner::none)p.message+=juce::String::fromUTF8(" 페이지를 이동해도 진행 중인 측정은 계속됩니다.");
        return p;
    }
private:
    MeasurementNavigationOrigin origin=MeasurementNavigationOrigin::none;
    std::uint64_t generation=0;bool phoneBank=false;
    int correctionTab=-1;
};

class MeasurementNavigationBar final:public juce::Component,private juce::Timer,private juce::AsyncUpdater
{
public:
    MeasurementNavigationBar()
    {
        setComponentID("measurement.navigation");message.setComponentID("measurement.navigation.message");
        message.setFont(juce::FontOptions(16.f));message.setMinimumHorizontalScale(1.f);
        message.setJustificationType(juce::Justification::topLeft);message.setColour(juce::Label::textColourId,ui::textColour());
        returning.setComponentID("measurement.navigation.return");active.setComponentID("measurement.navigation.active");
        ui::styleSecondaryButton(returning);ui::styleSecondaryButton(active);
        returning.setTooltip(juce::String::fromUTF8("측정 시작·중단·재시도·적용 없이 화면만 이동합니다."));
        active.setTooltip(juce::String::fromUTF8("진행 중인 측정 화면을 엽니다. 소유자를 확인할 수 없으면 오디오 상태를 엽니다."));
        returning.onClick=[this]{dispatch(true);};active.onClick=[this]{dispatch(false);};
        addAndMakeVisible(message);addAndMakeVisible(returning);addChildComponent(active);
        message.setText(juce::String::fromUTF8("측정 목적과 이동 경로를 확인하는 중입니다. 측정 시작과 보정 적용은 해당 편집기에서 수행하세요."),juce::dontSendNotification);
        returning.setButtonText(juce::String::fromUTF8("보정 작업 열기"));returning.setEnabled(false);active.setEnabled(false);
    }
    ~MeasurementNavigationBar() override {stopTimer();cancelPendingUpdate();}
    std::function<MeasurementNavigationSnapshot()> read;
    std::function<void(MeasurementNavigationTarget,int)> onNavigate;
    void begin(MeasurementNavigationOrigin origin,std::uint64_t project,bool headphones,int tab=-1)
    {context.begin(origin,project,headphones,tab);activatePage();}
    void clearOrigin() {context.clear();activatePage();}
    void activatePage(){if(ux_lab::isReviewMode()){refreshForReview();return;}if(isShowing()){triggerAsyncUpdate();if(!isTimerRunning())startTimer(500);}}
    void refreshForReview(){if(ux_lab::isReviewMode()){stopTimer();refreshCached(true);}}
    void deactivatePage(){stopTimer();cancelPendingUpdate();}
    int getPreferredHeight(int width) const noexcept {return width<1000?108:64;}
    void refresh(){refreshCached(false);}
    void resized() override
    {
        auto a=getLocalBounds().reduced(12,8);
        auto buttons=getWidth()<1000?a.removeFromBottom(36):a.removeFromRight(active.isVisible()?498:220);
        if(active.isVisible()){active.setBounds(buttons.removeFromRight(270));buttons.removeFromRight(8);}else active.setBounds({});
        returning.setBounds(buttons.removeFromRight(220));
        if(getWidth()>=1000)a.removeFromRight(12);
        message.setBounds(a);
    }
private:
    void refreshCached(bool review)
    {
        cancelPendingUpdate();if(!isShowing()&&!(review&&ux_lab::isReviewMode()))return;
        current=context.present(read?read():MeasurementNavigationSnapshot{});
        message.setText(current.message,juce::dontSendNotification);returning.setButtonText(current.returnCaption);
        active.setButtonText(current.activeCaption);active.setVisible(current.active!=MeasurementNavigationTarget::none);
        returning.setEnabled(current.enabled);active.setEnabled(current.enabled);resized();
    }
    void dispatch(bool back)
    {
        refresh();if(!isShowing()||!current.enabled)return;
        const auto target=back?current.returning:current.active;
        if(target!=MeasurementNavigationTarget::none&&onNavigate)onNavigate(target,back?current.returnTab:-1);
    }
    void visibilityChanged() override
    {if(isShowing())activatePage();else deactivatePage();}
    void timerCallback() override{if(isShowing())triggerAsyncUpdate();else stopTimer();}
    void handleAsyncUpdate() override{refresh();}
    MeasurementNavigationContext context;MeasurementNavigationPresentation current;
    juce::Label message;juce::TextButton returning,active;
};
}
