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
    project, exportIr, preferences, audioStatus, debug, xtc, sourceMimo, omniLayoutMeasurement, speakerResponse, trResponse, customMix };
struct WorkbenchDockStatus { juce::String headline, detail; PlaybackRecoveryAction recovery=PlaybackRecoveryAction::none; juce::String outputMeter; PlaybackInputPresentation input; };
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
        {WorkbenchSpace::workbench,WorkbenchPage::analysis,1,juce::String::fromUTF8("XTC 보고서"),juce::String::fromUTF8("현재 출력의 XTC 설계와 실제 적용된 처리의 분석")},
        {WorkbenchSpace::workbench,WorkbenchPage::input,0,juce::String::fromUTF8("입력 모니터"),juce::String::fromUTF8("수신 채널과 입력 레벨")},
        {WorkbenchSpace::workbench,WorkbenchPage::inputTone,0,juce::String::fromUTF8("콘텐츠 EQ"),juce::String::fromUTF8("프로그램 입력에 적용하는 음색")},
        {WorkbenchSpace::workbench,WorkbenchPage::source,1,juce::String::fromUTF8("BRIR 준비"),juce::String::fromUTF8("측정 응답을 그대로 사용하거나 전처리한 뒤 공간 구성으로 이동하세요.")},
        {WorkbenchSpace::workbench,WorkbenchPage::headphone,2,juce::String::fromUTF8("헤드폰 보정"),juce::String::fromUTF8("헤드폰 보정 편집과 적용 상태")},
        {WorkbenchSpace::workbench,WorkbenchPage::tracking,1,juce::String::fromUTF8("머리 추적"),juce::String::fromUTF8("실제 추적 상태와 정렬")},
        {WorkbenchSpace::workbench,WorkbenchPage::subs,2,juce::String::fromUTF8("저역·룸 보정"),juce::String::fromUTF8("다중 SUB 통합·크로스오버·물리 출력 MIMO를 실제 단계별로 편집합니다.")},
        {WorkbenchSpace::measurement,WorkbenchPage::outputFilters,2,juce::String::fromUTF8("측정 응답별 보정 설계"),juce::String::fromUTF8("룸 측정 결과로 출력별 보정 필터를 설계합니다.")},
        {WorkbenchSpace::workbench,WorkbenchPage::speakerResponse,2,juce::String::fromUTF8("스피커 무반향 응답 보정"),juce::String::fromUTF8("스피커 또는 SUB 자체의 응답을 보정합니다. 룸 측정과 재생에 같은 보정을 사용합니다.")},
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
    // Every navigation row uses the same full-size, single-line title. Reasons
    // remain available through the real tooltip and accessibility description.
    class FunctionButton final : public juce::TextButton
    {
    public:
        explicit FunctionButton(const juce::String& text={}) : juce::TextButton(text) {}
        bool indentedLeaf=false;
        juce::Font titleFont() const { return juce::FontOptions(ui::bodyFontSize,getToggleState()?juce::Font::bold:juce::Font::plain); }
        juce::Rectangle<int> titleBounds() const { return getLocalBounds().reduced(10,0).withTrimmedLeft(4); }
        void paintButton(juce::Graphics& graphics,bool over,bool down) override
        {
            const auto* owner=findParentComponentOfClass<SignalWorkbench>();
            if(!owner)return;
            const auto& theme=owner->palette;
            auto fill=getToggleState()?theme.choice():theme.rail();
            if(!isEnabled())fill=theme.rail();
            else if(down)fill=fill.darker(.04f);
            else if(over)fill=fill.interpolatedWith(theme.choice(),.65f);
            graphics.setColour(fill);graphics.fillRoundedRectangle(getLocalBounds().toFloat(),5.f);
            if(getToggleState())
            {graphics.setColour(theme.focus());graphics.fillRect(0,0,4,getHeight());}
            if(hasKeyboardFocus(true)){graphics.setColour(theme.focus());graphics.drawRect(getLocalBounds().reduced(1),2);}
            graphics.setColour(isEnabled()?theme.ink():theme.secondary().withAlpha(.65f));graphics.setFont(titleFont());
            graphics.drawFittedText(getButtonText(),titleBounds(),
                indentedLeaf?juce::Justification::centredLeft:juce::Justification::centred,1,1.f);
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
        playbackContext.onChanged=[this]{refresh();};
        addAndMakeVisible(shortcuts);
        shortcuts.setLookAndFeel(&palette);
        addAndMakeVisible(themeButton);
        themeButton.setComponentID("workbench.theme");
        themeButton.setLookAndFeel(&palette);
        themeButton.onClick=[this]{setDark(!palette.dark);};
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
        functionContent.addChildComponent(setupButton);ui::styleSecondaryButton(setupButton);setupButton.indentedLeaf=true;
        setupButton.setComponentID("workbench.playback.section.0");setupButton.setButtonText(juce::String::fromUTF8("재생 환경·출력 배정"));
        setupButton.onClick=[this]{go(WorkbenchPage::playback);if(current.page==WorkbenchPage::playback&&!hasInlineFeatureEditor())bodyViewport.setViewPosition(0,0);};
        addAndMakeVisible(functionViewport);functionViewport.setViewedComponent(&functionContent,false);
        functionViewport.setScrollBarsShown(true,false);functionViewport.setScrollOnDragMode(juce::Viewport::ScrollOnDragMode::never);
        functionViewport.setComponentID("workbench.functions");
        const char* groupIds[]={"playback","input","virtualization","xtc","lowband","output"};
        const juce::String groupNames[]={juce::String::fromUTF8("재생 구성"),juce::String::fromUTF8("입력 처리"),
            juce::String::fromUTF8("스피커 가상화"),juce::String::fromUTF8("XTC"),juce::String::fromUTF8("저역·룸 보정"),juce::String::fromUTF8("출력 보정")};
        for(size_t i=0;i<railGroups.size();++i)
        {
            auto& label=railGroups[i];functionContent.addChildComponent(label);label.setComponentID("workbench.group."+juce::String(groupIds[i]));
            label.setText(groupNames[i],juce::dontSendNotification);label.setFont(juce::FontOptions(ui::bodyFontSize,juce::Font::bold));
            label.setColour(juce::Label::textColourId,ui::mutedTextColour());
            label.setMinimumHorizontalScale(1.f);label.setJustificationType(juce::Justification::centredLeft);
            label.setBorderSize(juce::BorderSize<int>(0));label.setInterceptsMouseClicks(false,false);
        }
        functionContent.addChildComponent(measurementToolsHeading);
        measurementToolsHeading.setComponentID("workbench.group.measurementTools");
        measurementToolsHeading.setText(juce::String::fromUTF8("측정 도구"),juce::dontSendNotification);
        measurementToolsHeading.setFont(juce::FontOptions(ui::bodyFontSize,juce::Font::bold));measurementToolsHeading.setMinimumHorizontalScale(1.f);
        measurementToolsHeading.setColour(juce::Label::textColourId,ui::mutedTextColour());
        measurementToolsHeading.setJustificationType(juce::Justification::centredLeft);measurementToolsHeading.setBorderSize(juce::BorderSize<int>(0));measurementToolsHeading.setInterceptsMouseClicks(false,false);
        for(auto* label:{&title,&description,&outputStatus,&outputMeter,&stateSummary,&categoryHeading,&functionHeading})
        {
            addAndMakeVisible(*label);label->setMinimumHorizontalScale(1.f);
            label->setJustificationType(juce::Justification::centredLeft);label->setFont(juce::FontOptions(ui::bodyFontSize));
        }
        title.setFont(juce::FontOptions(22.f,juce::Font::bold));title.setWantsKeyboardFocus(true);title.setComponentID("workbench.title");
        description.setFont(juce::FontOptions(ui::secondaryFontSize));outputStatus.setFont(juce::FontOptions(ui::secondaryFontSize));
        addAndMakeVisible(inputMeter);
        outputMeter.setComponentID("workbench.outputMeter");
        outputMeter.setFont(juce::FontOptions(ui::secondaryFontSize));
        outputMeter.setTooltip(juce::String::fromUTF8("피크는 주 장치에 보낸 샘플의 구간 최댓값입니다. 권장 입력은 필터에서 계산한 시작값입니다. 공간 경로에는 필터 기준 지연이 포함됩니다. 드라이버 값은 장치 보고치이며 실측 왕복 지연은 별도입니다."));
        stateSummary.setFont(juce::FontOptions(ui::secondaryFontSize));stateSummary.setComponentID("workbench.appliedState.summary");
        categoryHeading.setText(juce::String::fromUTF8("영역 선택"),juce::dontSendNotification);categoryHeading.setComponentID("workbench.categoryHeading");
        functionHeading.setText(juce::String::fromUTF8("재생 기능"),juce::dontSendNotification);functionHeading.setComponentID("workbench.functionHeading");
        for(auto* label:{&categoryHeading,&functionHeading})label->setFont(juce::FontOptions(ui::bodyFontSize,juce::Font::bold));
        const juce::String categories[]={juce::String::fromUTF8("재생"),juce::String::fromUTF8("측정"),juce::String::fromUTF8("장치 설정")};
        for(size_t i=0;i<nav.size();++i)
        {
            auto& button=nav[i];addAndMakeVisible(button);button.setButtonText(categories[i]);
            button.setComponentID("workbench.space."+juce::String((int)i));ui::styleSecondaryButton(button);
            button.setTooltip(juce::String::fromUTF8("기능 목록을 선택합니다. 현재 편집기와 진행 중인 작업은 유지됩니다."));
            button.onClick=[this,i]{selectSpace((WorkbenchSpace)i);};
        }
        for(size_t i=0;i<workbenchDestinations().size();++i)
        {
            const auto& destination=workbenchDestinations()[i];auto button=std::make_unique<FunctionButton>(destination.title);
            button->setComponentID("workbench.function."+juce::String((int)destination.page));
            button->setTooltip(destination.detail);button->indentedLeaf=true;ui::styleSecondaryButton(*button);
            button->onClick=[this,i]{const auto& destination=workbenchDestinations()[i];const int family=measurementFamily(destination.page);if(family>=0)go(measurementChoice[(size_t)family]);else navigate(destination);};
            functionContent.addAndMakeVisible(*button);functions.push_back(std::move(button));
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
            gainLabels[i].setMinimumHorizontalScale(1.f);slider.setRange(-100.,0.,.1);slider.setTextValueSuffix(" dB");
            slider.setSliderStyle(juce::Slider::LinearHorizontal);slider.setTextBoxStyle(juce::Slider::TextBoxRight,false,82,28);
            ui::styleSliderTextBox(slider);slider.setComponentID("workbench.gain."+juce::String((int)i));slider.setTitle(gainNames[i]);
            slider.onValueChange=[this,i]{if(!updating&&gains[i].isEnabled()&&gains[i].isVisible())controller.setLevel((int)i,gains[i].getValue(),trChoice.getSelectedId()-1);};
        }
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
        const juce::String sectionNames[]={juce::String::fromUTF8("SUB 통합"),juce::String::fromUTF8("크로스오버"),juce::String::fromUTF8("MIMO 룸 보정")};
        for(size_t i=0;i<outputSections.size();++i)
        {
            auto& button=outputSections[i];functionContent.addChildComponent(button);ui::styleSecondaryButton(button);button.indentedLeaf=true;
            button.setComponentID("workbench.lowband.section."+juce::String((int)i));button.setButtonText(sectionNames[i]);
            button.onClick=[this,i]{if(!controller.editsLocked()&&sectionAvailable((int)i))go(outputSectionPage((int)i));};
        }
        body.addChildComponent(sectionReason);sectionReason.setFont(juce::FontOptions(ui::secondaryFontSize));sectionReason.setMinimumHorizontalScale(1.f);
        sectionReason.setJustificationType(juce::Justification::topLeft);sectionReason.setComponentID("workbench.lowband.reason");
        setPresentation(workbenchDestinations().front());refresh();
        setDark(true);
    }
    ~SignalWorkbench() override
    {shortcuts.setLookAndFeel(nullptr);themeButton.setLookAndFeel(nullptr);stopTimer();sharedEditors.reset();bodyViewport.setViewedComponent(nullptr,false);functionViewport.setViewedComponent(nullptr,false);body.removeChildComponent(&host);if(outputAssignments)body.removeChildComponent(outputAssignments.getComponent());}
    std::function<void(bool)> themeChanged;
    void setDark(bool dark)
    {
        palette.dark=dark;
        themeButton.setButtonText(juce::String::fromUTF8(dark?"라이트":"다크"));
        themeButton.setTitle(themeButton.getButtonText()+juce::String::fromUTF8(" 테마로 전환"));
        themeButton.setTooltip(themeButton.getTitle());
        for(auto* label:{&title,&description,&outputStatus,&outputMeter,&stateSummary,&categoryHeading,&functionHeading})
            label->setColour(juce::Label::textColourId,label==&title?palette.ink():palette.secondary());
        for(auto& label:gainLabels)label.setColour(juce::Label::textColourId,palette.ink());
        for(auto& label:railGroups)label.setColour(juce::Label::textColourId,palette.secondary());
        measurementToolsHeading.setColour(juce::Label::textColourId,palette.secondary());
        for(auto* c:std::initializer_list<juce::Component*>{&bodyViewport,&inputMeter,&outputType,&trChoice,
                &stateToggle,&stateText,&measurementMethod,&measurementTarget,&measurementMethodLabel,&measurementTargetLabel})
            c->setComponentEffect(dark?&editorPalette:nullptr);
        for(auto& gain:gains)gain.setComponentEffect(dark?&editorPalette:nullptr);
        if(themeChanged)themeChanged(dark);
        repaint();
    }
    std::function<bool(bool)> selectLayoutMicrophones;
    std::function<void(const WorkbenchDestination&)> onNavigate;
    std::function<void()> onReviewOutput; // Compatibility only; no second output-review entry.
    PlaybackContext& context() noexcept {return playbackContext;}
    std::function<void()> onSourceMimo,onOutputContextChanged,onAdvancedDiagnostics;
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
        case WorkbenchPage::renderer:case WorkbenchPage::xtc:case WorkbenchPage::sourceMimo:case WorkbenchPage::source:case WorkbenchPage::timing:case WorkbenchPage::headphone:case WorkbenchPage::analysis:case WorkbenchPage::tracking:case WorkbenchPage::omniLayoutMeasurement:case WorkbenchPage::layoutMeasurement:case WorkbenchPage::binauralMeasurement:case WorkbenchPage::headphoneMeasurement:return 1;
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
        auto area=getLocalBounds();const bool compact=getWidth()<1180;
        const bool headphones=controller.state().selected==PlaybackOutputType::headphones,hasTr=trChoice.getNumItems()>0;
        std::array<size_t,4> visibleGains{};int gainCount=0;
        for(size_t i=0;i<gains.size();++i)
        {
            const bool visible=i==0||(i==1?headphones:hasTr);
            gains[i].setVisible(visible);gainLabels[i].setVisible(visible);
            if(visible)visibleGains[(size_t)gainCount++]=i;
            else {gains[i].setBounds({});gainLabels[i].setBounds({});}
        }
        trChoice.setVisible(hasTr);if(!hasTr)trChoice.setBounds({});
        const auto [stripWidth,columns,rows]=InputDockLayout::forWidth(getWidth(),gainCount);
        dockBounds=area.removeFromTop(158+(rows-1)*58);
        auto listening=dockBounds.reduced(12,6);
        auto top=listening.removeFromTop(40);
        themeButton.setBounds(top.removeFromRight(88).reduced(0,3));
        top.removeFromRight(18);
        shortcuts.setBounds(top);
        listening.removeFromTop(4);
        auto output=listening.removeFromLeft(compact?158:180);
        outputType.setBounds(output.removeFromTop(40));listening.removeFromLeft(12);
        auto status=listening.removeFromBottom(22).withLeft(output.getX());
        outputMeter.setBounds(listening.removeFromBottom(24).withLeft(output.getX()));
        outputStatus.setBounds(status);
        inputMeter.setBounds(listening.removeFromRight(stripWidth).withHeight(52));
        listening.removeFromRight(12);
        for(int start=0,row=0;start<gainCount;start+=columns,++row)
        {
            const int count=std::min(columns,gainCount-start),cellWidth=(listening.getWidth()-12*(count-1))/count;
            for(int column=0;column<count;++column)
                placeGain(visibleGains[(size_t)(start+column)],{listening.getX()+column*(cellWidth+12),listening.getY()+row*58,
                    gainCount==1?std::min(560,cellWidth):cellWidth,52});
        }
        const int rail=navigationWidth();auto navigation=area.removeFromLeft(rail).reduced(8,10);
        updateNavigationMetrics(navigation.getHeight());
        categoryHeading.setBounds(navigation.removeFromTop(24));
        for(auto& button:nav){button.setBounds(navigation.removeFromTop(navigationRowHeight));navigation.removeFromTop(navigationGap);}
        // Keep a complete readable leaf reachable even below the normal window
        // minimum. Spend the section's optional gap before clipping a task row.
        const int sectionGap=std::clamp(navigation.getHeight()-28-4-navigationRowHeight,0,12);
        navigation.removeFromTop(sectionGap);functionHeading.setBounds(navigation.removeFromTop(28));
        navigation.removeFromTop(4);functionViewport.setBounds(navigation);layoutFunctions();
        // Real measurement owners already present their own title, purpose
        // and next action. Keep the typed shell title for accessibility and
        // concentrate visible shell navigation in the family/choice row.
        const bool measuring=measurementFamily(current.page)>=0&&!(sharedEditors&&sharedEditors->active());
        title.setVisible(!measuring);
        auto editor=area.reduced(10,8);auto heading=editor.removeFromTop(measuring?0:32);
        if(stateToggle.isVisible())
        {
            stateToggle.setBounds(heading.removeFromRight(260));heading.removeFromRight(10);
        }
        title.setBounds(heading);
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
        if(measurementPage)
        {
            auto row=editor.removeFromTop(36);
            auto target=row.removeFromLeft(showMethod?row.getWidth()/2:row.getWidth());
            measurementTargetLabel.setBounds(target.removeFromLeft(40));measurementTarget.setBounds(target.reduced(2));
            measurementMethodLabel.setBounds(row.removeFromLeft(72));measurementMethod.setBounds(row.reduced(2));
            editor.removeFromTop(4);
        }
        bodyViewport.setBounds(editor);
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
        playbackContext.setVisible(playback);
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
            const int contextHeight = playbackContext.preferredContentHeight(width);
            const int assignmentsHeight = outputAssignments && assignmentHeight ? assignmentHeight(width) : 0;
            const int editHeight = contextHeight + 6 + assignmentsHeight;
            body.setSize(width, std::max(available, editHeight));
            playbackContext.setBounds(0, 0, width, contextHeight);
            if(outputAssignments) outputAssignments->setBounds(0, contextHeight + 6, width, assignmentsHeight);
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
        graphics.setColour(palette.bar());graphics.fillRect(dockBounds.withHeight(50));
        graphics.setColour(palette.line());graphics.drawHorizontalLine(dockBounds.getBottom()-1,0.f,(float)getWidth());
        const int rail=navigationWidth();
        graphics.setColour(palette.rail());graphics.fillRect(0,dockBounds.getBottom(),rail,getHeight()-dockBounds.getBottom());
        graphics.setColour(palette.line());graphics.drawVerticalLine(rail,(float)dockBounds.getBottom(),(float)getHeight());
        graphics.drawHorizontalLine(functionHeading.getY()-6,8.f,(float)rail-8.f);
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
        const int selectedTr=trChoice.getSelectedId()-1;
        const double values[]={state.systemDb,bank.headphoneDb,bank.trGroupDb,juce::isPositiveAndBelow(selectedTr,32)?bank.trDb[(size_t)selectedTr]:0.};
        for(size_t i=0;i<gains.size();++i)
        {gains[i].setValue(values[i],juce::dontSendNotification);gains[i].setEnabled(!locked&&(i!=1||state.selected==PlaybackOutputType::headphones)&&(i<2||trChoice.getNumItems()>0)&&(i!=3||selectedTr>=0));}
        trChoice.setEnabled(!locked&&trChoice.getNumItems()>0);
        juce::String status=korean::text(controller.status());PlaybackRecoveryAction recovery=PlaybackRecoveryAction::none;
        if(readDockStatus)
        {
            auto health=readDockStatus();
            inputMeter.showInput(std::move(health.input));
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
        {playbackContext.refresh();if(playbackContext.getHeight()!=playbackContext.preferredContentHeight())resized();}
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
    {return controller.editsLocked()?juce::String::fromUTF8("현재 작업이 콘텐츠 EQ 편집을 잠갔습니다."):
        localInlineStatus.isNotEmpty()?localInlineStatus:juce::String::fromUTF8("표시할 콘텐츠 EQ 편집기가 없습니다.");}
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
    static bool railDestination(const WorkbenchDestination& destination) noexcept
    {
        if(destination.page==WorkbenchPage::playback||destination.page==WorkbenchPage::subs)return false;
        return destination.space!=WorkbenchSpace::measurement||destination.page==WorkbenchPage::binauralMeasurement
            ||destination.page==WorkbenchPage::roomMeasurement||destination.page==WorkbenchPage::outputFilters||destination.page==WorkbenchPage::exportIr;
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
            outputSections[i].setEnabled(true);
            outputSections[i].setToggleState(current.page==WorkbenchPage::subs&&current.outputSection==(int)i,juce::dontSendNotification);
            outputSections[i].setEnabled(!locked&&available);
            const auto reason=locked?juce::String::fromUTF8("작업 중 · 잠금"):available?juce::String{}:i==2?juce::String::fromUTF8("스피커 출력에서 사용"):
                !controller.state().active().includeSubs?juce::String::fromUTF8("SUB 개수와 출력 배정 확인"):juce::String::fromUTF8("SUB 출력 배정 필요");
            outputSections[i].setTitle(outputSections[i].getButtonText()+(reason.isNotEmpty()?juce::String::fromUTF8 (" · ")+reason:juce::String{}));
            outputSections[i].setDescription(reason);
            outputSections[i].setTooltip((i==2?juce::String::fromUTF8("스피커 청취 환경의 실제 출력 MIMO · SUB 없이도 사용합니다."):juce::String::fromUTF8("재생 구성의 SUB 개수와 실제 출력 배정이 필요합니다. 단일 SUB의 다음 단계는 실제 편집기가 안내합니다."))+(reason.isNotEmpty()?"\n"+reason:juce::String{}));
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
            case WorkbenchPage::analysis:case WorkbenchPage::tracking:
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
        auto caption=bounds.removeFromTop(22);
        if(index==3){const int choiceWidth=std::min(110,caption.getWidth()*2/5);trChoice.setBounds(caption.removeFromRight(choiceWidth));}
        gainLabels[index].setBounds(caption);gains[index].setBounds(bounds.removeFromTop(30));
    }
    void selectSpace(WorkbenchSpace space)
    {selectedSpace=space;functionViewport.setViewPosition(0,0);updateFunctionCaptions();layoutFunctions();revealSelectedLeaf();}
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
        if(current.page==WorkbenchPage::headphone)target=WorkbenchPage::speakerResponse;
        else if(current.page==WorkbenchPage::speakerResponse)target=WorkbenchPage::headphone;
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
    void updateNavigationMetrics(int availableHeight)
    {
        // Size both lists together against the largest category, so neither
        // category changes nor output availability shift the navigation rows.
        std::array<int,3> counts{};
        for(const auto& destination:workbenchDestinations())if(railDestination(destination))++counts[(size_t)destination.space];
        // Playback deliberately scrolls vertically; every child keeps a readable row.
        counts[0]+=(int)playbackSections.size()+(int)outputSections.size()+6;
        ++counts[1]; // Noninteractive measurement-tools heading.
        const int rows=(int)nav.size()+*std::max_element(counts.begin(),counts.end());
        const int headingHeight=24+12+28+4;
        const int available=std::max(0,availableHeight-headingHeight);
        navigationGap=available>=rows*36+(rows-1)*4?4:3;
        navigationRowHeight=juce::jlimit(36,44,(available-(rows-1)*navigationGap)/rows);
    }
    int navigationWidth() const noexcept { return juce::jlimit(196,264,juce::roundToInt(getWidth()*0.24f)); }
    bool pageBelongsToOutput(WorkbenchPage page) const
    {
        const bool headphones=controller.state().selected==PlaybackOutputType::headphones;
        if(page==WorkbenchPage::headphone||page==WorkbenchPage::sourceMimo)return headphones;
        if(page==WorkbenchPage::source||page==WorkbenchPage::timing)return headphones||(measuredBrirRequired&&measuredBrirRequired());
        if(page==WorkbenchPage::correction)return !headphones;
        if(page==WorkbenchPage::speakerResponse)return !headphones||controller.state().active().includeSubs;
        return true;
    }
    void layoutFunctions()
    {
        const auto& destinations=workbenchDestinations();
        const bool playback=selectedSpace==WorkbenchSpace::workbench;
        const bool measurement=selectedSpace==WorkbenchSpace::measurement;
        measurementToolsHeading.setVisible(measurement);
        for(auto& group:railGroups)group.setVisible(playback);
        for(auto& button:playbackSections)button.setVisible(playback);
        for(size_t i=0;i<outputSections.size();++i)
        outputSections[i].setVisible(playback&&(i!=2||controller.state().selected==PlaybackOutputType::speakers));
        for(size_t i=0;i<destinations.size();++i)
        {
            const bool visible=destinations[i].space==selectedSpace&&railDestination(destinations[i])&&pageBelongsToOutput(destinations[i].page);
            functions[i]->setVisible(visible);
        }
        int count=0;for(const auto& destination:destinations)if(destination.space==selectedSpace&&railDestination(destination)&&pageBelongsToOutput(destination.page))++count;
        const int groupHeight=26,groupGap=10;
        const int extraLeaves=(int)playbackSections.size()+(controller.state().selected==PlaybackOutputType::speakers?3:2);
        const int groups=(int)railGroups.size();
        const int height=playback?(count+extraLeaves)*(navigationRowHeight+navigationGap)+groups*groupHeight+(groups-1)*groupGap-navigationGap:
            count*navigationRowHeight+std::max(0,count-1)*navigationGap+(measurement?groupHeight+groupGap:0);
        const bool overflow=height>functionViewport.getHeight();
        functionContent.setSize(std::max(1,functionViewport.getWidth()-(overflow?functionViewport.getScrollBarThickness():0)),std::max(1,height));
        int y=0;
        const auto place=[&](juce::Component& button)
        {
            button.setBounds(0,y,functionContent.getWidth(),navigationRowHeight);
            y+=navigationRowHeight+navigationGap;
        };
        const auto page=[&](WorkbenchPage requested)
        {for(size_t i=0;i<destinations.size();++i)if(destinations[i].page==requested&&functions[i]->isVisible()){place(*functions[i]);return;}};
        const auto group=[&](size_t index)
        {if(index>0)y+=groupGap;railGroups[index].setBounds(0,y,functionContent.getWidth(),groupHeight);y+=groupHeight;};
        if(playback)
        {
            group(0);for(auto& button:playbackSections)place(button);page(WorkbenchPage::customMix);
            group(1);page(WorkbenchPage::input);page(WorkbenchPage::inputTone);
            group(2);page(WorkbenchPage::source);page(WorkbenchPage::renderer);page(WorkbenchPage::sourceMimo);page(WorkbenchPage::tracking);
            group(3);page(WorkbenchPage::xtc);page(WorkbenchPage::analysis);
            group(4);for(auto& button:outputSections)if(button.isVisible())place(button);page(WorkbenchPage::correction);
            group(5);page(WorkbenchPage::headphone);page(WorkbenchPage::speakerResponse);page(WorkbenchPage::trResponse);
        }
        else if(measurement)
        {
            page(WorkbenchPage::binauralMeasurement);page(WorkbenchPage::roomMeasurement);
            y+=groupGap;measurementToolsHeading.setBounds(0,y,functionContent.getWidth(),groupHeight);y+=groupHeight;
            for(auto requested:{WorkbenchPage::outputFilters,WorkbenchPage::exportIr})
                for(size_t i=0;i<destinations.size();++i)if(destinations[i].page==requested)place(*functions[i]);
        }
        else for(size_t i=0;i<destinations.size();++i)if(functions[i]->isVisible())place(*functions[i]);
        const juce::Point<int> viewportSize{functionViewport.getWidth(),functionViewport.getHeight()};
        const bool geometryChanged=viewportSize!=lastFunctionViewportSize;
        lastFunctionViewportSize=viewportSize;
        if(geometryChanged)revealSelectedLeaf();
    }
    void revealSelectedLeaf()
    {
        // Browsing another category does not navigate or move its list. Only
        // explicit entry, re-entry or changed geometry restores active context.
        if(selectedSpace!=current.space)return;
        juce::Component* leaf=nullptr;int group=-1;
        if(current.page==WorkbenchPage::playback&&juce::isPositiveAndBelow(current.playbackSection,(int)playbackSections.size()))
        {leaf=&playbackSections[(size_t)current.playbackSection];group=0;}
        else if(current.page==WorkbenchPage::subs&&juce::isPositiveAndBelow(current.outputSection,(int)outputSections.size()))
        {leaf=&outputSections[(size_t)current.outputSection];group=4;}
        else
        {
            const int family=measurementFamily(current.page);
            for(size_t i=0;i<workbenchDestinations().size();++i)
            {
                const auto& destination=workbenchDestinations()[i];
                if(destination.space==selectedSpace&&railDestination(destination)
                    &&(destination.page==current.page||(family>=0&&measurementFamily(destination.page)==family)))
                {leaf=functions[i].get();break;}
            }
        }
        if(!leaf||!leaf->isVisible())return;
        const auto visible=functionViewport.getViewArea();
        if(visible.isEmpty()||visible.contains(leaf->getBounds()))return;
        if(current.space==WorkbenchSpace::workbench&&group<0)
        {
            switch(current.page)
            {
                case WorkbenchPage::input:case WorkbenchPage::inputTone:group=1;break;
                case WorkbenchPage::renderer:case WorkbenchPage::source:case WorkbenchPage::sourceMimo:case WorkbenchPage::tracking:group=2;break;
                case WorkbenchPage::xtc:case WorkbenchPage::analysis:group=3;break;
                case WorkbenchPage::correction:group=4;break;
                case WorkbenchPage::headphone:case WorkbenchPage::speakerResponse:case WorkbenchPage::trResponse:group=5;break;
                case WorkbenchPage::customMix:group=0;break;
                default:break;
            }
        }
        // Prefer the parent heading when it and the leaf fit together. A very
        // short rail must prioritize the leaf over the beginning of its group.
        int top=leaf->getY();
        if(current.space==WorkbenchSpace::measurement&&(current.page==WorkbenchPage::outputFilters||current.page==WorkbenchPage::exportIr)
            &&leaf->getBottom()-measurementToolsHeading.getY()<=visible.getHeight())top=measurementToolsHeading.getY();
        if(group>=0&&leaf->getBottom()-railGroups[(size_t)group].getY()<=visible.getHeight())
            top=railGroups[(size_t)group].getY();
        functionViewport.setViewPosition(0,top);
    }
    juce::String destinationTitle(const WorkbenchDestination& destination) const
    {
        const bool headphones=controller.state().selected==PlaybackOutputType::headphones;
        if(destination.page==WorkbenchPage::playback&&juce::isPositiveAndBelow(destination.playbackSection,(int)playbackSections.size()))
            return playbackSections[(size_t)destination.playbackSection].getButtonText();
        if(destination.page==WorkbenchPage::subs&&juce::isPositiveAndBelow(destination.outputSection,(int)outputSections.size()))
            return outputSections[(size_t)destination.outputSection].getButtonText();
        if(destination.page==WorkbenchPage::xtc)return headphones?juce::String::fromUTF8("가상 스피커 XTC"):juce::String::fromUTF8("물리 스피커 XTC");
        if(destination.page==WorkbenchPage::analysis)return headphones?juce::String::fromUTF8("가상 스피커 XTC 보고서"):juce::String::fromUTF8("물리 스피커 XTC 보고서");
        if(destination.page==WorkbenchPage::speakerResponse&&headphones)return juce::String::fromUTF8("SUB 무반향 응답 보정");
        return destination.title;
    }
    void updateFunctionCaptions()
    {
        const juce::String headings[]={juce::String::fromUTF8("재생 기능"),juce::String::fromUTF8("측정 대상·작업"),juce::String::fromUTF8("장치·환경 기능")};
        functionHeading.setText(headings[(int)selectedSpace],juce::dontSendNotification);
        railGroups[3].setText(controller.state().selected==PlaybackOutputType::headphones?juce::String::fromUTF8("가상 스피커 XTC"):juce::String::fromUTF8("물리 스피커 XTC"),juce::dontSendNotification);
        for(size_t i=0;i<playbackSections.size();++i)
            playbackSections[i].setToggleState(current.page==WorkbenchPage::playback&&current.playbackSection==(int)i,juce::dontSendNotification);
        for(size_t i=0;i<nav.size();++i)
        {
            const bool selected=(int)selectedSpace==(int)i;nav[i].setToggleState(selected,juce::dontSendNotification);
            nav[i].setColour(juce::TextButton::textColourOffId,ui::textColour());
            const bool attention=recoveryPage&&std::any_of(workbenchDestinations().begin(),workbenchDestinations().end(),[&](const auto& destination){return destination.page==*recoveryPage&&(int)destination.space==(int)i;});
            nav[i].setTooltip(attention?juce::String::fromUTF8("확인이 필요한 기능이 있습니다. 이 영역의 기능 목록을 선택합니다."):juce::String::fromUTF8("기능 목록 선택 · 현재 편집기는 유지됩니다."));
        }
        for(size_t i=0;i<functions.size();++i)
        {
            const auto& destination=workbenchDestinations()[i];
            const int family=measurementFamily(destination.page);
            const auto caption=destination.page==WorkbenchPage::xtc?juce::String::fromUTF8("설계·적용"):destination.page==WorkbenchPage::analysis?juce::String::fromUTF8("결과 보고서"):family==0?juce::String::fromUTF8("양이 측정"):family==1?juce::String::fromUTF8("전지향성 측정"):destinationTitle(destination);const auto reason=unavailableReason(destination.page);const bool speakerOnly=reason.isNotEmpty();
            const bool selected=destination.page!=WorkbenchPage::playback&&destination.page!=WorkbenchPage::subs
                &&(current.page==destination.page||(family>=0&&family==measurementFamily(current.page)));
            // Context changes may disable the selected page. Preserve that
            // selection while projecting availability; never choose a sibling.
            functions[i]->setEnabled(true);
            functions[i]->setToggleState(selected,juce::dontSendNotification);
            const bool attention=recoveryPage&&(*recoveryPage==destination.page||(family>=0&&family==measurementFamily(*recoveryPage)));
            functions[i]->setEnabled(!speakerOnly);
            functions[i]->setButtonText((attention?juce::String("! "):juce::String{})+caption);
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
        if(current.page==WorkbenchPage::inputTone&&!hasInlineFeatureEditor())localInlineStatus=juce::String::fromUTF8("콘텐츠 EQ 편집기를 표시하지 못했습니다.");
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
        const bool changed=current.page!=destination.page,spaceChanged=selectedSpace!=destination.space;
        if(changed)inlineReturnScroll.reset();
        const int previousSection=current.outputSection,previousPlaybackSection=current.playbackSection;current=destination;selectedSpace=destination.space;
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
    EditorPalette editorPalette{palette};
    juce::TextButton themeButton;
    juce::Component body,functionContent;juce::Viewport bodyViewport,functionViewport;
    juce::Component& host;PlaybackOutputController& controller;PlaybackContext playbackContext;ListeningShortcuts shortcuts;bool updating=false,stateExpanded=false;juce::String trKey;
    WorkbenchDestination current=workbenchDestinations().front();WorkbenchSpace selectedSpace=WorkbenchSpace::workbench;
    std::optional<WorkbenchPage> recoveryPage;
    std::optional<PlaybackOutputType> lastOutput;
    std::array<FunctionButton,3> nav;std::vector<std::unique_ptr<FunctionButton>> functions;
    juce::Label title,description,outputStatus,outputMeter,stateSummary,categoryHeading,functionHeading,measurementToolsHeading;juce::TextButton stateToggle;juce::TextEditor stateText;
    std::array<FunctionButton,1> playbackSections;std::array<juce::Label,6> railGroups;
    juce::ComboBox outputType,trChoice;std::array<juce::Slider,4> gains;std::array<juce::Label,4> gainLabels;
    int navigationRowHeight=36,navigationGap=4,selectedOutputSection=-1;
    juce::Component::SafePointer<juce::Component> outputAssignments;std::function<int(int)> assignmentHeight;
    std::array<WorkbenchPage,2> measurementChoice{WorkbenchPage::layoutMeasurement,WorkbenchPage::roomMeasurement};
    juce::ComboBox measurementTarget,measurementMethod;juce::Label measurementTargetLabel,measurementMethodLabel;
    int lastMeasurementFamily=-1;
    std::array<FunctionButton,3> outputSections;juce::Label sectionReason;bool sourceMimoOpenQueued=false;juce::String localInlineStatus;
    juce::Rectangle<int> dockBounds;juce::Point<int> lastFunctionViewportSize{-1,-1};
    // One owner for hover help throughout this shell, including disabled rows
    // and the renderer selector. JUCE's lookup supports disabled TooltipClients.
    WorkbenchTooltips tooltips{*this};
    InputMeterStrip inputMeter;
    DockVisibility dockVisibility{*this};
};
}
