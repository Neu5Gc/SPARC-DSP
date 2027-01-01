#pragma once
#include "JuceIncludes.h"
#include "UiTheme.h"
#include "UxLabKorean.h"
#include "PlaybackContext.h"
#include "StudioTheme.h"
#include "MeasurementComponent.h"
#include "Ui/Spatial/ListeningShortcuts.h"
#include "InlineFeatureHost.h"
#include "Ui/Routing/PlaybackOutputController.h"
#include "Ui/Routing/InputMeterStrip.h"
#include "Ui/Routing/PlaybackOutputControls.h"
#include "Ui/Spatial/PlaybackPresentation.h"
#include "Ui/Spatial/PlaybackReadiness.h"
#include <algorithm>
#include <memory>
#include <optional>
#include <vector>

namespace xtc::ui
{
enum class WorkbenchSpace { workbench, measurement, environment };
enum class WorkbenchPage { playback, setup, input, inputTone, renderer, source, timing, headphone,
    analysis, tracking, assignments, correction, subs, crossover, outputFilters, outputMatrix,
    roomMeasurement, wornMeasurement, layoutMeasurement, binauralMeasurement, headphoneMeasurement,
    project, exportIr, preferences, audioStatus, debug, xtc, sourceMimo, omniLayoutMeasurement, speakerResponse, trResponse, customMix, peaks };
struct WorkbenchDockStatus { bool trackerEnabled=false,trackerReceiving=false,connected=false,running=false,spatialReady=false,spatialLive=false,tracking=false,trackingXtc=false,
    roomMeasured=false,xtcMeasured=false,corrected=false,correctionReady=false,xtcReady=false,xtcLive=false,stereoXtc=false; juce::String material,spaceMaterial,rate;float peak=-160.f; juce::String headline, detail; PlaybackRecoveryAction recovery=PlaybackRecoveryAction::none; juce::String outputMeter; PlaybackInputPresentation input; };
struct WorkbenchDestination { WorkbenchSpace space; WorkbenchPage page; int stage; juce::String title; juce::String detail; bool preparationPrefix=false; int outputSection=-1; int playbackSection=0; bool advancedDiagnostics=false; };
inline const std::vector<WorkbenchDestination>& workbenchDestinations()
{
    // The registry supplies typed owners; playback and low-band sections are
    // projected as child tasks in the rail. Categories never open an editor. Project actions have
    // their own global toolbar owner and deliberately have no second page entry.
    static const std::vector<WorkbenchDestination> pages {
        {WorkbenchSpace::workbench,WorkbenchPage::playback,0,juce::String::fromUTF8("재생 구성"),juce::String::fromUTF8("청취 환경과 듣는 방식을 선택합니다. 연결과 상세 설정은 필요할 때 엽니다.")},
        {WorkbenchSpace::workbench,WorkbenchPage::renderer,1,juce::String::fromUTF8("공간 구성"),juce::String::fromUTF8("측정 BRIR·보간·새 공간으로 가상 스피커와 방을 구성합니다.")},
        {WorkbenchSpace::workbench,WorkbenchPage::xtc,1,juce::String::fromUTF8("XTC"),juce::String::fromUTF8("청취 출력에 맞는 가상·물리 스피커 XTC를 명시적으로 적용합니다.")},
        {WorkbenchSpace::workbench,WorkbenchPage::peaks,1,juce::String::fromUTF8("출력 피크"),juce::String::fromUTF8("실시간 출력과 보호 기록")},
        {WorkbenchSpace::workbench,WorkbenchPage::analysis,1,juce::String::fromUTF8("XTC 보고서"),juce::String::fromUTF8("현재 출력의 XTC 설계와 실제 적용된 처리의 분석")},
        {WorkbenchSpace::workbench,WorkbenchPage::input,0,juce::String::fromUTF8("입력 모니터"),juce::String::fromUTF8("수신 채널과 입력 레벨")},
        {WorkbenchSpace::workbench,WorkbenchPage::inputTone,0,juce::String::fromUTF8("입력 톤 · EQ"),juce::String::fromUTF8("프로그램 입력에 적용하는 음색")},
        {WorkbenchSpace::workbench,WorkbenchPage::source,1,juce::String::fromUTF8("BRIR 준비"),juce::String::fromUTF8("측정 응답을 그대로 사용하거나 전처리한 뒤 공간 구성으로 이동하세요.")},
        {WorkbenchSpace::workbench,WorkbenchPage::headphone,2,juce::String::fromUTF8("헤드폰 보정"),juce::String::fromUTF8("헤드폰 보정 편집과 적용 상태")},
        {WorkbenchSpace::workbench,WorkbenchPage::tracking,1,juce::String::fromUTF8("머리 추적"),juce::String::fromUTF8("실제 추적 상태와 정렬")},
        {WorkbenchSpace::workbench,WorkbenchPage::subs,2,juce::String::fromUTF8("저역·룸 보정"),juce::String::fromUTF8("다중 SUB 통합·크로스오버·물리 출력 MIMO를 실제 단계별로 편집합니다.")},
        {WorkbenchSpace::measurement,WorkbenchPage::outputFilters,2,juce::String::fromUTF8("측정 응답별 보정 설계"),juce::String::fromUTF8("룸 측정 결과로 출력별 보정 필터를 설계합니다.")},
        {WorkbenchSpace::workbench,WorkbenchPage::speakerResponse,2,juce::String::fromUTF8("스피커 응답 보정"),juce::String::fromUTF8("스피커 또는 SUB 자체의 응답을 보정합니다. 룸 측정과 재생에 같은 보정을 사용합니다.")},
        {WorkbenchSpace::workbench,WorkbenchPage::trResponse,2,juce::String::fromUTF8("TR 응답 보정"),juce::String::fromUTF8("배정된 TR을 선택해 진동 응답을 보정합니다.")},
        {WorkbenchSpace::workbench,WorkbenchPage::customMix,2,juce::String::fromUTF8("사용자 지정 출력 믹스"),juce::String::fromUTF8("렌더러 채널을 Custom 출력에 보낼 비율과 경로별 FIR을 설정합니다.")},
        {WorkbenchSpace::workbench,WorkbenchPage::sourceMimo,1,juce::String::fromUTF8("가상 소스 MIMO"),juce::String::fromUTF8("가상 소스 BRIR의 MIMO 설계·검토·명시적 적용 · 물리 출력 보정과 별도")},
        {WorkbenchSpace::measurement,WorkbenchPage::roomMeasurement,2,juce::String::fromUTF8("방·스피커 측정"),juce::String::fromUTF8("출력 보정을 위한 측정과 결과 검토")},
        {WorkbenchSpace::measurement,WorkbenchPage::wornMeasurement,2,juce::String::fromUTF8("헤드폰 착용 SUB 측정"),juce::String::fromUTF8("착용 조건의 SUB 통합 · 일반 방 측정과 별도 결과")},
        {WorkbenchSpace::measurement,WorkbenchPage::omniLayoutMeasurement,1,juce::String::fromUTF8("전지향성 · 스피커별 순차 측정"),juce::String::fromUTF8("각 스피커의 응답을 마이크 한 채널로 기록합니다.")},
        {WorkbenchSpace::measurement,WorkbenchPage::layoutMeasurement,1,juce::String::fromUTF8("양이 · 스피커 측정"),juce::String::fromUTF8("공간 응답 작성과 품질 검토")},
        {WorkbenchSpace::measurement,WorkbenchPage::binauralMeasurement,1,juce::String::fromUTF8("프로세서 입력·머리 추적"),juce::String::fromUTF8("XTC·BRIR 응답 측정과 결과 전달")},
        {WorkbenchSpace::measurement,WorkbenchPage::headphoneMeasurement,2,juce::String::fromUTF8("헤드폰 보정용 측정"),juce::String::fromUTF8("헤드폰 EQ 측정과 품질 검토")},
        {WorkbenchSpace::workbench,WorkbenchPage::correction,2,juce::String::fromUTF8("룸 보정 설계"),juce::String::fromUTF8("스피커 룸 보정 단계의 설계와 명시적 적용 · 물리 출력 MIMO 및 측정 응답별 보정과 별도")},
        {WorkbenchSpace::measurement,WorkbenchPage::exportIr,2,juce::String::fromUTF8("도구 · IR 내보내기"),juce::String::fromUTF8("측정 분류와 별도인 내보내기 도구 · 측정·준비·적용 응답 중 실제 가능한 단계 내보내기")},
        {WorkbenchSpace::environment,WorkbenchPage::setup,0,juce::String::fromUTF8("시작 안내"),juce::String::fromUTF8("실제 편집기를 사용하는 설정 안내")},
        {WorkbenchSpace::environment,WorkbenchPage::preferences,3,juce::String::fromUTF8("장치·환경 설정"),juce::String::fromUTF8("입출력 장치·버퍼·연결 및 전역 설정")},
        {WorkbenchSpace::environment,WorkbenchPage::audioStatus,3,juce::String::fromUTF8("오디오 상태·복구"),juce::String::fromUTF8("장치와 실행 오류의 원인 및 복구 · 고급 실행 진단")}
    }; return pages;
}

// A borrowed editor host and one navigation registry. No device work, apply,
// cancellation, persistence or draft ownership is transferred to this shell.
class SignalWorkbench final : public juce::Component, private juce::Timer
{
    class WorkbenchTooltips final : public juce::TooltipWindow
    {
    public:
        explicit WorkbenchTooltips(juce::Component& root) : juce::TooltipWindow(&root,650),owner(root) {}
        juce::String getTipFor(juce::Component& component) override
        {
            if(&component!=&owner&&!owner.isParentOf(&component))return {};
            // A ComboBox's label may be the hit component. Resolve its owning
            // control's help too, retaining JUCE's foreground/modal guards.
            for(auto* candidate=&component;candidate!=nullptr;candidate=candidate->getParentComponent())
            {
                const auto tip=juce::TooltipWindow::getTipFor(*candidate);
                if(tip.isNotEmpty())return tip;
                if(candidate==&owner)break;
            }
            return {};
        }
    private:
        juce::Component& owner;
    };
    class FlowStep final : public juce::TextButton
    {
    public:
        enum State { missing, ready, live };
        bool currentStep=false;
        void update(State value,bool participating,const juce::String& hint={})
        {
            const auto status=juce::String::fromUTF8(value==live?"활성":value==ready?"준비됨":"장치 연결 필요");
            auto next=hint.isNotEmpty()?hint:status;
            if(state==value&&inPath==participating&&detail==next)return;
            state=value;inPath=participating;detail=next;
            getProperties().set("inPath",inPath);
            setTooltip(getButtonText()+" · "+next+(inPath?"":juce::String::fromUTF8(" · 현재 모드에서 제외")));
            setTitle(getTooltip());repaint();
        }
        void paintButton(juce::Graphics& g,bool over,bool down) override
        {
            auto box=getLocalBounds().toFloat().reduced(.5f);
            const bool focus=hasKeyboardFocus(true)||over||down;
            const auto ink=currentStep||focus||inPath?textColour():metaColour();
            const auto dot=state==missing?metaColour().withAlpha(.68f):okColour();
            g.setColour(currentStep||focus?selectionColour():inPath?signalColour().withAlpha(.04f):subtleColour().withAlpha(.4f));
            g.fillRoundedRectangle(box,5);
            if(currentStep){g.setColour(studioDark?textColour():juce::Colour(0xff0c1d38));g.fillRect(0,getHeight()-2,getWidth(),2);}
            if(hasKeyboardFocus(true)){g.setColour(signalColour());g.drawRoundedRectangle(box,5,1);}
            auto row=getLocalBounds().reduced(8,1);
            g.setColour(dot);g.fillEllipse(float(row.getX()),float(row.getCentreY()-4),8,8);
            row.removeFromLeft(14);
            g.setColour(ink);g.setFont(StudioTheme::font(15.f,"SemiBold"));
            g.drawText(getButtonText(),row.removeFromTop(19),juce::Justification::centredLeft);
            g.setColour(state!=missing&&inPath?okColour():mutedTextColour());g.setFont(StudioTheme::font(15.f));
            if(detail.endsWith(juce::String::fromUTF8(" · 변경")))
            {
                auto end=row.removeFromRight(46);
                g.drawText(juce::String::fromUTF8(" · 변경"),end,juce::Justification::centredRight);
                g.drawText(detail.dropLastCharacters(5),row,juce::Justification::centredLeft,true);
            }
            else
            {
                auto caption=detail;
                if(getWidth()<212&&caption.startsWith("BRIR/"))caption=juce::String::fromUTF8("준비 필요 · 가져오기 / 측정");
                g.drawFittedText(caption,row,juce::Justification::centredLeft,1,.72f);
            }
        }
    private:
        State state=missing;
        bool inPath=false;
        juce::String detail;
    };
    // Every navigation row uses the same full-size, single-line title. Reasons
    // remain available through the real tooltip and accessibility description.
    class FunctionButton final : public juce::TextButton
    {
    public:
        explicit FunctionButton(const juce::String& text={}) : juce::TextButton(text) {}
        bool indentedLeaf=false;
        WorkbenchPage icon=WorkbenchPage::setup;
        void drawIcon(juce::Graphics& g) const
        {
            using P=WorkbenchPage;
            juce::Path path;
            auto line=[&](float x,float y,float x2,float y2){path.startNewSubPath(x,y);path.lineTo(x2,y2);};
            auto ring=[&](float x,float y,float r){path.addEllipse(x-r,y-r,2*r,2*r);};
            switch(icon)
            {
                case P::playback:
                    path.addRoundedRectangle(1,2,14,10,2);line(5,15,11,15);line(8,12,8,15);
                    line(7,5,10,7);path.lineTo(7,9);path.closeSubPath();break;
                case P::renderer:
                    line(8,1,15,4.5f);path.lineTo(15,11.5f);path.lineTo(8,15);path.lineTo(1,11.5f);
                    path.lineTo(1,4.5f);path.closeSubPath();line(1,4.5f,8,8);path.lineTo(15,4.5f);line(8,8,8,15);break;
                case P::xtc:
                    for(float x:{1.f,11.f}){path.addRoundedRectangle(x,2,4,12,1);ring(x+2,10,1);}
                    line(5,5,11,11);line(5,11,11,5);break;
                case P::tracking:
                    ring(8,6,3.5f);path.addCentredArc(8,15,6,4,0,-1.45f,1.45f,true);
                    line(1,6,1,3);path.lineTo(3,3);line(15,6,15,3);path.lineTo(13,3);break;
                case P::subs: case P::trResponse:
                    for(int i=0;i<5;++i){const float h=7.f-std::abs(i-2)*2.5f;line(2+3.f*i,8-h,2+3.f*i,8+h);}break;
                case P::headphone: case P::binauralMeasurement:
                    path.addRoundedRectangle(3.5f,1,9,14,4.5f);
                    for(float x:{.7f,12.6f})path.addRoundedRectangle(x,6,2.7f,5,1.35f);
                    line(8,6,8,9);line(6.5f,11,9.5f,11);break;
                case P::speakerResponse:
                    path.addRoundedRectangle(3,1,10,14,2);ring(8,10,3);ring(8,4,.7f);break;
                case P::roomMeasurement:
                    path.addRoundedRectangle(6,1,4,8,2);path.addCentredArc(8,7,5,5,0,1.57f,4.71f,true);
                    line(8,12,8,15);line(5,15,11,15);break;
                case P::preferences:
                    for(int i=0;i<3;++i){const float y=3+5.f*i,x=i==1?10.f:5.f;line(1,y,x-2,y);ring(x,y,2);line(x+2,y,15,y);}break;
                case P::source: case P::analysis: case P::audioStatus:
                    path.addRoundedRectangle(3,1,10,14,1);line(6,5,10,5);line(6,8,10,8);line(6,11,8,11);break;
                default:
                    for(float x:{4.f,12.f})for(float y:{4.f,12.f})path.addRoundedRectangle(x-2.5f,y-2.5f,5,5,1);
            }
            g.strokePath(path,juce::PathStrokeType(1.6f,juce::PathStrokeType::curved,juce::PathStrokeType::rounded),
                         juce::AffineTransform::scale(1.125f).translated(12.f,getHeight()*.5f-9));
        }
        juce::Font titleFont() const { return StudioTheme::font(15.5f,getToggleState()?"SemiBold":"Medium"); }
        juce::Rectangle<int> titleBounds() const { return getLocalBounds().withTrimmedLeft(40).withTrimmedRight(4); }
        void paintButton(juce::Graphics& graphics,bool over,bool down) override
        {
            const auto* owner=findParentComponentOfClass<SignalWorkbench>();
            if(!owner)return;
            const auto& theme=owner->palette;
            auto fill=getToggleState()?theme.choice():theme.rail();
            if(!isEnabled())fill=theme.rail();
            else if(down)fill=fill.darker(.04f);
            else if(over)fill=fill.interpolatedWith(theme.choice(),.65f);
            graphics.setColour(fill);graphics.fillRoundedRectangle(getLocalBounds().toFloat(),8.f);

            if(hasKeyboardFocus(true)){graphics.setColour(theme.focus());graphics.drawRoundedRectangle(getLocalBounds().toFloat().reduced(1),6,1);}
            graphics.setColour(isEnabled()?theme.ink():theme.secondary().withAlpha(.65f));graphics.setFont(titleFont());
            drawIcon(graphics);
            graphics.drawFittedText(getButtonText(),titleBounds(),
                indentedLeaf?juce::Justification::centredLeft:juce::Justification::centred,1,.78f);
        }
    };
public:
    SignalWorkbench(juce::Component& pageHost, PlaybackOutputController& outputs)
      : host(pageHost), controller(outputs), playbackContext(outputs)
    {
        setComponentID("workbench.shell");setWantsKeyboardFocus(true);
        getProperties().set("sparc.canonicalNavigation",true);
        addAndMakeVisible(bodyViewport);bodyViewport.setComponentID("workbench.bodyViewport");
        bodyViewport.setViewedComponent(&body,false);bodyViewport.setScrollBarsShown(true,true);
        bodyViewport.setScrollOnDragMode(juce::Viewport::ScrollOnDragMode::never);body.addAndMakeVisible(host);body.addChildComponent(playbackContext);
        addChildComponent(external);
        external.setButtonText(juce::String::fromUTF8("외부 컨볼루션 · 룸 보정 우회"));
        external.setTooltip(juce::String::fromUTF8("활성 출력 순서의 다채널 FIR 파일로 모든 출력의 보정 필터를 대체합니다."));
        external.onClick=[this]{controller.chooseExternalConvolution();};
        addChildComponent(autoRoom);
        stylePrimaryButton(autoRoom);
        autoRoom.setButtonText(juce::String::fromUTF8("자동 보정 시작"));
        autoRoom.setComponentID("studio.room.auto");
        autoRoom.onClick=[this]{if(openRoom)openRoom();};
        const char* stages[]={"① 장치·입출력","② BRIR·HRIR 재료","③ 공간 구성","④ 룸·스피커 보정","⑤ XTC"};
        for(int i=0;i<5;++i)
        {
            auto& b=flow[i];addAndMakeVisible(b);
            b.setButtonText(juce::String::fromUTF8(stages[i]));b.setComponentID("workbench.flow."+juce::String(i));
            b.onClick=[this,i]{
                if(i==1){if(openMaterials)openMaterials();return;}
                go(i==0?P::preferences:i==2?P::renderer:i==3?correctionHome():P::xtc);
            };
        }
        const P icons[]={P::preferences,P::renderer,P::tracking,P::subs,P::xtc,P::binauralMeasurement};
        for(int i=0;i<6;++i)
        {
            auto& b=railButtons[i];functionContent.addAndMakeVisible(b);b.icon=icons[i];b.indentedLeaf=true;
            b.setComponentID("workbench.menu."+juce::String(i));
            b.onClick=[this,i]{
                const P pages[]={P::preferences,P::renderer,P::tracking,correctionHome(),P::xtc,measurementDestination()};
                go(pages[i]);
            };
        }
        for(int i=0;i<2;++i)
        {
            auto& b=methods[i];addChildComponent(b);b.setComponentID("workbench.method."+juce::String(i));
            b.onClick=[this,i]{go(i==0?correctionHome():headphonesSelected()?P::sourceMimo:P::outputMatrix);};
        }
        int n=0;
        for(auto& b:outputButtons)
        {
            const int i=n++;
            addAndMakeVisible(b);b.setLookAndFeel(&palette);
            b.setComponentID("listening.device."+juce::String(i));b.setWantsKeyboardFocus(false);
            b.setButtonText(juce::String::fromUTF8(i?"헤드폰":"스피커"));
            b.onClick=[this,i]{if(!controller.editsLocked())selectOutputExplicit((PlaybackOutputType)i);};
        }
        addChildComponent(xtcBadge);xtcBadge.setJustificationType(juce::Justification::centredLeft);
        for(auto* button:{&trackingChip,&xtcMode,&channelTab,&extraLevels})
        {addChildComponent(button);styleSecondaryButton(*button);}
        channelTab.setButtonText(juce::String::fromUTF8("채널 배정"));
        channelTab.setComponentID("workbench.channels");
        channelTab.onClick=[this]{go(P::playback);};
        for(auto* action:{&spaceMaterial,&toRoom,&toXtc,&toSpace})
        {addChildComponent(action);styleSecondaryButton(*action);}
        spaceMaterial.setComponentID("workbench.space.material");
        spaceMaterial.onClick=[this]{if(openMaterials)openMaterials();};
        toRoom.setButtonText(juce::String::fromUTF8("룸·스피커 보정"));
        toXtc.setButtonText(juce::String::fromUTF8("물리 스피커 XTC"));
        toSpace.setButtonText(juce::String::fromUTF8("공간 구성"));
        toRoom.onClick=[this]{go(P::correction);};
        toXtc.onClick=[this]{if(openMeasuredXtc)openMeasuredXtc(current.page);};
        toSpace.onClick=[this]{go(P::renderer);};
        addChildComponent(resultGuide);
        trackingChip.setComponentID("workbench.tracker");
        trackingChip.onClick=[this]{go(P::tracking);};
        xtcMode.setComponentID("workbench.xtc.mode");
        xtcMode.onClick=[this]{
            if(!playbackContext.readListening||controller.editsLocked())return;
            const int mode=ListeningShortcuts::choice(playbackContext.readListening());
            if(shortcuts.select)shortcuts.select(mode==1||mode==2?3:2);
        };
        extraLevels.setButtonText(juce::String::fromUTF8("레벨"));
        extraLevels.setClickingTogglesState(true);
        extraLevels.onClick=[this]{resized();};
        addAndMakeVisible(guide);guide.setButtonText(juce::String::fromUTF8("시작 안내"));
        guide.onClick=[this]{go(P::setup);};
        addChildComponent(reportTools);reportTools.setButtonText(juce::String::fromUTF8("공간 처리 내역"));
        reportTools.onClick=[this]{if(onReport)onReport();};
        addAndMakeVisible(connection);connection.setComponentID("workbench.connection");
        connection.onClick=[this]{go(P::preferences);};
        addChildComponent(details);details.setLookAndFeel(&palette);
        details.setButtonText(juce::String::fromUTF8("청취 상세 설정"));details.setClickingTogglesState(true);
        details.onClick=[this]{resized();bodyViewport.setViewPosition(0,0);};
        playbackContext.onChanged=[this]{refresh();};
        addAndMakeVisible(shortcuts);
        shortcuts.setLookAndFeel(&palette);

        shortcuts.select=[this](int index)
        {
            if(updating||controller.editsLocked()||!playbackContext.readListening)return;
            const auto s=playbackContext.readListening();
            if(!s.editable||s.headphones!=(controller.state().selected==PlaybackOutputType::headphones))return;
            const juce::Component::SafePointer<SignalWorkbench> safe(this);
            if(index==0&&!s.headphones)
            {
                if(playbackContext.editConventionalPlayback)playbackContext.editConventionalPlayback();
            }
            else if(playbackContext.editListening)
                playbackContext.editListening(index==0||index==2,index>=2);
            if(safe)refresh();
        };
        auto& setupButton=playbackSections.front();
        for(auto& b:methods)b.getProperties().set("segment",true);
        outputSections[2].getProperties().set("segment",true);
        addChildComponent(setupButton);ui::styleSecondaryButton(setupButton);
        setupButton.setComponentID("workbench.playback.section.0");setupButton.setButtonText(juce::String::fromUTF8("출력 배정"));
        setupButton.onClick=[this]{go(WorkbenchPage::playback);if(current.page==WorkbenchPage::playback&&!hasInlineFeatureEditor())bodyViewport.setViewPosition(0,0);};
        addAndMakeVisible(functionViewport);functionViewport.setViewedComponent(&functionContent,false);
        functionViewport.setScrollBarsShown(true,false);functionViewport.setScrollOnDragMode(juce::Viewport::ScrollOnDragMode::never);
        functionViewport.setComponentID("workbench.functions");
        const char* groupIds[]={"playback","correction","measurement","devices"};
        const juce::String groupNames[]={juce::String::fromUTF8("재생 · 공간"),juce::String::fromUTF8("보정 · XTC"),juce::String::fromUTF8("측정"),juce::String::fromUTF8("장치")};
        for(size_t i=0;i<railGroups.size();++i)
        {
            auto& label=railGroups[i];functionContent.addChildComponent(label);label.setComponentID("workbench.group."+juce::String(groupIds[i]));
            label.setText(groupNames[i],juce::dontSendNotification);label.setFont(StudioTheme::font(15.f,"Bold"));
            label.setColour(juce::Label::textColourId,ui::mutedTextColour());
            label.setMinimumHorizontalScale(1.f);label.setJustificationType(juce::Justification::centredLeft);
            label.setBorderSize(juce::BorderSize<int>(0));label.setInterceptsMouseClicks(false,false);
        }

        for(auto* label:{&title,&description,&outputStatus,&outputMeter,&stateSummary})
        {
            addAndMakeVisible(*label);label->setMinimumHorizontalScale(1.f);
            label->setJustificationType(juce::Justification::centredLeft);label->setFont(juce::FontOptions(ui::bodyFontSize));
        }
        title.setFont(StudioTheme::font(26.f,"Bold"));title.setWantsKeyboardFocus(true);title.setComponentID("workbench.title");
        description.setFont(juce::FontOptions(ui::secondaryFontSize));outputStatus.setFont(juce::FontOptions(ui::secondaryFontSize));
        addAndMakeVisible(inputMeter);
        outputMeter.setComponentID("workbench.outputMeter");
        outputMeter.setFont(juce::FontOptions(ui::secondaryFontSize));
        outputMeter.setTooltip(juce::String::fromUTF8("피크는 주 장치에 보낸 샘플의 구간 최댓값입니다. 권장 입력은 필터에서 계산한 시작값입니다. 공간 경로에는 필터 기준 지연이 포함됩니다. 드라이버 값은 장치 보고치이며 실측 왕복 지연은 별도입니다."));
        stateSummary.setFont(juce::FontOptions(ui::secondaryFontSize));stateSummary.setComponentID("workbench.appliedState.summary");


        for(size_t i=0;i<workbenchDestinations().size();++i)
        {
            const auto& destination=workbenchDestinations()[i];auto button=std::make_unique<juce::TextButton>(destination.title);

            button->setComponentID("workbench.function."+juce::String((int)destination.page));
            button->setTooltip(destination.detail);ui::styleSecondaryButton(*button);
            button->onClick=[this,i]{const auto& destination=workbenchDestinations()[i];const int family=measurementFamily(destination.page);if(family>=0)go(measurementChoice[(size_t)family]);else navigate(destination);};
            addChildComponent(*button);functions.push_back(std::move(button));
        }
        for(auto* box:{&measurementTarget,&measurementMethod})
        {addChildComponent(*box);ui::styleComboBox(*box);box->setScrollWheelEnabled(false);}
        measurementTarget.setComponentID("workbench.measurement.target");measurementMethod.setComponentID("workbench.measurement.outputMethod");
        for(auto* label:{&measurementTargetLabel,&measurementMethodLabel}){addChildComponent(*label);label->setMinimumHorizontalScale(1.f);}
        measurementTargetLabel.setText(juce::String::fromUTF8("대상"),juce::dontSendNotification);
        measurementMethodLabel.setText(juce::String::fromUTF8("출력 방식"),juce::dontSendNotification);
        measurementTarget.setTitle(juce::String::fromUTF8("측정 대상"));measurementMethod.setTitle(juce::String::fromUTF8("측정 출력 방식"));
        measurementTarget.onChange=[this]
        {
            const auto family=measurementFamily(current.page);if(family<0)return;
            if(measurementTarget.getSelectedId()==3)go(WorkbenchPage::wornMeasurement);
            else if(measurementTarget.getSelectedId()==2)go(WorkbenchPage::headphoneMeasurement);
            else if(measurementTarget.getSelectedId()==4)go(WorkbenchPage::binauralMeasurement);
            else go(family==0?WorkbenchPage::layoutMeasurement:WorkbenchPage::roomMeasurement);
            syncMeasurementMenus();
        };
        measurementMethod.addItem(juce::String::fromUTF8("선택한 출력"),1);
        measurementMethod.addItem(juce::String::fromUTF8("스피커별 순차 출력"),2);
        measurementMethod.onChange=[this]
        {
            if(measurementFamily(current.page)!=1)return;
            go(measurementMethod.getSelectedId()==2?WorkbenchPage::omniLayoutMeasurement:WorkbenchPage::roomMeasurement);
            syncMeasurementMenus();
        };
        addAndMakeVisible(outputType);ui::styleComboBox(outputType);outputType.setComponentID("workbench.outputType");
        outputType.setTitle(juce::String::fromUTF8("청취 출력 선택"));
        outputType.addItem(juce::String::fromUTF8("스피커"),1);outputType.addItem(juce::String::fromUTF8("헤드폰"),2);
        outputType.onChange=[this]
        {
            if(updating||outputType.getSelectedId()<=0)return;
            selectOutputExplicit((PlaybackOutputType)(outputType.getSelectedId()-1));
        };
        const juce::String gainNames[]={juce::String::fromUTF8("전체 음량"),juce::String::fromUTF8("HP · 헤드폰"),juce::String::fromUTF8("TR · 전체"),juce::String::fromUTF8("TR · 선택 출력")};
        for(size_t i=0;i<gains.size();++i)
        {
            auto& slider=gains[i];addAndMakeVisible(slider);addAndMakeVisible(gainLabels[i]);
            gainLabels[i].setText(gainNames[i],juce::dontSendNotification);gainLabels[i].setFont(juce::FontOptions(ui::secondaryFontSize));
            gainLabels[i].setMinimumHorizontalScale(1.f);configurePlaybackLevel(slider,i==0);
            slider.setSliderStyle(juce::Slider::LinearHorizontal);slider.setTextBoxStyle(juce::Slider::TextBoxRight,false,76,34);
            ui::styleSliderTextBox(slider);slider.setComponentID("workbench.gain."+juce::String((int)i));slider.setTitle(gainNames[i]);
            slider.onValueChange=[this,i]{if(!updating&&gains[i].isEnabled()&&gains[i].isVisible())controller.setLevel((int)i,gains[i].getValue(),trChoice.getSelectedId()-1);};
        }
        addAndMakeVisible(mute);
        mute.setComponentID("workbench.mute");
        mute.onClick=[this]{
            if(controller.editsLocked())return;
            const auto db=controller.state().systemDb;
            if(db>-60.)lastAudibleDb=db;
            controller.setLevel(0,db<=-60.?lastAudibleDb:-60.,-1);
            refresh();
        };
        addAndMakeVisible(trChoice);ui::styleComboBox(trChoice);trChoice.setComponentID("workbench.trOutput");
        trChoice.setTitle(juce::String::fromUTF8("레벨을 조절할 TR 출력"));
        trChoice.setTextWhenNothingSelected(juce::String::fromUTF8("TR 미배정"));trChoice.onChange=[this]{if(!updating)refresh();};
        addChildComponent(stateToggle);ui::styleSecondaryButton(stateToggle);stateToggle.setComponentID("workbench.appliedState");
        stateToggle.setButtonText(juce::String::fromUTF8("현재 적용·편집 상태 펼치기"));
        // Canonical playback status stays in the dock. Full diagnostics have
        // their existing Audio Status owner, not another panel above this editor.
        addChildComponent(stateText);ui::styleSingleLineTextEditor(stateText);stateText.setMultiLine(true,true);stateText.setReadOnly(true);
        stateText.setScrollbarsShown(true);stateText.setFont(juce::FontOptions(ui::secondaryFontSize));stateText.setComponentID("workbench.appliedState.text");
        stateText.setTitle(juce::String::fromUTF8("현재 적용과 편집 상태 · 읽기 전용"));
        stateText.setTooltip(juce::String::fromUTF8("내용은 읽기 전용입니다. 계산·적용·취소는 이 편집기의 실제 동작을 사용합니다."));
        const juce::String sectionNames[]={juce::String::fromUTF8("저역 보정"),juce::String::fromUTF8("크로스오버"),juce::String::fromUTF8("지지 설계")};
        for(size_t i=0;i<outputSections.size();++i)
        {
            auto& button=outputSections[i];addChildComponent(button);ui::styleSecondaryButton(button);

            button.setComponentID("workbench.lowband.section."+juce::String((int)i));button.setButtonText(sectionNames[i]);
            button.onClick=[this,i]{if(!controller.editsLocked()&&sectionAvailable((int)i))go(outputSectionPage((int)i));};
        }
        addChildComponent(correctionFlow);
        correctionFlow.setText(juce::String::fromUTF8("측정   →   타깃 응답   →   필터 적용"),juce::dontSendNotification);
        correctionFlow.setJustificationType(juce::Justification::centredRight);
        body.addChildComponent(sectionReason);sectionReason.setFont(juce::FontOptions(ui::secondaryFontSize));sectionReason.setMinimumHorizontalScale(1.f);
        sectionReason.setJustificationType(juce::Justification::topLeft);sectionReason.setComponentID("workbench.lowband.reason");
        setPresentation(workbenchDestinations().front());refresh();
        setDark(false);
    }
    ~SignalWorkbench() override
    {shortcuts.setLookAndFeel(nullptr);stopTimer();sharedEditors.reset();bodyViewport.setViewedComponent(nullptr,false);functionViewport.setViewedComponent(nullptr,false);body.removeChildComponent(&host);if(outputAssignments)body.removeChildComponent(outputAssignments.getComponent());}
    void chooseHeadphones(){selectOutputExplicit(PlaybackOutputType::headphones);}
    std::function<void()> openMaterials,openRoom;
    std::function<void(WorkbenchPage)> openMeasuredXtc;
    std::function<bool(WorkbenchPage)> resultAvailable;
    WorkbenchPage measurementDestination() const noexcept
    {
        return measurementChoice[lastMeasurementFamily==1?1:0];
    }
    bool spaceSelected() const {return menuFor(current.page)==Menu::space;}
    void openMeasurement(){go(measurementDestination());}
    void showMaterialStep(bool open)
    {
        materialStep=open;
        updateFlowSelection();
    }
    void updateFlowSelection()
    {
        const auto selected=menuFor(current.page);
        const int stage=materialStep||selected==Menu::measurement?1:selected==Menu::device?0:
            selected==Menu::space||selected==Menu::tracking?2:selected==Menu::correction?3:selected==Menu::xtc?4:-1;
        for(int i=0;i<5;++i)
            if(flow[i].currentStep!=(i==stage)){flow[i].currentStep=i==stage;flow[i].repaint();}
    }
    std::function<void(bool)> themeChanged;
    std::function<void(juce::String)> displayMode;
    juce::Label xtcBadge;
    bool xtcLive=false;
    void setDark(bool dark)
    {
        const bool changed=studioDark!=dark;
        studioDark=dark;
        palette.refreshColours();
        if(auto* appTheme=dynamic_cast<StudioTheme*>(&juce::LookAndFeel::getDefaultLookAndFeel()))
            appTheme->refreshColours();
        if(changed)
        {
            sendLookAndFeelChange();
            // Editable text and slider value labels cache their own colours.
            const auto sync=[](auto& visit,juce::Component& node)->void {
                if(auto* editor=dynamic_cast<juce::TextEditor*>(&node)){
                    ui::applyEditableTextColours(*editor);
                    editor->applyColourToAllText(textColour(),true);
                }
                if(auto* slider=dynamic_cast<juce::Slider*>(&node))ui::styleSliderTextBox(*slider);
                if(auto* box=dynamic_cast<juce::ComboBox*>(&node))ui::styleComboBox(*box);
                for(auto* child:node.getChildren())visit(visit,*child);
            };
            sync(sync,*this);
        }
        getProperties().set("studioDark",dark);
        xtcBadge.setColour(juce::Label::backgroundColourId,juce::Colours::transparentBlack);
        xtcBadge.setColour(juce::Label::textColourId,metaColour());

        for(auto* label:{&title,&description,&outputStatus,&outputMeter,&stateSummary})
            label->setColour(juce::Label::textColourId,label==&title?palette.ink():palette.secondary());
        for(auto& label:gainLabels)label.setColour(juce::Label::textColourId,palette.ink());
        for(auto& label:railGroups)label.setColour(juce::Label::textColourId,metaColour());

        if(themeChanged)themeChanged(dark);
        repaint();
    }
    std::function<bool(bool)> selectLayoutMicrophones;
    std::function<void(const WorkbenchDestination&)> onNavigate;
    std::function<void()> onReviewOutput; // Compatibility only; no second output-review entry.
    PlaybackContext& context() noexcept {return playbackContext;}
    std::function<void()> onReport,onSourceMimo,onOutputContextChanged,onAdvancedDiagnostics;
    std::function<juce::String()> readSourceMimoPrerequisite;
    void setOutputAssignments(juce::Component& editor,std::function<int(int)> preferredHeight)
    {outputAssignments=&editor;assignmentHeight=std::move(preferredHeight);body.addChildComponent(editor);resized();}
    void scrollToOutputAssignments()
    {if(current.page==WorkbenchPage::playback&&outputAssignments&&!hasInlineFeatureEditor())bodyViewport.setViewPosition(0,outputAssignments->getY());}
    void showPlaybackOutputReview()
    {scrollToOutputAssignments();}
    int currentOutputSection() const noexcept{return current.outputSection;}
    static WorkbenchPage outputSectionPage(int section)
    {return section==1?WorkbenchPage::crossover:section==2?WorkbenchPage::outputMatrix:WorkbenchPage::subs;}
    ui::InlineFeatureHost* sharedInlineFeatureHost()
    {
        if(!sharedEditors)
        {
            const juce::Component::SafePointer<SignalWorkbench> safe(this);
            sharedEditors=std::make_unique<ui::InlineFeatureHost>(body);
            body.addChildComponent(*sharedEditors);
            sharedEditors->onFirstEditorOpening=[safe]
            {
                if(safe && !safe->inlineReturnScroll) safe->inlineReturnScroll = safe->bodyViewport.getViewPosition();
            };
            sharedEditors->onStackChanged=[safe]
            {
                // Dismissal/pop is already asynchronous. Coalesce enclosing
                // presentation until content callbacks have completely unwound.
                juce::MessageManager::callAsync([safe]
                {
                    if(!safe)return;
                    if(safe->sharedEditors&&!safe->sharedEditors->active()&&safe->pendingDestination)
                    {const auto next=*safe->pendingDestination;safe->pendingDestination.reset();safe->inlineReturnScroll.reset();safe->navigate(next);}
                    else if(safe->sharedEditors&&!safe->sharedEditors->active()&&safe->dedicatedEditorLeaf())
                        safe->localInlineStatus=juce::String::fromUTF8("편집 닫힘");
                    if(!safe)return;
                    safe->resized();
                    if(!safe->hasInlineFeatureEditor() && safe->inlineReturnScroll)
                    {
                        safe->bodyViewport.setViewPosition(*safe->inlineReturnScroll);
                        safe->inlineReturnScroll.reset();
                    }
                });
            };
        }
        sharedEditors->setRootEditorPersistent(dedicatedEditorLeaf());return sharedEditors.get();
    }
    bool hasInlineFeatureEditor() const noexcept {return sharedEditors&&sharedEditors->active();}
    void invalidateFeatureEditors()
    {pendingDestination.reset();inlineReturnScroll.reset();if(sharedEditors)sharedEditors->invalidateSoon();}
    std::function<PlaybackPresentation()> readPlayback;
    std::function<WorkbenchDockStatus()> readDockStatus;
    std::function<void(PlaybackRecoveryAction)> onRecovery; // Status is read-only; use the marked canonical function.
    std::function<bool()> isDisconnectedReview, measuredBrirRequired;
    WorkbenchPage currentPage() const noexcept {return current.page;}
    void go(WorkbenchPage page)
    {
        const bool advancedDiagnostics=page==WorkbenchPage::debug;const bool assignments=page==WorkbenchPage::assignments;const int section=page==WorkbenchPage::crossover?1:page==WorkbenchPage::outputMatrix?2:page==WorkbenchPage::subs?0:-1;
        const bool prefix=page==WorkbenchPage::timing;
        page=normalisePage(page);
        if(prefix)page=WorkbenchPage::source;
        for(const auto& destination:workbenchDestinations())if(destination.page==page){auto requested=destination;requested.preparationPrefix=prefix;requested.advancedDiagnostics=advancedDiagnostics;requested.outputSection=section;navigate(requested);
            if(assignments&&current.page==WorkbenchPage::playback&&outputAssignments&&!hasInlineFeatureEditor()){bodyViewport.setViewPosition(0,outputAssignments->getY());outputAssignments->grabKeyboardFocus();}
            return;}
        if(page==WorkbenchPage::project)navigate(projectContext());
    }
    bool inputAuthoringSelected() const noexcept {return current.page==WorkbenchPage::input;}
    void reflectLegacyPage(int index)
    {
        if(sharedEditors&&sharedEditors->active())return;
        if(legacyPage(current.page)==index){if(normalisePage(current.page)!=current.page)presentPage(current.page);return;}
        const auto page=index==0?WorkbenchPage::playback:index==1?WorkbenchPage::renderer:index==2?WorkbenchPage::correction:index==3?WorkbenchPage::preferences:index==4?WorkbenchPage::project:index==5?WorkbenchPage::audioStatus:index==6?WorkbenchPage::exportIr:index==8?WorkbenchPage::debug:WorkbenchPage::setup;
        presentPage(page);
    }
    static int legacyPage(WorkbenchPage page)
    {
        switch(page){case WorkbenchPage::playback:case WorkbenchPage::assignments:case WorkbenchPage::input:case WorkbenchPage::inputTone:return 0;
        case WorkbenchPage::renderer:case WorkbenchPage::xtc:case WorkbenchPage::sourceMimo:case WorkbenchPage::source:case WorkbenchPage::timing:case WorkbenchPage::headphone:case WorkbenchPage::peaks:case WorkbenchPage::analysis:case WorkbenchPage::tracking:case WorkbenchPage::omniLayoutMeasurement:case WorkbenchPage::layoutMeasurement:case WorkbenchPage::binauralMeasurement:case WorkbenchPage::headphoneMeasurement:return 1;
        case WorkbenchPage::correction:case WorkbenchPage::subs:case WorkbenchPage::crossover:case WorkbenchPage::outputFilters:case WorkbenchPage::speakerResponse:case WorkbenchPage::trResponse:case WorkbenchPage::customMix:case WorkbenchPage::outputMatrix:case WorkbenchPage::roomMeasurement:case WorkbenchPage::wornMeasurement:return 2;
        case WorkbenchPage::preferences:return 3;case WorkbenchPage::project:return 4;case WorkbenchPage::audioStatus:case WorkbenchPage::debug:return 5;case WorkbenchPage::exportIr:return 6;case WorkbenchPage::setup:return 7;}return 0;
    }
    void presentPage(WorkbenchPage page)
    {if(sharedEditors&&sharedEditors->active())return;const bool advancedDiagnostics=page==WorkbenchPage::debug;const int section=page==WorkbenchPage::crossover?1:page==WorkbenchPage::outputMatrix?2:page==WorkbenchPage::subs?0:-1;page=normalisePage(page);if(page==WorkbenchPage::sourceMimo&&unavailableReason(page).isNotEmpty())return;if(page==WorkbenchPage::timing)page=WorkbenchPage::source;for(const auto& destination:workbenchDestinations())if(destination.page==page){auto shown=destination;shown.outputSection=section;shown.advancedDiagnostics=advancedDiagnostics;setPresentation(shown);return;}if(page==WorkbenchPage::project)setPresentation(projectContext());}
    // Tab/Shift+Tab and focused controls retain JUCE's normal keyboard behavior.
    // The shell has no feature shortcuts or hidden alternative navigation routes.
    bool handleShortcut(const juce::KeyPress& key)
    {
        if(sharedEditors&&sharedEditors->active()&&key.getKeyCode()==juce::KeyPress::escapeKey)return sharedEditors->keyPressed(key);
        if(key.getKeyCode()==juce::KeyPress::escapeKey&&stateText.isVisible())
        {stateExpanded=false;updateStateVisibility();resized();stateToggle.grabKeyboardFocus();return true;}
        if(measurementFamily(current.page)<0 || (sharedEditors&&sharedEditors->active()))return false;
        // editsLocked() also covers a running measurement, which must still accept Stop.
        if(controller.correctionTransferBlocker()==PlaybackOutputController::CorrectionTransferBlocker::project)return false;
        const auto forward=[&key](auto&& self,juce::Component& page)->bool
        {
            if(!page.isVisible()||!page.isEnabled())return false;
            if(auto* measurement=dynamic_cast<MeasurementComponent*>(&page))
                return measurement->handleShortcutKeyPress(key);
            for(auto* child:page.getChildren())
                if(self(self,*child))return true;
            return false;
        };
        return forward(forward,host);
    }
    void resized() override
    {
        auto workspace=getLocalBounds();const bool compact=getWidth()<1180;
        const bool headphones=controller.state().selected==PlaybackOutputType::headphones;
        const bool tr=trChoice.getNumItems()>0;
        const bool showLevels=(headphones||tr)&&extraLevels.getToggleState();
        dockBounds=workspace.removeFromTop(140+(showLevels?54:0));
        auto dock=dockBounds;
        auto top=dock.removeFromTop(46).reduced(10,3);
        connection.setBounds(top.removeFromRight(211));
        extraLevels.setVisible(headphones||tr);
        top.removeFromRight(6);
        extraLevels.setBounds(top.removeFromRight(66));
        top.removeFromRight(8);guide.setBounds(top.removeFromRight(110));
        auto modeRow=dock.removeFromTop(54).reduced(10,2);
        deviceWell=modeRow.removeFromLeft(getWidth()<960?154:184);
        auto devices=deviceWell.reduced(3);
        for(auto& b:outputButtons)b.setBounds(devices.removeFromLeft((deviceWell.getWidth()-6)/2));
        modeRow.removeFromLeft(28);
        modeWell=modeRow.removeFromLeft(getWidth()<960?320:compact?360:456);shortcuts.setBounds(modeWell.reduced(3));
        modeRow.removeFromLeft(8);
        mute.setBounds(modeRow.removeFromLeft(40).withSizeKeepingCentre(40,40));
        modeRow.removeFromLeft(4);
        gains[0].setBounds(modeRow.removeFromLeft(juce::jlimit(180,210,modeRow.getWidth()-100)));
        modeRow.removeFromLeft(12);
        meters=modeRow.removeFromLeft(std::min(300,modeRow.getWidth()));
        gainLabels[0].setBounds({});outputType.setBounds({});
        inputMeter.setBounds({});outputStatus.setBounds({});outputMeter.setBounds({});
        trChoice.setVisible(showLevels&&tr);
        if(showLevels)
        {
            auto levels=dock.removeFromTop(54).reduced(12,0);
            const int n=(headphones?1:0)+(tr?2:0),cell=levels.getWidth()/n;
            for(size_t i=1;i<4;++i)
                if(i==1?headphones:tr)placeGain(i,levels.removeFromLeft(cell).reduced(5,0));
        }
        for(size_t i=1;i<4;++i){gains[i].setVisible(showLevels&&(i==1?headphones:tr));gainLabels[i].setVisible(gains[i].isVisible());}
        auto path=dock.reduced(12,0);
        const int part=(path.getWidth()-4*18)/5;
        updateFlowSelection();
        for(int i=0;i<5;++i)
        {
            flow[i].setBounds(path.removeFromLeft(part));path.removeFromLeft(18);
        }
        const int rail=navigationWidth();

        functionViewport.setBounds(workspace.removeFromLeft(rail).reduced(9,10));
        const bool measuring=measurementFamily(current.page)>=0&&!(sharedEditors&&sharedEditors->active());
        const bool trackingPage=current.page==P::tracking;
        title.setVisible(!trackingPage);
        const int margin=compact?14:28;
        auto editor=workspace.reduced(margin,trackingPage?0:3);
        editor=editor.withSizeKeepingCentre(std::min(1080,editor.getWidth()),editor.getHeight());
        auto heading=editor.removeFromTop(trackingPage?0:42);
        if(current.page==P::playback)details.setBounds(heading.removeFromRight(134).reduced(0,4));
        const auto selected=menuFor(current.page);
        reportTools.setVisible(current.page==P::audioStatus);
        if(reportTools.isVisible())reportTools.setBounds(heading.removeFromRight(172));
        autoRoom.setVisible(selected==Menu::correction&&!headphones);
        if(autoRoom.isVisible())
        {
            heading.removeFromRight(bodyViewport.getScrollBarThickness());
            correctionFlow.setBounds(heading.removeFromRight(254));
            autoRoom.setEnabled(!controller.editsLocked());
        }
        const bool xtcPage=selected==Menu::xtc;
        const bool withTracker=current.page==P::preferences;
        spaceMaterial.setVisible(selected==Menu::space);
        if(spaceMaterial.isVisible())spaceMaterial.setBounds(heading.removeFromRight(std::clamp(heading.getWidth()-140,0,360)).reduced(0,2));
        if(withTracker)trackingChip.setBounds(heading.removeFromRight(216).reduced(0,2));
        const bool showResults=measuring&&hasResult;
        for(auto* b:{&toRoom,&toXtc,&toSpace})b->setVisible(showResults);
        resultGuide.setVisible(showResults);
        if(showResults)
        {
            auto actions=editor.removeFromTop(42);
            for(auto* b:{&toRoom,&toXtc,&toSpace})b->setBounds(actions.removeFromLeft(std::min(176,editor.getWidth()/3)).reduced(3,1));
            resultGuide.setBounds(editor.removeFromTop(28));
        }
        trackingChip.setVisible(withTracker);xtcMode.setVisible(xtcPage);
        xtcBadge.setVisible(xtcPage&&!compact);
        if(xtcPage)
        {
            auto chips=heading.withTrimmedLeft(189).reduced(0,1);
            xtcMode.setBounds(chips.removeFromLeft(178));
            chips.removeFromRight(bodyViewport.getScrollBarThickness());
            xtcBadge.setBounds(chips.removeFromRight(xtcLive?154:94));
            heading.setWidth(186);
        }
        details.setVisible(current.page==P::playback);
        if(stateToggle.isVisible())
        {
            stateToggle.setBounds(heading.removeFromRight(260));heading.removeFromRight(10);
        }
        title.setBounds(heading.translated(-5,0));
        const bool localReason=!measuring&&!stateToggle.isVisible()&&current.page!=WorkbenchPage::sourceMimo&&unavailableReason(current.page).isNotEmpty();
        const bool contextVisible=!measuring&&(stateToggle.isVisible()||localReason);
        auto context=editor.removeFromTop(contextVisible?24:0);
        description.setVisible(localReason);description.setBounds(localReason?context:juce::Rectangle<int>{});
        // Reuse the actual owner status in the context line. Its complete
        // installed/draft details remain in the existing read-only disclosure.
        stateSummary.setBounds(stateToggle.isVisible()?context:juce::Rectangle<int>{});editor.removeFromTop(contextVisible?4:0);
        if(stateText.isVisible()){stateText.setBounds(editor.removeFromTop(std::min(160,std::max(80,editor.getHeight()/3))));editor.removeFromTop(6);}
        const bool measurementPage=measurementFamily(current.page)>=0&&!(sharedEditors&&sharedEditors->active());
        const bool showMethod=measurementPage&&measurementFamily(current.page)==1;
        measurementTarget.setVisible(measurementPage);measurementMethod.setVisible(showMethod);
        measurementTargetLabel.setVisible(measurementPage);measurementMethodLabel.setVisible(showMethod);
        const auto menu=menuFor(current.page);
        tabBounds={};segmentWell={};channelWell={};
        if(menu!=Menu::tracking&&menu!=Menu::project)
        {
            auto row=editor.removeFromTop(measurementPage?46:44);
            if(menu==Menu::correction&&!headphones)
            {
                autoRoom.setBounds(row.removeFromLeft(192).reduced(0,2));
                row.removeFromLeft(10);
                // External convolution and the matrix back action are mutually exclusive.
                external.setBounds(row.withWidth(std::min(256,row.getWidth())).reduced(0,2));
                methods[0].setBounds(row.removeFromLeft(160).reduced(0,2));
            }
            if((menu==Menu::correction&&headphones)||measurementPage)
            {
                segmentWell=row.removeFromLeft(std::min(216,row.getWidth()/2));
                auto toggle=segmentWell.reduced(3);
                if(measurementPage)tabBounds=toggle;
                else
                {
                    methods[0].setBounds(toggle.removeFromLeft((toggle.getWidth()-4)/2));
                    methods[1].setBounds(toggle.withTrimmedLeft(4));
                    outputSections[2].setBounds(methods[1].getBounds());
                }
                row.removeFromLeft(16);

            }
            if(measurementPage)
            {
                if(showMethod&&row.getWidth()<400){editor.removeFromTop(4);row=editor.removeFromTop(42);}
                if(showMethod)
                {
                    measurementMethod.setBounds(row.removeFromRight(std::min(202,row.getWidth()/2)));
                    measurementMethodLabel.setBounds(row.removeFromRight(72));
                    row.removeFromRight(12);
                }
                measurementTargetLabel.setBounds(row.removeFromLeft(40));measurementTarget.setBounds(row);
            }
            else
            {
                if(menu==Menu::correction)
                {
                    if(headphones)correctionFlow.setBounds(row.removeFromRight(std::min(254,row.getWidth())));
                    if(current.outputSection!=2)
                    {
                        editor.removeFromTop(4);
                        row=editor.removeFromTop(42);
                    }
                }
                tabBounds=row;
            }
            editor.removeFromTop(8);
        }
        layoutFunctions();
        // The retained editors own different inner insets. Align their first card with the tab strip.
        const bool inlineEditor=hasInlineFeatureEditor();
        const int inset=inlineEditor?12:current.page==P::renderer||current.page==P::xtc?16:
            current.page==P::input?14:current.page==P::analysis?18:
            current.page==P::preferences||current.page==P::correction||trackingPage?4:0;
        const int lift=inlineEditor?8:trackingPage?0:std::min(6,inset);
        editor=editor.expanded(inset,0).withTop(editor.getY()-lift);
        bodyViewport.setBounds(editor.getIntersection(workspace));
        // Deep retained editors have a real minimum canvas. Only this viewport
        // scrolls when needed; listening controls and navigation remain fixed.
        const int scroll=bodyViewport.getScrollBarThickness();
        if(sharedEditors&&sharedEditors->active())
        {
            body.setSize(std::max(1,bodyViewport.getWidth()),std::max(1,bodyViewport.getHeight()));
            host.setVisible(false);playbackContext.setVisible(false);if(outputAssignments)outputAssignments->setVisible(false);
            sectionReason.setVisible(false);sharedEditors->setRootEditorPersistent(dedicatedEditorLeaf());
            sharedEditors->setBounds(body.getLocalBounds());sharedEditors->toFront(false);repaint();return;
        }
        const bool playback=current.page==WorkbenchPage::playback;
        playbackContext.setVisible(playback&&details.getToggleState());
        if(outputAssignments)outputAssignments->setVisible(playback);
        sectionReason.setVisible(current.page==WorkbenchPage::subs&&!sectionAvailable(current.outputSection));
        if(current.page==WorkbenchPage::sourceMimo)
        {
            body.setSize(std::max(1,bodyViewport.getWidth()),std::max(180,bodyViewport.getHeight()));host.setVisible(false);
            const auto status=sourceMimoStatus();
            auto area=body.getLocalBounds().reduced(18);sectionReason.setVisible(true);sectionReason.setText(status,juce::dontSendNotification);
            sectionReason.setBounds(area.removeFromTop(std::max(34,(int)std::ceil(ui::calculateTextHeight(status,(float)area.getWidth(),sectionReason.getFont()))+8)));repaint();return;
        }
        if(current.page==WorkbenchPage::inputTone)
        {
            body.setSize(std::max(1,bodyViewport.getWidth()),std::max(180,bodyViewport.getHeight()));host.setVisible(false);
            auto area=body.getLocalBounds().reduced(18);sectionReason.setVisible(true);
            sectionReason.setText(inputToneStatus(),juce::dontSendNotification);
            sectionReason.setBounds(area.removeFromTop(34));repaint();return;
        }
        if(current.page==WorkbenchPage::subs)
        {
            body.setSize(std::max(1,bodyViewport.getWidth()),std::max(400,bodyViewport.getHeight()));
            if(current.outputSection==2&&sectionAvailable(2))
            {sectionReason.setVisible(true);sectionReason.setText(controller.editsLocked()?juce::String::fromUTF8("현재 작업이 물리 출력 MIMO 편집을 잠갔습니다."):
                localInlineStatus.isNotEmpty()?localInlineStatus:juce::String::fromUTF8("표시할 물리 출력 MIMO 편집기가 없습니다."),juce::dontSendNotification);}
            auto area=body.getLocalBounds();sectionReason.setBounds(sectionReason.isVisible()?area.removeFromTop(62).reduced(8,3):juce::Rectangle<int>{});
            host.setVisible(sectionAvailable(current.outputSection)&&current.outputSection!=2);
            host.setBounds(area);repaint();return;
        }
        if(current.page==WorkbenchPage::playback)
        {
            const int available=std::max(1,bodyViewport.getHeight());
            const int width=std::max(1,bodyViewport.getWidth()-scroll);
            const bool more=details.getToggleState();
            playbackContext.setVisible(more);
            const int contextHeight=more?playbackContext.preferredContentHeight(width)+10:0;
            const int assignmentsHeight=outputAssignments&&assignmentHeight?assignmentHeight(width):0;
            body.setSize(width,std::max(available,contextHeight+assignmentsHeight));
            playbackContext.setBounds(0,0,width,std::max(0,contextHeight-10));
            if(outputAssignments)outputAssignments->setBounds(0,contextHeight,width,assignmentsHeight);
            host.setVisible(false);host.setBounds({});repaint();return;
        }
        if(usesResponsiveOwner(current.page))
        {
            // These owners reflow and own their vertical detail viewport. Pass
            // the real client width instead of adding a second horizontal pane.
            body.setSize(std::max(1,bodyViewport.getWidth()),std::max(1,bodyViewport.getHeight()));
            host.setBounds(body.getLocalBounds());repaint();return;
        }
        const bool vertical=bodyViewport.getHeight()<552;
        const int width=std::max(960,bodyViewport.getWidth()-(vertical?scroll:0));
        const bool horizontal=width>bodyViewport.getWidth()-(vertical?scroll:0);
        body.setSize(width,std::max(552,bodyViewport.getHeight()-(horizontal?scroll:0)));
        host.setBounds(body.getLocalBounds());repaint();
    }
    void paint(juce::Graphics& graphics) override
    {
        graphics.fillAll(palette.background());graphics.setColour(palette.rail());graphics.fillRect(dockBounds);
        graphics.setColour(palette.bar());graphics.fillRect(dockBounds.withHeight(46));
        if(xtcBadge.isVisible())
        {
            graphics.setColour(xtcLive?okColour():metaColour());
            graphics.fillEllipse(float(xtcBadge.getX()-12),float(xtcBadge.getBounds().getCentreY()-4),8.f,8.f);
        }
        for(auto well:{deviceWell,modeWell,segmentWell,channelWell})
        {
            if(well.isEmpty())continue;
            graphics.setColour(palette.bar());graphics.fillRoundedRectangle(well.toFloat(),8.f);
            graphics.setColour(well==segmentWell?palette.line():palette.choice());graphics.drawRoundedRectangle(well.toFloat().reduced(.5f),8.f,1.f);
        }
        graphics.setColour(palette.secondary().withAlpha(.45f));
        graphics.drawVerticalLine(deviceWell.getRight()+14,float(deviceWell.getY()+5),float(deviceWell.getBottom()-5));
        graphics.setColour(palette.line());graphics.drawHorizontalLine(dockBounds.getBottom()-1,0.f,(float)getWidth());
        const int rail=navigationWidth();
        graphics.setColour(palette.rail());graphics.fillRect(0,dockBounds.getBottom(),rail,getHeight()-dockBounds.getBottom());
        graphics.setColour(palette.line());graphics.drawVerticalLine(rail,(float)dockBounds.getBottom(),(float)getHeight());
        graphics.setColour(metaColour());
        for(int i=0;i<4;++i)
        {
            const auto p=flow[i].getBounds().toFloat();
            const float x=p.getRight()+6,y=p.getCentreY();
            graphics.drawLine(x-3,y,x+8,y,1.3f);
            graphics.drawLine(x+4,y-4,x+8,y,1.3f);graphics.drawLine(x+4,y+4,x+8,y,1.3f);
        }
        auto meter=meters;
        for(int i=0;i<2;++i)
        {
            auto line=meter.removeFromTop(18);
            graphics.setColour(palette.secondary());graphics.setFont(15.f);
            graphics.drawText(juce::String::fromUTF8(i?"출력":"입력"),line.removeFromLeft(32),juce::Justification::centred);
            auto track=line.reduced(3,6);
            const float value=juce::jlimit(0.f,1.f,(peaks[i]+60.f)/60.f);
            for(int x=0;x<track.getWidth()-2;x+=4)
            {
                float f=float(x)/track.getWidth();
                graphics.setColour(f>=value?palette.choice():f>.95f?dangerColour():f>.73f?warningColour():okColour());
                graphics.fillRect(track.getX()+x,track.getY(),3,track.getHeight());
            }
        }
    }
    void refresh()
    {
        const juce::ScopedValueSetter<bool> guard(updating,true);const auto& state=controller.state();const auto& bank=state.active();
        // Resolve the current TR selection before reading its gain. A topology
        // change must never display the old output's number beside a new channel.
        const auto& outputs=bank.legacyBindings?bank.routing.outputChannels:state.layout.outputChannels;
        juce::String key;for(size_t i=0;i<outputs.size();++i)if(i<32&&playbackOptionalIncluded(state,(int)i,OutputRole::tr))key+=juce::String((int)i)+"|";
        const bool dockChanged=key!=trKey||!lastOutput||*lastOutput!=state.selected;
        if(key!=trKey)
        {
            trKey=key;const int selected=trChoice.getSelectedId();trChoice.clear(juce::dontSendNotification);
            for(size_t i=0;i<outputs.size();++i)if(i<32&&playbackOptionalIncluded(state,(int)i,OutputRole::tr))
                trChoice.addItem(juce::String::fromUTF8("출력 ")+juce::String((int)i+1),(int)i+1);
            trChoice.setSelectedId(selected,juce::dontSendNotification);
            if(trChoice.getSelectedId()==0&&trChoice.getNumItems()>0)trChoice.setSelectedItemIndex(0,juce::dontSendNotification);
        }
        const bool locked=controller.editsLocked();
        updateOutputSectionPresentation();outputType.setSelectedId((int)state.selected+1,juce::dontSendNotification);outputType.setEnabled(!locked);
        const auto selection=playbackContext.readListening?playbackContext.readListening():ListeningSelection{};
        shortcuts.refresh(selection,!locked&&playbackContext.readListening
            &&selection.headphones==(state.selected==PlaybackOutputType::headphones));
        if(displayMode)
        {
            const char* names[]={"채널기반 재생","공간음향 재생","스테레오 XTC","공간음향 XTC"};
            const int i=ListeningShortcuts::choice(selection);
            displayMode(juce::String::fromUTF8(selection.headphones?"헤드폰 · ":"스피커 · ")+juce::String::fromUTF8(i<0?"직접 출력":names[i]));
        }
        const int selectedTr=trChoice.getSelectedId()-1;
        const double values[]={state.systemDb,bank.headphoneDb,bank.trGroupDb,juce::isPositiveAndBelow(selectedTr,32)?bank.trDb[(size_t)selectedTr]:0.};
        for(size_t i=0;i<gains.size();++i)
        {gains[i].setValue(values[i],juce::dontSendNotification);gains[i].setEnabled(!locked&&(i!=1||state.selected==PlaybackOutputType::headphones)&&(i<2||trChoice.getNumItems()>0)&&(i!=3||selectedTr>=0));}
        if(state.systemDb>-60.)lastAudibleDb=state.systemDb;
        mute.setEnabled(!locked);
        mute.setToggleState(state.systemDb<=-60.,juce::dontSendNotification);
        mute.setTitle(juce::String::fromUTF8(mute.getToggleState()?"음소거 해제":"음소거"));
        mute.setTooltip(mute.getTitle());
        trChoice.setEnabled(!locked&&trChoice.getNumItems()>0);
        juce::String status=korean::text(controller.status());PlaybackRecoveryAction recovery=PlaybackRecoveryAction::none;
        if(readDockStatus)
        {
            auto health=readDockStatus();
            const bool completed=measurementFamily(current.page)>=0&&resultAvailable&&resultAvailable(current.page);
            if(hasResult!=completed){hasResult=completed;resized();}
            if(completed)
            {
                const bool speakers=!headphonesSelected();
                toRoom.setEnabled(speakers&&!locked);
                toXtc.setEnabled(speakers&&!locked);
                toSpace.setEnabled(!locked);
                resultGuide.setText(juce::String::fromUTF8(!speakers?
                    "룸 보정·물리 XTC는 스피커 출력에서 사용합니다. 공간 구성은 BRIR WAV 저장 후 연결하세요.":
                    current.page==P::binauralMeasurement?
                    "양 귀 4채널은 XTC 초안으로 전달합니다. 공간 구성은 BRIR WAV 저장 후 연결하세요.":
                    "룸 보정은 방 실측 사용 · XTC는 보정 후 양귀 BRIR 필요 · 공간 구성은 BRIR WAV 연결"),juce::dontSendNotification);
            }
            const auto materialText=juce::String::fromUTF8("BRIR/HRIR · ")+(health.spaceMaterial.isEmpty()
                ?juce::String::fromUTF8("불러오기"):health.spaceMaterial);
            spaceMaterial.setButtonText(materialText.length()>32?materialText.substring(0,29)+"...":materialText);
            spaceMaterial.setTooltip(materialText);
            if(xtcLive!=health.xtcLive)
            {
                xtcLive=health.xtcLive;
                resized();
                repaint();
            }
            xtcBadge.setText(juce::String::fromUTF8(health.xtcLive?(health.stereoXtc?"스테레오 XTC 적용 중":"공간음향 XTC 적용 중"):"XTC 미적용"),juce::dontSendNotification);
            trackingChip.setButtonText(juce::String::fromUTF8(health.trackerReceiving?"머리 추적: 수신 중 · 보기":health.trackerEnabled?"머리 추적: 대기 · 확인":"머리 추적 꺼짐 — 연결하기"));
            connection.getProperties().set("connected",health.connected);
            peaks[0]=-160.f;
            for(const auto& ch:health.input.signals)peaks[0]=std::max(peaks[0],float(ch.db));
            peaks[1]=health.peak;repaint(meters);
            inputMeter.showInput(std::move(health.input));
            connection.setButtonText(health.connected?health.rate+juce::String::fromUTF8(" 연결 · 실시간 반영"):juce::String::fromUTF8("오디오 미연결 · 장치 설정"));
            connection.setTooltip(health.headline+" / "+health.detail+"\n"+health.outputMeter);
            const int mode=ListeningShortcuts::choice(selection);
            const bool space=mode==1||mode==3,xtc=mode==2||mode==3;
            xtcMode.setButtonText(juce::String::fromUTF8(mode==1||mode==2?"공간음향 XTC로 전환 →":"스테레오 XTC로 전환 →"));
            xtcMode.setEnabled(!locked&&selection.editable);
            const bool tracking=space||(mode==2&&(selection.stereoXtcTracking||health.trackingXtc));
            const bool attached=health.material.isNotEmpty();
            flow[0].update(health.running?FlowStep::live:health.connected?FlowStep::ready:FlowStep::missing,true);
            flow[1].update(attached?FlowStep::ready:FlowStep::missing,space||xtc,
                attached?juce::String::fromUTF8("✓ ")+health.material+juce::String::fromUTF8(" · 변경"):
                         juce::String::fromUTF8("BRIR/HRIR 준비 필요 · 가져오기 / 측정"));
            flow[2].update(health.spatialLive&&space?FlowStep::live:health.spatialReady?FlowStep::ready:FlowStep::missing,space,
                !health.spatialLive&&!health.spatialReady?juce::String::fromUTF8(health.spaceMaterial.isEmpty()?"가상 공간용 BRIR/HRIR 필요":"공간 응답 연결 · 적용 대기"):
                space?juce::String::fromUTF8(health.spatialLive?"활성":"준비됨")+juce::String::fromUTF8(health.tracking?" · 머리 추적 중":" · 머리 추적 대기"):juce::String{});
            flow[3].setButtonText(juce::String::fromUTF8(selection.headphones?"④ 헤드폰 보정":"④ 룸·스피커 보정"));
            flow[3].update(health.corrected?FlowStep::live:health.correctionReady?FlowStep::ready:FlowStep::missing,true,
                !health.corrected&&!health.correctionReady?juce::String::fromUTF8(selection.headphones?"헤드폰 측정 응답 필요":health.roomMeasured?"실측 연결 · 보정 설계 대기":"스피커/방 실측 ORIR·BRIR 필요"):juce::String{});
            flow[4].update(health.xtcLive?FlowStep::live:health.xtcReady?FlowStep::ready:FlowStep::missing,xtc,
                !health.xtcLive&&!health.xtcReady?juce::String::fromUTF8(selection.headphones?"가상 스피커 BRIR 필요":health.xtcMeasured?"XTC BRIR 연결 · 설계 대기":"보정 후 양귀 BRIR 필요"):
                mode==2&&tracking?juce::String::fromUTF8(health.xtcLive?"활성":"준비됨")
                    +juce::String::fromUTF8(health.tracking?" · 머리 추적 중":" · 머리 추적 대기"):juce::String{});
            railButtons[2].setTooltip(juce::String::fromUTF8(!tracking?"현재 재생 모드에서 머리 추적 제외":health.tracking?"머리 추적 중":"머리 추적 대기"));
            for(int i=0;i<2;++i){outputButtons[i].setToggleState((int)state.selected==i,juce::dontSendNotification);outputButtons[i].setEnabled(!locked);}
            recovery=health.recovery;
            status=health.headline+" / "+health.detail;
            outputMeter.setText(health.outputMeter,juce::dontSendNotification);
        }
        if(isDisconnectedReview&&isDisconnectedReview())status=juce::String::fromUTF8("장치 미연결 / ")+status;
        outputStatus.setText(status,juce::dontSendNotification);outputStatus.setTooltip(status);
        // Error guidance marks the existing owner entry; it never creates a
        // second clickable recovery link. Category changes still only filter.
        recoveryPage=recoveryOwner(recovery);updateFunctionCaptions();layoutFunctions();
        if(current.page==WorkbenchPage::playback)
        {playbackContext.refresh();if(details.getToggleState()&&playbackContext.getHeight()!=playbackContext.preferredContentHeight(playbackContext.getWidth()))resized();}
        if(controller.editsLocked())invalidateFeatureEditors();
        if(current.page==WorkbenchPage::sourceMimo&&unavailableReason(current.page).isNotEmpty())
        {
            // Restore may invalidate this editor, but must preserve the user's
            // current screen and show its requirement here after dismissal.
            invalidateFeatureEditors();
            resized();
        }
        updateOutputSectionPresentation();
        if(current.page==WorkbenchPage::sourceMimo&&!hasInlineFeatureEditor()
            &&(!sectionReason.isVisible()||sectionReason.getText()!=sourceMimoStatus()))resized();
        if(current.page==WorkbenchPage::inputTone&&!hasInlineFeatureEditor()
            &&(!sectionReason.isVisible()||sectionReason.getText()!=inputToneStatus()))resized();
        const auto unavailable=unavailableReason(current.page);host.setVisible(unavailable.isEmpty()&&current.page!=WorkbenchPage::playback&&current.page!=WorkbenchPage::sourceMimo&&current.page!=WorkbenchPage::inputTone&&(current.page!=WorkbenchPage::subs||(sectionAvailable(current.outputSection)&&current.outputSection!=2))&&!(sharedEditors&&sharedEditors->active()));
        description.setText(unavailable,juce::dontSendNotification);description.setTooltip(current.detail);
        updateStateVisibility();
        const bool showReason=measurementFamily(current.page)<0&&!stateToggle.isVisible()&&current.page!=WorkbenchPage::sourceMimo&&unavailable.isNotEmpty();
        if(description.isVisible()!=showReason)resized();
        const auto selected=controller.state().selected;
        const bool outputChanged=lastOutput&&*lastOutput!=selected;
        // Remember the presentation policy only. The retained parent owns
        // synchronization of its speaker and headphone correction editors.
        lastOutput=selected;
        if(outputChanged)
        {
            updateOutputSectionPresentation();updateFunctionCaptions();setTitle(destinationTitle(current));title.setText(destinationTitle(current),juce::dontSendNotification);title.setTitle(destinationTitle(current));
            if(current.page==WorkbenchPage::correction||current.page==WorkbenchPage::subs||current.page==WorkbenchPage::sourceMimo)resized();
            if(onOutputContextChanged)onOutputContextChanged();
        }
        if(dockChanged)resized();
    }
private:
    friend struct WorkbenchTestAccess;
    bool dedicatedEditorLeaf() const noexcept
    {return current.page==WorkbenchPage::inputTone||current.page==WorkbenchPage::sourceMimo||(current.page==WorkbenchPage::subs&&current.outputSection==2);}
    juce::String sourceMimoStatus() const
    {const auto unavailable=unavailableReason(WorkbenchPage::sourceMimo);const auto prerequisite=sourceMimoPrerequisite();
     return unavailable.isNotEmpty()?unavailable:controller.editsLocked()?juce::String::fromUTF8("현재 작업이 가상 소스 MIMO 편집을 잠갔습니다."):
        prerequisite.isNotEmpty()?prerequisite:localInlineStatus.isNotEmpty()?localInlineStatus:
        sourceMimoOpenQueued?juce::String::fromUTF8("가상 소스 MIMO 편집기 요청됨"):juce::String::fromUTF8("표시할 가상 소스 MIMO 편집기가 없습니다.");}
    juce::String inputToneStatus() const
    {return controller.editsLocked()?juce::String::fromUTF8("현재 작업이 입력 톤 · EQ 편집을 잠갔습니다."):
        localInlineStatus.isNotEmpty()?localInlineStatus:juce::String::fromUTF8("표시할 입력 톤 · EQ 편집기가 없습니다.");}
    void syncMeasurementMenus()
    {
        const int family=measurementFamily(current.page);if(family<0)return;
        if(family!=lastMeasurementFamily)
        {
            measurementTarget.clear(juce::dontSendNotification);
            measurementTarget.addItem(juce::String::fromUTF8(family==0?"스피커·방 BRIR":"방·스피커"),1);
            if(family==0)
            {
                measurementTarget.addItem(juce::String::fromUTF8("헤드폰 EQ"),2);
                measurementTarget.addItem(juce::String::fromUTF8("헤드폰 착용 SUB"),3);
                // Only the processed-input path owns the tracked pose bundle.
                measurementTarget.addItem(juce::String::fromUTF8("프로세서 입력·머리 추적"),4);
            }
            lastMeasurementFamily=family;
        }
        const int target=current.page==WorkbenchPage::headphoneMeasurement?2:current.page==WorkbenchPage::wornMeasurement?3:
                         current.page==WorkbenchPage::binauralMeasurement?4:1;
        measurementTarget.setSelectedId(target,juce::dontSendNotification);
        if(family==1)measurementMethod.setSelectedId(current.page==WorkbenchPage::omniLayoutMeasurement?2:1,juce::dontSendNotification);
    }
    static int measurementFamily(WorkbenchPage page) noexcept
    {
        switch(page){case WorkbenchPage::binauralMeasurement:case WorkbenchPage::headphoneMeasurement:return 0;
        case WorkbenchPage::wornMeasurement:return 0;case WorkbenchPage::roomMeasurement:return 1;
        case WorkbenchPage::omniLayoutMeasurement:return 1;case WorkbenchPage::layoutMeasurement:return 0;default:return -1;}
    }
    WorkbenchPage normalisePage(WorkbenchPage page) const noexcept
    {if(page==WorkbenchPage::debug)return WorkbenchPage::audioStatus;if(page==WorkbenchPage::assignments)return WorkbenchPage::playback;if(page==WorkbenchPage::crossover||page==WorkbenchPage::outputMatrix)return WorkbenchPage::subs;return page;}
    bool sectionAvailable(int section) const
    {
        if(section==2)return controller.state().selected==PlaybackOutputType::speakers;
        return controller.state().active().includeSubs&&std::any_of(controller.state().layout.outputChannels.begin(),controller.state().layout.outputChannels.end(),[](const auto& output){return output.role==OutputRole::lfe;});
    }
    void updateOutputSectionPresentation()
    {
        const bool locked=controller.editsLocked();
        if(outputAssignments)outputAssignments->setEnabled(!locked);
        for(size_t i=0;i<outputSections.size();++i)
        {
            const bool available=sectionAvailable((int)i);
            outputSections[i].setToggleState(current.page==WorkbenchPage::subs&&current.outputSection==(int)i,juce::dontSendNotification);
            outputSections[i].setEnabled(!locked&&available);
            const auto reason=locked?juce::String::fromUTF8("작업 중 · 잠금"):available?juce::String{}:i==2?juce::String::fromUTF8("스피커 출력에서 사용"):
                !controller.state().active().includeSubs?juce::String::fromUTF8("SUB 개수와 출력 배정 확인"):juce::String::fromUTF8("SUB 출력 배정 필요");
            outputSections[i].setTitle(outputSections[i].getButtonText()+(reason.isNotEmpty()?juce::String::fromUTF8 (" · ")+reason:juce::String{}));
            outputSections[i].setDescription(reason);
            outputSections[i].setTooltip((i==2?juce::String::fromUTF8("스피커 청취 환경의 실제 출력 MIMO · SUB 없이도 사용합니다."):juce::String::fromUTF8("출력 배정의 SUB 개수와 실제 출력 배정이 필요합니다. 단일 SUB의 다음 단계는 실제 편집기가 안내합니다."))+(reason.isNotEmpty()?"\n"+reason:juce::String{}));
        }
        if(current.page==WorkbenchPage::subs)sectionReason.setText(current.outputSection==2?(sectionAvailable(2)?locked?juce::String::fromUTF8("현재 작업이 물리 출력 MIMO 편집을 잠갔습니다."):
            localInlineStatus.isNotEmpty()?localInlineStatus:juce::String::fromUTF8("표시할 물리 출력 MIMO 편집기가 없습니다."):juce::String::fromUTF8("물리 출력 MIMO는 스피커 청취 환경에서 사용합니다.")):
            sectionAvailable(current.outputSection)?juce::String::fromUTF8("다중 SUB 통합 후 크로스오버를 설정합니다. 단일 SUB 등 실제 준비 상태와 다음 단계는 아래 편집기의 안내를 따르세요."):
            juce::String::fromUTF8("이 단계는 재생 구성에서 SUB 개수와 출력 배정이 필요합니다. 물리 MIMO는 스피커 출력에서 SUB 없이도 사용할 수 있습니다."),juce::dontSendNotification);
    }
    bool usesResponsiveOwner(WorkbenchPage page) const noexcept
    {
        if(page==WorkbenchPage::correction)return controller.state().selected==PlaybackOutputType::speakers;
        switch(page)
        {
            case WorkbenchPage::renderer:case WorkbenchPage::xtc:case WorkbenchPage::source:case WorkbenchPage::setup:
            case WorkbenchPage::playback:case WorkbenchPage::input:
            case WorkbenchPage::peaks:case WorkbenchPage::analysis:case WorkbenchPage::tracking:
            case WorkbenchPage::assignments:case WorkbenchPage::subs:
            case WorkbenchPage::crossover:
            case WorkbenchPage::exportIr:case WorkbenchPage::preferences:case WorkbenchPage::audioStatus:
            case WorkbenchPage::roomMeasurement:case WorkbenchPage::wornMeasurement:
            case WorkbenchPage::omniLayoutMeasurement:case WorkbenchPage::layoutMeasurement:case WorkbenchPage::binauralMeasurement:case WorkbenchPage::headphoneMeasurement:return true;
            default:return false;
        }
    }
    static WorkbenchDestination projectContext()
    {return {WorkbenchSpace::workbench,WorkbenchPage::project,0,juce::String::fromUTF8("프로젝트"),juce::String::fromUTF8("파일 동작은 상단 Project 영역에서 사용합니다.")};}
    static std::optional<WorkbenchPage> recoveryOwner(PlaybackRecoveryAction recovery)
    {
        switch(recovery){case PlaybackRecoveryAction::roomMeasurement:return WorkbenchPage::roomMeasurement;
        case PlaybackRecoveryAction::headphoneWornMeasurement:return WorkbenchPage::wornMeasurement;
        case PlaybackRecoveryAction::renderer:return WorkbenchPage::renderer;
        case PlaybackRecoveryAction::outputReview:return WorkbenchPage::playback;
        case PlaybackRecoveryAction::audioDevices:case PlaybackRecoveryAction::headphoneConnections:return WorkbenchPage::preferences;
        case PlaybackRecoveryAction::outputAssignments:return WorkbenchPage::playback;
        default:return {};}
    }
    bool spatialContext() const
    {return current.page==WorkbenchPage::xtc||current.page==WorkbenchPage::sourceMimo||current.page==WorkbenchPage::renderer||current.page==WorkbenchPage::source||current.page==WorkbenchPage::timing||current.page==WorkbenchPage::headphone||current.page==WorkbenchPage::analysis;}
    juce::String sourceMimoPrerequisite() const
    {return readSourceMimoPrerequisite?readSourceMimoPrerequisite():juce::String{};}
    void updateStateVisibility()
    {
        const bool changed=stateToggle.isVisible()||stateSummary.isVisible()||stateText.isVisible();
        stateExpanded=false;
        stateToggle.setVisible(false);stateSummary.setVisible(false);stateText.setVisible(false);
        if(changed)resized();
    }
    void placeGain(size_t index,juce::Rectangle<int> bounds)
    {
        auto caption=bounds.removeFromTop(20);
        if(index==3){const int choiceWidth=std::min(110,caption.getWidth()*2/5);trChoice.setBounds(caption.removeFromRight(choiceWidth));}
        gainLabels[index].setBounds(caption);gains[index].setBounds(bounds.removeFromTop(34));
    }

    void selectOutputExplicit(PlaybackOutputType requested)
    {
        if((requested!=PlaybackOutputType::speakers&&requested!=PlaybackOutputType::headphones)||controller.editsLocked())
        {refresh();return;}
        const auto before=controller.state().selected;
        const bool editorWasActive=hasInlineFeatureEditor();
        const juce::Component::SafePointer<SignalWorkbench> safe(this);
        if(editorWasActive&&sharedEditors->hasPendingLiveEdits())
        {
            juce::String error;
            const bool flushed=sharedEditors->flushPendingLiveEdits(error);
            if(!safe)return;
            if(!flushed){localInlineStatus=error;refresh();return;}
        }
        if(controller.editsLocked()){refresh();return;}
        controller.select(requested);
        if(!safe)return;
        refresh();
        if(!safe)return;
        if(controller.state().selected!=requested||before==requested)return;
        const bool usable=pageBelongsToOutput(current.page)&&unavailableReason(current.page).isEmpty()
            &&(current.page!=WorkbenchPage::subs||sectionAvailable(current.outputSection));
        if(usable)
        {
            // A bank change invalidates an editor's generation. Reopen the
            // same directly owned leaf after guarded dismissal, not a launch page.
            if(editorWasActive&&dedicatedEditorLeaf())go(current.page==WorkbenchPage::subs?outputSectionPage(current.outputSection):current.page);
            return;
        }
        auto target=WorkbenchPage::playback;
        if(menuFor(current.page)==Menu::correction)target=correctionHome();
        if(!pageBelongsToOutput(target)||unavailableReason(target).isNotEmpty())target=WorkbenchPage::playback;
        go(target);
    }
    juce::String unavailableReason(WorkbenchPage page) const
    {
        const auto& state=controller.state();const bool headphones=state.selected==PlaybackOutputType::headphones;
        if((page==WorkbenchPage::source||page==WorkbenchPage::timing)&&!headphones&&measuredBrirRequired&&measuredBrirRequired())return {};
        if((page==WorkbenchPage::headphone||page==WorkbenchPage::source||page==WorkbenchPage::timing||page==WorkbenchPage::sourceMimo)&&!headphones)return juce::String::fromUTF8("헤드폰 청취 환경에서 사용");
        if(page==WorkbenchPage::speakerResponse||page==WorkbenchPage::trResponse||page==WorkbenchPage::customMix)
        {
            // Mirror the selected bank's actual projection, including excluded
            // SUB/TR and headphone ears. Shared physical roles alone can expose
            // an editor whose actual target list is empty in this environment.
            const auto effective=playbackOutputRouting(state,state.layout);
            const bool target=std::any_of(effective.outputChannels.begin(),effective.outputChannels.end(),[page](const auto& output)
            {return page==WorkbenchPage::speakerResponse?(output.role==OutputRole::speaker||output.role==OutputRole::lfe):
                page==WorkbenchPage::trResponse?output.role==OutputRole::tr:output.role==OutputRole::custom;});
            if(!target)return juce::String::fromUTF8(page==WorkbenchPage::speakerResponse?"현재 재생 환경에 스피커·SUB 출력 배정 필요":
                page==WorkbenchPage::trResponse?"현재 재생 환경에 TR 출력 배정 필요":"현재 재생 환경에 Custom 출력 배정 필요");
        }
        if(headphones&&page==WorkbenchPage::correction)
            return juce::String::fromUTF8("스피커 전용 · 측정 응답별 보정 설계 사용");
        if(page==WorkbenchPage::crossover)
        {
            if(!state.active().includeSubs)return juce::String::fromUTF8("재생 구성에서 SUB 개수와 출력 배정 확인");
            const bool hasSub=std::any_of(state.layout.outputChannels.begin(),state.layout.outputChannels.end(),[](const auto& output){return output.role==OutputRole::lfe;});
            if(!hasSub)return juce::String::fromUTF8("출력 채널에서 SUB 배정 필요");
        }
        // Measurement targets are independent of the current listening bank.
        return {};
    }

    int navigationWidth() const noexcept {return 252;}
    bool pageBelongsToOutput(WorkbenchPage page) const
    {
        const bool headphones=controller.state().selected==PlaybackOutputType::headphones;
        if(page==WorkbenchPage::headphone||page==WorkbenchPage::sourceMimo)return headphones;
        if(page==WorkbenchPage::source||page==WorkbenchPage::timing)return headphones||(measuredBrirRequired&&measuredBrirRequired());
        if(page==WorkbenchPage::correction)return !headphones;
        if(page==WorkbenchPage::speakerResponse)return !headphones||controller.state().active().includeSubs;
        return true;
    }
    enum class Menu { device, space, tracking, correction, xtc, measurement, project };
    using P=WorkbenchPage;
    static Menu menuFor(P p)
    {
        if(measurementFamily(p)>=0)return Menu::measurement;
        switch(p)
        {
            case P::tracking:return Menu::tracking;
            case P::xtc:case P::analysis:case P::peaks:return Menu::xtc;
            case P::renderer:case P::source:case P::timing:case P::inputTone:return Menu::space;
            case P::headphone:case P::speakerResponse:case P::trResponse:case P::correction:
            case P::outputFilters:case P::sourceMimo:case P::subs:case P::crossover:case P::outputMatrix:return Menu::correction;
            case P::project:return Menu::project;
            default:return Menu::device;
        }
    }
    bool headphonesSelected() const {return controller.state().selected==PlaybackOutputType::headphones;}
    P correctionHome() const {return headphonesSelected()?P::headphone:P::correction;}
    static juce::String tabCaption(const WorkbenchDestination& d)
    {
        switch(d.page)
        {
            case P::preferences:return juce::String::fromUTF8("장치");
            case P::input:return juce::String::fromUTF8("입력 배정");
            case P::customMix:return juce::String::fromUTF8("출력 믹스");
            case P::exportIr:return juce::String::fromUTF8("IR 내보내기");
            case P::audioStatus:return juce::String::fromUTF8("진단·복구");
            case P::renderer:return juce::String::fromUTF8("3D 청취실 · 소스 · 믹스");
            case P::xtc:return juce::String::fromUTF8("BRIR · XTC 설계");
            case P::speakerResponse:return juce::String::fromUTF8("스피커 응답");
            case P::correction:return juce::String::fromUTF8("타깃 응답");
            case P::outputFilters:return juce::String::fromUTF8("측정별 필터");
            case P::trResponse:return juce::String::fromUTF8("TR 응답");
            case P::headphone:return juce::String::fromUTF8("헤드폰 EQ");
            default:return d.title;
        }
    }
    juce::String menuTitle(Menu menu) const
    {
        const char* names[]={"장치 · 입출력 배정","공간 구성","머리 추적",headphonesSelected()?"헤드폰 보정":"룸 · 스피커 보정",
            headphonesSelected()?"가상 스피커 XTC":"물리 스피커 XTC","음향 측정","프로젝트"};
        return juce::String::fromUTF8(names[(int)menu]);
    }
    void layoutFunctions()
    {
        const auto menu=menuFor(current.page);
        const bool hp=headphonesSelected();
        const bool matrix=current.page==P::sourceMimo||(current.page==P::subs&&current.outputSection==2);
        const int width=std::max(1,functionViewport.getWidth()-(functionViewport.getHeight()<424?functionViewport.getScrollBarThickness():0));
        int y=0;
        for(int i=0;i<6;++i)
        {
            if(i!=2&&i!=4)
            {
                if(i)y+=12;
                auto& group=railGroups[i==0?3:i==1?0:i==3?1:2];
                group.setVisible(true);group.setBounds(12,y,width-24,28);y+=28;
            }
            auto& button=railButtons[i];
            button.setButtonText(menuTitle(Menu(i)));
            button.setToggleState(menu==Menu(i),juce::dontSendNotification);
            button.setBounds(0,y,width,44);y+=46;
        }
        functionContent.setSize(width,y);

        auto row=tabBounds;
        for(int i=0;i<2;++i)
        {
            auto& b=methods[i];b.setVisible(menu==Menu::correction&&(hp||(matrix&&i==0)));
            b.setToggleState(matrix==(i==1),juce::dontSendNotification);
            b.setEnabled(!controller.editsLocked());
            b.setButtonText(juce::String::fromUTF8(i==0?(hp?"응답 설계":"← 타깃 응답"):"소스 설계"));
            b.setTooltip(juce::String::fromUTF8(i==0?"개별 응답과 저역 보정":"통합 룸 보정"));
        }
        correctionFlow.setVisible(menu==Menu::correction);
        std::vector<juce::Button*> tabs;
        auto add=[&](P page)
        {
            for(size_t i=0;i<functions.size();++i)
                if(workbenchDestinations()[i].page==page&&pageBelongsToOutput(page))tabs.push_back(functions[i].get());
        };
        if(menu==Menu::device)
        {
            add(P::preferences);tabs.push_back(&channelTab);add(P::exportIr);add(P::audioStatus);
        }
        if(menu==Menu::space){add(P::renderer);add(P::source);add(P::inputTone);}
        if(menu==Menu::xtc){add(P::xtc);add(P::analysis);}
        if(menu==Menu::measurement){add(P::binauralMeasurement);add(P::roomMeasurement);}
        if(menu==Menu::correction&&!matrix)
        {
            add(correctionHome());add(P::speakerResponse);add(P::outputFilters);
            tabs.push_back(&outputSections[0]);tabs.push_back(&outputSections[1]);
            if(unavailableReason(P::trResponse).isEmpty()||current.page==P::trResponse)add(P::trResponse);
        }
        const int primaryCount=(int)tabs.size();
        const bool channel=current.page==P::playback||current.page==P::input||current.page==P::customMix;
        channelTab.setVisible(menu==Menu::device);
        channelTab.setToggleState(channel,juce::dontSendNotification);
        if(channel){tabs.push_back(&playbackSections[0]);add(P::input);add(P::customMix);}
        if(current.page==P::audioStatus||current.page==P::setup)add(P::setup);
        const auto visible=[&](auto& b){b.setVisible(std::find(tabs.begin(),tabs.end(),&b)!=tabs.end());};
        for(auto& b:functions)visible(*b);
        visible(outputSections[0]);visible(outputSections[1]);
        outputSections[2].setVisible(false);
        external.setVisible(menu==Menu::correction&&!hp&&!matrix);
        external.setEnabled(!controller.editsLocked());
        visible(playbackSections.front());
        const auto font=StudioTheme::font(15.f,"SemiBold");
        const int gap=menu==Menu::measurement?4:6;
        const int separator=primaryCount<(int)tabs.size()?14:0;
        int needed=0;
        auto widthFor=[&](juce::Button* b){return std::max(72,juce::roundToInt(juce::GlyphArrangement::getStringWidth(font,b->getButtonText()))+32);};
        for(auto* b:tabs)needed+=widthFor(b);
        const float ratio=std::min(1.f,float(row.getWidth()-separator-gap*std::max(0,int(tabs.size())-1))/std::max(1,needed));
        for(int i=0;i<int(tabs.size());++i)
        {
            if(i==primaryCount)
            {
                row.removeFromLeft(separator);
                if(channel)
                {
                    channelWell=row.removeFromLeft(std::min(row.getWidth(),250));
                    row=channelWell.reduced(3);
                }
            }
            auto* b=tabs[i];
            const bool inner=channel&&i>=primaryCount;
            b->getProperties().set("segment",menu==Menu::measurement||inner);
            const bool segmented=inner||menu==Menu::measurement;
            b->setBounds(row.removeFromLeft(segmented?(row.getWidth()+gap)/(int(tabs.size())-i)-gap:juce::roundToInt(ratio*widthFor(b))));
            row.removeFromLeft(gap);
        }
    }
    void revealSelectedLeaf()
    {
        auto menu=menuFor(current.page);
        if(menu==Menu::project)return;
        auto& leaf=railButtons[(int)menu];
        if(!functionViewport.getViewArea().contains(leaf.getBounds()))functionViewport.setViewPosition(0,leaf.getY());
    }
    juce::String destinationTitle(const WorkbenchDestination& d) const {return menuTitle(menuFor(d.page));}
    void updateFunctionCaptions()
    {

        for(size_t i=0;i<playbackSections.size();++i)
            playbackSections[i].setToggleState(current.page==WorkbenchPage::playback&&current.playbackSection==(int)i,juce::dontSendNotification);

        for(size_t i=0;i<functions.size();++i)
        {
            const auto& destination=workbenchDestinations()[i];
            const int family=measurementFamily(destination.page);
            const auto caption=family==0?juce::String::fromUTF8("양 귀 측정"):family==1?juce::String::fromUTF8("전지향성 측정"):tabCaption(destination);
            const auto reason=unavailableReason(destination.page);const bool speakerOnly=reason.isNotEmpty();
            const bool selected=destination.page!=WorkbenchPage::playback&&destination.page!=WorkbenchPage::subs
                &&(current.page==destination.page||(current.page==P::setup&&destination.page==P::audioStatus)||(family>=0&&family==measurementFamily(current.page)));
            // Context changes may disable the selected page. Preserve that
            // selection while projecting availability; never choose a sibling.
            functions[i]->setToggleState(selected,juce::dontSendNotification);
            const bool attention=recoveryPage&&(*recoveryPage==destination.page||(family>=0&&family==measurementFamily(*recoveryPage)));
            functions[i]->setEnabled(!speakerOnly);
            functions[i]->setButtonText(caption);
            functions[i]->setTitle(destinationTitle(destination)+(speakerOnly?juce::String::fromUTF8 (" · ")+reason:attention?juce::String::fromUTF8(" · 확인 필요"):juce::String{}));
            functions[i]->setDescription(reason);
            functions[i]->setTooltip(destinationTitle(destination)+"\n"+destination.detail+(speakerOnly?"\n"+reason:juce::String{})+(attention?juce::String::fromUTF8("\n확인 필요: ")+outputStatus.getText():juce::String{}));
        }
    }
    void navigate(const WorkbenchDestination& destination)
    {
        if(normalisePage(destination.page)!=destination.page||unavailableReason(destination.page).isNotEmpty())return;
        if(sharedEditors&&sharedEditors->active())
        {
            pendingDestination=destination;
            // A live InputTone editor may refuse this Back after a failed
            // pending install. In that case both page and navigation stay put.
            sharedEditors->requestCloseForNavigation();return;
        }
        if((destination.page==WorkbenchPage::omniLayoutMeasurement||destination.page==WorkbenchPage::layoutMeasurement)
            &&selectLayoutMicrophones&&!selectLayoutMicrophones(destination.page==WorkbenchPage::layoutMeasurement))return;
        localInlineStatus.clear();setPresentation(destination);if(onNavigate)onNavigate(current);
        if(current.page==WorkbenchPage::inputTone&&!hasInlineFeatureEditor())localInlineStatus=juce::String::fromUTF8("입력 톤 · EQ 편집기를 표시하지 못했습니다.");
        if(current.page==WorkbenchPage::subs&&current.outputSection==2&&!hasInlineFeatureEditor())localInlineStatus=juce::String::fromUTF8("물리 출력 MIMO 편집기 요청됨");
        if(current.page==WorkbenchPage::sourceMimo && !sourceMimoOpenQueued)
        {
            sourceMimoOpenQueued=true;
            juce::MessageManager::callAsync([safe=juce::Component::SafePointer<SignalWorkbench>(this)]
            {
                if(!safe)return;
                safe->sourceMimoOpenQueued=false;
                if(safe->current.page==WorkbenchPage::sourceMimo && safe->unavailableReason(WorkbenchPage::sourceMimo).isEmpty() && !safe->controller.editsLocked()
                    && safe->sourceMimoPrerequisite().isEmpty() && !safe->hasInlineFeatureEditor() && safe->onSourceMimo)
                {safe->onSourceMimo();if(!safe)return;if(!safe->hasInlineFeatureEditor())safe->localInlineStatus=juce::String::fromUTF8("가상 소스 MIMO 편집기를 표시하지 못했습니다.");}
                safe->resized();
            });
        }
        resized();
        if(hasInlineFeatureEditor())return;
        if(measurementFamily(current.page)>=0)grabKeyboardFocus();else title.grabKeyboardFocus();
    }
    void setPresentation(const WorkbenchDestination& destination)
    {
        const bool changed=current.page!=destination.page,spaceChanged=current.space!=destination.space;
        if(changed)inlineReturnScroll.reset();
        const int previousSection=current.outputSection,previousPlaybackSection=current.playbackSection;current=destination;
        const int family=measurementFamily(current.page);if(family>=0){measurementChoice[(size_t)family]=current.page;syncMeasurementMenus();}
        if(current.page==WorkbenchPage::subs)
        {
            if(current.outputSection<0)current.outputSection=selectedOutputSection>=0?selectedOutputSection:sectionAvailable(0)?0:sectionAvailable(2)?2:0;
            selectedOutputSection=current.outputSection;
        }
        host.setVisible(unavailableReason(destination.page).isEmpty() && destination.page!=WorkbenchPage::sourceMimo && destination.page!=WorkbenchPage::inputTone
                        && destination.page!=WorkbenchPage::playback
                        && (destination.page!=WorkbenchPage::subs || (sectionAvailable(current.outputSection)&&current.outputSection!=2)));
        setTitle(destinationTitle(current));title.setText(destinationTitle(current),juce::dontSendNotification);title.setTitle(destinationTitle(current));title.setTooltip(destination.detail);
        description.setText(unavailableReason(current.page),juce::dontSendNotification);description.setTooltip(destination.detail);
        updateOutputSectionPresentation();updateFunctionCaptions();updateStateVisibility();layoutFunctions();
        if(changed||previousPlaybackSection!=current.playbackSection)bodyViewport.setViewPosition(0,0);
        if(changed||previousSection!=current.outputSection||previousPlaybackSection!=current.playbackSection)resized();
        if(current.advancedDiagnostics&&current.page==WorkbenchPage::audioStatus&&onAdvancedDiagnostics)onAdvancedDiagnostics();
        if(spaceChanged)functionViewport.setViewPosition(0,0);
        revealSelectedLeaf();
    }
    // This shell can become visible when its ancestor is attached to a desktop peer.
    // A local visibilityChanged callback alone misses that transition.
    struct DockVisibility final : juce::ComponentMovementWatcher
    {
        explicit DockVisibility(SignalWorkbench& w) : ComponentMovementWatcher(&w), owner(w) {}
        void componentMovedOrResized(bool, bool) override {}
        void componentPeerChanged() override { owner.updateDockActivity(); }
        void componentVisibilityChanged() override { owner.updateDockActivity(); }
        SignalWorkbench& owner;
    };
    void updateDockActivity()
    {
        if (!isShowing()) { stopTimer(); return; }
        if (!isTimerRunning()) { startTimer(500); refresh(); revealSelectedLeaf(); }
    }
    void timerCallback() override{if(isShowing())refresh();else stopTimer();}
    std::unique_ptr<ui::InlineFeatureHost> sharedEditors;std::optional<WorkbenchDestination> pendingDestination;
    std::optional<juce::Point<int>> inlineReturnScroll;
    StudioTheme palette;
    juce::TextButton mute;
    double lastAudibleDb=-30.;
    std::array<FunctionButton,6> railButtons;
    bool hasResult=false;
    juce::TextButton spaceMaterial,toRoom,toXtc,toSpace;
    juce::Label resultGuide;
    bool materialStep=false;
    std::array<FlowStep,5> flow;
    std::array<juce::TextButton,2> methods,outputButtons;
    juce::Rectangle<int> tabBounds,segmentWell,channelWell;
    juce::TextButton external,guide,reportTools,autoRoom,details,connection,channelTab,trackingChip,xtcMode,extraLevels;
    float peaks[2]{-160.f,-160.f};
    juce::Rectangle<int> meters,deviceWell,modeWell;
    juce::Component body,functionContent;juce::Viewport bodyViewport,functionViewport;
    juce::Component& host;PlaybackOutputController& controller;PlaybackContext playbackContext;ListeningShortcuts shortcuts;bool updating=false,stateExpanded=false;juce::String trKey;
    WorkbenchDestination current=workbenchDestinations().front();
    std::optional<WorkbenchPage> recoveryPage;
    std::optional<PlaybackOutputType> lastOutput;
    std::vector<std::unique_ptr<juce::TextButton>> functions;
    juce::Label title,description,outputStatus,outputMeter,stateSummary;juce::TextButton stateToggle;juce::TextEditor stateText;
    std::array<juce::TextButton,1> playbackSections;std::array<juce::Label,4> railGroups;
    juce::ComboBox outputType,trChoice;std::array<juce::Slider,4> gains;std::array<juce::Label,4> gainLabels;
    int selectedOutputSection=-1;
    juce::Component::SafePointer<juce::Component> outputAssignments;std::function<int(int)> assignmentHeight;
    std::array<WorkbenchPage,2> measurementChoice{WorkbenchPage::binauralMeasurement,WorkbenchPage::roomMeasurement};
    juce::ComboBox measurementTarget,measurementMethod;juce::Label measurementTargetLabel,measurementMethodLabel;
    int lastMeasurementFamily=-1;
    std::array<juce::TextButton,3> outputSections;juce::Label correctionFlow,sectionReason;bool sourceMimoOpenQueued=false;juce::String localInlineStatus;
    juce::Rectangle<int> dockBounds;
    // One owner for hover help throughout this shell, including disabled rows
    // and the renderer selector. JUCE's lookup supports disabled TooltipClients.
    WorkbenchTooltips tooltips{*this};
    InputMeterStrip inputMeter;
    DockVisibility dockVisibility{*this};
};
}
