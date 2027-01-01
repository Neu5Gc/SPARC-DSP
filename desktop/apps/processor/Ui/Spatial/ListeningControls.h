#pragma once
#include "JuceIncludes.h"
#include "UiTheme.h"
#include "Spatialization/OmniRoom.h"
#include <sstream>
#include "Audio/VirtualAvr/WindowsInputFormat.h"

namespace xtc
{
struct ListeningSelection
{
    bool stereo=false,xtc=false,headphones=true,editable=true;
    double atmosDb=0;
    avr::WindowsInputFormat windowsFormat=avr::WindowsInputFormat::unknown;
    bool windowsAvailable=false,windowsBusy=false;
    juce::String windowsStatus;
    bool spatialBypassed=false,stereoXtc=false;
    bool stereoXtcTracking=false;
    double trackingDistanceMetres=2;
    bool bedDirect=false;
    bool virtualAvrInput=true;
    int measuredYawCount=0;
    bool mat21Test=false;
    spatial::ListeningPlan plan;
};
// The input menu edits Windows endpoint format, not decoded Atmos downmix.
// XTC and programme gain remain independent Renderer/Engine controls.
class ListeningControls final:public juce::Component
{
public:
    using Plan=spatial::ListeningPlan;
    std::function<void(Plan)> editPlan;
    static constexpr int height=180;
    int getPreferredHeight(int width) const noexcept
    {return 128+planHeight()+(format.isVisible()?32:0)+(tracking.isVisible()?32:0)+(width<=stackedWidth?37:0);}
    int getPreferredHeight() const noexcept {return getPreferredHeight(getWidth());}
    std::function<void()> onPreferredHeightChanged;
    std::function<ListeningSelection()> read;
    std::function<void(bool,bool)> editPresentation;
    std::function<void(bool)> editSpatialBypass,editStereoXtc,editDownmix;
    std::function<void()> editConventionalPlayback;
    std::function<void(bool)> editStereoTracking;
    std::function<void(double)> editTrackingDistance;
    std::function<void(avr::WindowsInputFormat)> editWindowsFormat;
    std::function<void()> refreshWindowsFormat;
    std::function<bool(double,juce::String&)> editAtmos;
    ListeningControls()
    {
        initPlan();
        setComponentID("listening.controls");label.setText(juce::String::fromUTF8("Windows 입력"),juce::dontSendNotification);
        downmix.setButtonText(juce::String::fromUTF8("다채널·객체 다운믹스"));downmix.setComponentID("listening.downmix");
        downmix.setTooltip(juce::String::fromUTF8("켜면 기존 가상 음장으로 채널·객체를 두 귀 신호에 합칩니다. 끄면 이름이 FL/FR인 신호만 XTC 또는 헤드폰으로 보냅니다. Windows 입력 형식은 바꾸지 않습니다."));
        presentation.setComponentID("listening.presentation");
        format.addItem("PCM Stereo / FL FR",1);format.addItem("PCM 5.1",2);format.addItem("PCM 7.1",3);format.addItem(juce::String::fromUTF8("Dolby Atmos · MAT 2.1 실험"),4);
        format.setTextWhenNothingSelected(juce::String::fromUTF8("Windows 형식 확인"));
        format.setComponentID("listening.format");xtc.setComponentID("listening.xtc");
        format.setTooltip(juce::String::fromUTF8("Windows 장치 형식만 바꿉니다. 게임 MAT 2.1은 재생 환경·출력 배정에서 실험 재생을 켜야 합니다. 7.1.4와 최대 20개 동적 객체를 처리합니다. 위치는 추정값입니다. 대안은 PCM 5.1 또는 7.1입니다. 공간 음향 공급자 활성화는 별도로 확인하세요."));
        refreshButton.setButtonText(juce::String::fromUTF8("새로 고침"));ui::styleSecondaryButton(refreshButton);
        windowsSound.setButtonText(juce::String::fromUTF8("Windows 소리 설정..."));ui::styleSecondaryButton(windowsSound);
        windowsSound.onClick=[] {juce::URL("ms-settings:sound").launchInDefaultBrowser();};
        levelLabel.setText(juce::String::fromUTF8("Atmos 레벨"),juce::dontSendNotification);level.setRange(-24,12,.1);level.setTextValueSuffix(" dB");
        level.setSliderStyle(juce::Slider::LinearHorizontal);level.setTextBoxStyle(juce::Slider::TextBoxRight,false,88,28);
        level.setComponentID("listening.atmosGain");
        level.setTooltip(juce::String::fromUTF8("공통 입력 볼륨 전에 디코딩된 Atmos에만 적용하는 게인입니다. PCM은 유지됩니다. 기본값은 0 dB이고 20 ms 동안 서서히 바뀝니다. 음량을 자동으로 맞추지 않습니다."));
        ui::styleComboBox(format);ui::styleSliderTextBox(level);
        for(auto* c:std::initializer_list<juce::Component*>{&downmix,&presentation,&label,&format,&refreshButton,&xtc,&levelLabel,&level,&status,&windowsSound})addAndMakeVisible(c);
        ui::styleComboBox(presentation);downmix.setColour(juce::ToggleButton::textColourId,ui::textColour());
        tracking.setButtonText(juce::String::fromUTF8("스테레오 XTC 추적: 현재 BRIR + XTC"));tracking.setComponentID("listening.trackStereoXtc");
        tracking.setTooltip(juce::String::fromUTF8("헤드폰 스테레오 XTC 전용입니다. 백그라운드에서 현재 모델링 BRIR로 선택한 생성기를 다시 계산합니다. 회전과 추정한 좌우·앞뒤 이동은 같은 H*C 스냅샷을 사용합니다. 초기 경로는 합성하며 후기 음장은 국소적으로 고정합니다. 일반 공간 처리·Atmos XTC와 다릅니다."));
        tracking.onClick=[this]{if(editStereoTracking)editStereoTracking(tracking.getToggleState());refresh();};
        for(int cm:{150,200,250,300})trackingDistance.addItem(juce::String(cm/100.,1)+juce::String::fromUTF8(" m 가상 거리"),cm);
        trackingDistance.setComponentID("listening.trackingRange");ui::styleComboBox(trackingDistance);
        trackingDistance.onChange=[this]{if(editTrackingDistance&&trackingDistance.getSelectedId()>0)editTrackingDistance(trackingDistance.getSelectedId()/100.);};
        trackingDistance.setTooltip(juce::String::fromUTF8("가상 스피커와 머리 사이에 가정한 거리입니다. 원래 방을 측정해 복원한 거리가 아닙니다."));
        addAndMakeVisible(tracking);addAndMakeVisible(trackingDistance);
        downmix.onClick=[this]{if(downmix.isEnabled()&&editDownmix)editDownmix(downmix.getToggleState());refresh();};
        presentation.onChange=[this]
        {
            if(!read||!read().editable)return;
            const auto s=read();const int id=presentation.getSelectedId();
            if(editPlan)
            {
                auto plan=s.plan;
                plan.output=id==3?Plan::xtcPair:id==4?Plan::surround:Plan::direct;
                editPlan(plan);
            }
            else if(id==1&&!s.headphones&&editConventionalPlayback)editConventionalPlayback();
            else if((id==2||id==3)&&editPresentation)editPresentation(s.stereo,id==3);
            refresh();
        };
        for(auto* l:{&label,&levelLabel,&status})l->setColour(juce::Label::textColourId,ui::textColour());
        status.setComponentID("listening.status");status.setJustificationType(juce::Justification::topLeft);status.setMinimumHorizontalScale(1.f);
        xtc.setColour(juce::ToggleButton::textColourId,ui::textColour());
        format.onChange=[this]{if(editWindowsFormat)editWindowsFormat(static_cast<avr::WindowsInputFormat>(format.getSelectedId()));refresh();};
        refreshButton.onClick=[this]{if(refreshWindowsFormat)refreshWindowsFormat();refresh();};
        xtc.onClick=[this]{if(editPresentation&&read)editPresentation(read().stereo,xtc.getToggleState());};
        level.onValueChange=[this]{juce::String error;if(editAtmos&&!editAtmos(level.getValue(),error))localError=error;else localError.clear();refresh();};
    }
    void refresh()
    {
        if(!read)return;const auto s=read();
        const bool earDownmixAvailable=!s.spatialBypassed&&!s.bedDirect&&(s.headphones||s.xtc||s.stereoXtc);
        const bool earDownmix=earDownmixAvailable&&!s.stereo;
        if(downmix.isEnabled())downmix.setToggleState(earDownmix,juce::dontSendNotification);else downmix.getToggleStateValue()=earDownmix;
        downmix.setEnabled(s.editable&&earDownmixAvailable);
        if(presentation.getNumItems()==0||presentationHeadphones!=s.headphones)
        {
            presentationHeadphones=s.headphones;
            presentation.clear(juce::dontSendNotification);
            if(editPlan)
            {
                presentation.addItem(juce::String::fromUTF8("① XTC · 2ch"),3);
                presentation.addItem(juce::String::fromUTF8("② 업믹싱"),4);
                presentation.addItem(juce::String::fromUTF8(s.headphones?"③ 가상 스피커 직결":"③ 물리 채널 기반 재생"),s.headphones?2:1);
            }
            else
            {
            if(!s.headphones)presentation.addItem(juce::String::fromUTF8("일반 스피커 · BED·객체 / 룸 보정"),1);
            presentation.addItem(s.headphones?juce::String::fromUTF8("헤드폰 · XTC 없음"):juce::String::fromUTF8("공간 처리 · 스피커 / XTC 없음"),2);
            presentation.addItem(s.headphones?juce::String::fromUTF8("헤드폰 · 가상 스피커 XTC"):juce::String::fromUTF8("스피커 XTC"),3);
            }
        }
        const bool showTracking=s.headphones&&s.stereoXtc&&!s.spatialBypassed;
        const bool measured=s.measuredYawCount>0;
        const bool layoutChanged=format.isVisible()!=s.virtualAvrInput||tracking.isVisible()!=showTracking
            ||trackingDistance.isVisible()!=(showTracking&&!measured)||xtc.isVisible();
        for(auto* c:std::initializer_list<juce::Component*>{&label,&format,&refreshButton,&windowsSound,&level,&levelLabel})c->setVisible(s.virtualAvrInput);
        presentation.setTextWhenNothingSelected(juce::String::fromUTF8("재생 방식을 선택하세요"));
        presentation.setSelectedId(s.headphones&&s.bedDirect&&!s.spatialBypassed?0:!s.headphones&&(s.bedDirect||s.spatialBypassed)?1:s.xtc||s.stereoXtc?3:2,juce::dontSendNotification);
        if(editPlan)
        {
            const auto p=s.plan;
            if(p.upmix())presentation.setSelectedId(4,juce::dontSendNotification);
            else if(!s.headphones&&!s.xtc&&!s.stereoXtc)presentation.setSelectedId(1,juce::dontSendNotification);
            const bool roomActive=p.canDesign(s.headphones)&&!s.stereo&&!s.spatialBypassed;
            room.setSelectedId(p.room+1,juce::dontSendNotification);
            preset.setSelectedId(p.preset+1,juce::dontSendNotification);
            content.setSelectedId(p.content+1,juce::dontSendNotification);
            strength.setSelectedId(p.immersive?2:1,juce::dontSendNotification);
            tail.setToggleState(p.measuredTail,juce::dontSendNotification);
            if(!send.isMouseButtonDown())send.setValue(p.sendPercent,juce::dontSendNotification);
            const bool target=targetTab.getToggleState();
            const bool available=roomActive||(!s.headphones&&s.xtc&&!s.stereo&&!s.spatialBypassed);
            roomTab.setVisible(true);targetTab.setVisible(true);
            phone.setVisible(target&&s.headphones);compare.setVisible(phone.isVisible());
            repair.setVisible(target&&!s.headphones);clean.setVisible(repair.isVisible());
            phone.setSelectedId(p.phoneTarget+1,juce::dontSendNotification);
            compare.setToggleState(p.phoneCompareOriginal,juce::dontSendNotification);
            repair.setToggleState(p.speakerRepair,juce::dontSendNotification);
            clean.setToggleState(p.cleanBass,juce::dontSendNotification);
            phone.setEnabled(s.editable&&available);
            phone.setItemEnabled(2,p.room==Plan::original&&p.calibrated);
            compare.setEnabled(s.editable&&available&&p.phoneTarget!=Plan::keep);
            compare.setButtonText(juce::String::fromUTF8(p.phoneCompareOriginal?"A · 원본 듣는 중":"B · 선택값 듣는 중"));
            repair.setEnabled(s.editable&&available&&!p.cleanBass);
            clean.setEnabled(s.editable&&available);
            room.setVisible(!target);room.setEnabled(s.editable&&roomActive);
            preset.setVisible(!target);preset.setEnabled(s.editable&&roomActive&&p.room);
            omni.setButtonText(juce::String::fromUTF8(p.calibrated?"Omni 교체…":"1점 Omni 불러오기…"));
            omni.setVisible(roomActive&&(target?s.headphones:bool(p.room)));
            tail.setVisible(!target&&roomActive&&p.room==Plan::redesign);
            for(auto* control:std::initializer_list<juce::Component*>{&content,&strength,&advanced,&send,&tail,&omni})
                control->setEnabled(s.editable);
            content.setVisible(p.upmix());strength.setVisible(p.upmix());advanced.setVisible(p.upmix());
            send.setVisible(p.upmix()&&advanced.getToggleState());
            downmix.setEnabled(s.editable&&(p.output==Plan::xtcPair||p.output==Plan::inherited)&&earDownmixAvailable);
            downmix.setButtonText(juce::String::fromUTF8(p.upmix()?"객체·채널 → 전면 확장":
                p.output==Plan::direct?(s.headphones?"채널 → BRIR":"채널 → 물리 출력"):"다채널·객체 다운믹스"));
            resized();
        }
        presentation.setEnabled(s.editable);
        const auto routeDescription=!s.headphones&&(s.bedDirect||s.spatialBypassed)?juce::String::fromUTF8("BED 채널과 객체를 실제 스피커 배치로 렌더링한 뒤 저역 배분·룸 보정을 적용합니다. 가상 공간은 추가하지 않습니다.")
            :!s.headphones&&!s.xtc&&!s.stereoXtc?juce::String::fromUTF8("채널과 객체를 실제 스피커 방향·배치로 렌더링합니다. 두 귀 신호로 합치지 않습니다.")
            :s.stereo?juce::String::fromUTF8("이름이 FL/FR인 입력만 사용합니다. 다른 채널과 객체는 두 귀 신호에 합치지 않습니다.")
            :juce::String::fromUTF8("기존 가상 음장으로 채널과 객체를 두 귀 신호에 합칩니다.");
        presentation.setTooltip(presentation.getText()+"\n"+(s.plan.upmix()
            ?juce::String::fromUTF8("전면 좌우를 확장하고 나머지 채널과 지연을 맞춥니다."):routeDescription));
        tracking.setVisible(showTracking);trackingDistance.setVisible(showTracking&&!measured);
        tracking.setButtonText(!measured?juce::String::fromUTF8("스테레오 XTC 추적: 현재 BRIR + XTC"):
            s.stereoXtcTracking?juce::String::fromUTF8("실측 각도를 쓰려면 모델 추적 끄기"):
            juce::String::fromUTF8("실측 ")+juce::String(s.measuredYawCount)+juce::String::fromUTF8("개 · 머리 추적에서 중앙 맞추기"));
        tracking.setTooltip(juce::String::fromUTF8(measured?
            "각도별 응답을 사용합니다. 머리 추적 화면에서 정면을 보고 중앙을 맞추세요. 모델 추적과 가상 거리는 함께 사용할 수 없습니다.":
            "헤드폰 스테레오 XTC 전용입니다. 회전과 추정 위치를 이용해 모델링 BRIR와 XTC를 함께 다시 계산합니다."));
        if(tracking.isEnabled())tracking.setToggleState(s.stereoXtcTracking,juce::dontSendNotification);else tracking.getToggleStateValue()=s.stereoXtcTracking;
        tracking.setEnabled(s.editable&&showTracking&&(!measured||s.stereoXtcTracking));
        trackingDistance.setSelectedId((int)std::lround(s.trackingDistanceMetres*100),juce::dontSendNotification);
        trackingDistance.setEnabled(!measured&&tracking.isEnabled()&&s.stereoXtcTracking);
        xtc.setVisible(false);
        format.setSelectedId(static_cast<int>(s.windowsFormat),juce::dontSendNotification);
        if(xtc.isEnabled())xtc.setToggleState(s.xtc,juce::dontSendNotification);else xtc.getToggleStateValue()=s.xtc;
        xtc.setButtonText(s.headphones?juce::String::fromUTF8("가상 스피커 XTC"):juce::String::fromUTF8("스피커 XTC"));
        if(!level.isMouseButtonDown())level.setValue(s.atmosDb,juce::dontSendNotification);
        format.setEnabled(s.editable&&s.windowsAvailable&&!s.windowsBusy);
        refreshButton.setEnabled(s.editable&&!s.windowsBusy);xtc.setEnabled(s.editable&&!s.spatialBypassed&&!s.stereoXtc);level.setEnabled(s.editable);
        const auto text=s.headphones&&s.bedDirect?juce::String::fromUTF8("저장된 헤드폰 + 일반 스피커 설정은 유효하지 않습니다. 헤드폰 재생 방식을 선택하세요.")
            :localError.isNotEmpty()?localError:s.virtualAvrInput&&s.windowsBusy?juce::String::fromUTF8("SPARC Windows 형식 확인·적용 중..."):s.windowsStatus;
        status.setText(text,juce::dontSendNotification);status.setTooltip(text);
        if(layoutChanged)resized();
        const auto preferred=getPreferredHeight();
        if(lastPreferredHeight!=preferred){lastPreferredHeight=preferred;if(onPreferredHeightChanged)onPreferredHeightChanged();}
    }
    void resized() override
    {
        auto area=getLocalBounds();
        if(editPlan)
        {
            auto place=[&](juce::Component& first,juce::Component& second)
            {
                auto line=area.removeFromTop(36).reduced(0,2);
                first.setBounds(line.removeFromLeft(line.getWidth()/2-3));
                line.removeFromLeft(6);second.setBounds(line);
            };
            place(roomTab,targetTab);
            if(phone.isVisible())place(phone,compare);
            else if(repair.isVisible())
            {
                repair.setBounds(area.removeFromTop(36));
                clean.setBounds(area.removeFromTop(36));
            }
            else place(room,preset);
            if(omni.isVisible())place(omni,tail);
        }
        auto row=area.removeFromTop(32);
        if(getWidth()<=stackedWidth)
        {
            presentation.setBounds(row);area.removeFromTop(5);
            downmix.setBounds(area.removeFromTop(32));
        }
        else {downmix.setBounds(row.removeFromLeft(210));presentation.setBounds(row);}
        area.removeFromTop(5);
        if(content.isVisible())
        {
            content.setBounds(area.removeFromTop(34));
            auto line=area.removeFromTop(36).reduced(0,2);
            advanced.setBounds(line.removeFromRight(76));strength.setBounds(line);
            if(send.isVisible())send.setBounds(area.removeFromTop(34));
        }
        if(format.isVisible())
        {
            row=area.removeFromTop(32);label.setBounds(row.removeFromLeft(110));
            if(xtc.isVisible()){xtc.setBounds(row.removeFromRight(175));row.removeFromRight(5);}else xtc.setBounds({});
            refreshButton.setBounds(row.removeFromRight(75));row.removeFromRight(5);format.setBounds(row);
        }
        else if(xtc.isVisible())xtc.setBounds(area.removeFromTop(32));
        area.removeFromTop(5);row=area.removeFromTop(32);levelLabel.setBounds(row.removeFromLeft(110));level.setBounds(row);
        if(tracking.isVisible()){row=area.removeFromTop(32);if(trackingDistance.isVisible()){trackingDistance.setBounds(row.removeFromRight(180));row.removeFromRight(8);}tracking.setBounds(row);}
        else{tracking.setBounds({});trackingDistance.setBounds({});}
        area.removeFromTop(6);
        if(windowsSound.isVisible()){windowsSound.setBounds(area.removeFromRight(145).withSizeKeepingCentre(145,28));area.removeFromRight(8);}status.setBounds(area);
    }
private:
    juce::TextButton roomTab,targetTab;
    juce::ToggleButton compare,repair,clean;
    juce::ComboBox room,preset,content,strength,phone;
    juce::ToggleButton tail,advanced;
    juce::TextButton omni;
    juce::Slider send;
    std::unique_ptr<juce::FileChooser> chooser;
    int planHeight() const noexcept
    {
        return editPlan?72+(repair.isVisible()?36:0)+(omni.isVisible()?36:0)+(content.isVisible()?70:0)+(send.isVisible()?34:0):0;
    }
    void initPlan()
    {
        auto menu=[this](juce::ComboBox& box,const char* id,std::initializer_list<const char*> labels)
        {
            addChildComponent(box);ui::styleComboBox(box);box.setComponentID(id);
            int n=0;for(auto* item:labels)box.addItem(juce::String::fromUTF8(item),++n);
            box.onChange=[this]{commitPlan();};
        };
        for(auto* tab:{&roomTab,&targetTab})
        {
            addChildComponent(tab);tab->setClickingTogglesState(true);
            tab->setRadioGroupId(7724);tab->onClick=[this]{refresh();};
        }
        roomTab.setButtonText(juce::String::fromUTF8("공간 구성"));
        roomTab.setToggleState(true,juce::dontSendNotification);
        targetTab.setButtonText(juce::String::fromUTF8("목표 BRIR 교정"));
        targetTab.setComponentID("listening.targetTab");
        targetTab.setTooltip(juce::String::fromUTF8("고정 가상 공간용 · 스피커는 다채널 XTC에서 사용합니다. 파일과 로드 전처리는 유지됩니다."));
        menu(phone,"listening.phoneTarget",{"원본 유지","원래 가상 방 교정","결손 저역 대체"});
        phone.setTooltip(juce::String::fromUTF8("원래 가상 방 교정은 원본 공간과 1점 Omni가 필요합니다. 저역 대체는 100 Hz에서 두 귀 도달 차이를 유지합니다."));
        phone.onChange=[this]{compare.setToggleState(false,juce::dontSendNotification);commitPlan();};
        for(auto* button:{&compare,&repair,&clean})
        {
            addChildComponent(button);button->onClick=[this]{commitPlan();};
            button->setColour(juce::ToggleButton::textColourId,ui::textColour());
        }
        compare.setComponentID("listening.targetA");repair.setComponentID("listening.speakerRepair");
        clean.setComponentID("listening.cleanBass");
        compare.setTooltip(juce::String::fromUTF8("A/B 전환 · 로드 전처리와 공간 구성은 유지하고 목표 교정만 우회합니다."));
        repair.setButtonText(juce::String::fromUTF8("목표 BRIR 저역 결함 개선·교체"));
        clean.setButtonText(juce::String::fromUTF8("현재 가능한 최대한 깨끗한 베이스 사용"));
        clean.setTooltip(juce::String::fromUTF8("목표 저역과 XTC를 우회해 실방 저역 출력으로 보냅니다. SUB 또는 저역 지원 출력이 필요하며 Bass Control + ART는 설정된 필터만 적용됩니다."));
        menu(room,"listening.room",{"원본 그대로","원본 방 정돈","HRTF 새 방"});
        menu(preset,"listening.preset",{"A 스튜디오 모니터","B 균형 청취실","C 파필드·잔향 위주"});
        menu(content,"listening.content",{"2ch 음악","멀티채널 음악","영화"});
        menu(strength,"listening.strength",{"A 정면 앵커+측면 확장","적극 포위"});
        for(auto* c:std::initializer_list<juce::Component*>{&tail,&advanced,&omni,&send})addChildComponent(c);
        tail.setButtonText(juce::String::fromUTF8("실측 BRIR 꼬리"));
        tail.onClick=[this]{commitPlan();};
        advanced.setButtonText(juce::String::fromUTF8("고급"));
        advanced.onClick=[this]{refresh();};
        send.setRange(50,100,1);send.setTextValueSuffix(juce::String::fromUTF8("% 포위"));
        send.onValueChange=[this]{if(!send.isMouseButtonDown())commitPlan();};
        send.onDragEnd=[this]{commitPlan();};
        omni.setTooltip(juce::String::fromUTF8("직접음 게이트 적용 · 125 Hz~8 kHz 주파수와 dB 두 열"));
        omni.onClick=[this]
        {
            chooser=std::make_unique<juce::FileChooser>("Omni direct response (Hz, dB)",juce::File{},"*.txt;*.csv");
            chooser->launchAsync(juce::FileBrowserComponent::openMode|juce::FileBrowserComponent::canSelectFiles,
                [safe=juce::Component::SafePointer<ListeningControls>(this)](const auto& fc)
                {
                    if(!safe||!safe->read||!safe->read().editable||!fc.getResult().existsAsFile())return;
                    auto plan=safe->read().plan;
                    std::vector<std::pair<double,double>> rows;
                    for(auto line:juce::StringArray::fromLines(fc.getResult().loadFileAsString()))
                    {
                        std::istringstream in(line.replaceCharacter(',', ' ').toStdString());
                        double hz,db;
                        if(in>>hz>>db)rows.emplace_back(hz,db);
                    }
                    if(!spatial::OmniRoom::measure(plan,rows))
                        safe->localError=juce::String::fromUTF8("125 Hz~8 kHz 옥타브별 직접음 측정값을 확인하세요.");
                    else {safe->localError.clear();safe->editPlan(plan);}
                    if(safe)safe->refresh();
                });
        };
    }
    void commitPlan()
    {
        if(!editPlan||!read||!read().editable)return;
        auto p=read().plan;
        p.phoneTarget=phone.getSelectedId()-1;p.phoneCompareOriginal=compare.getToggleState();
        p.speakerRepair=repair.getToggleState();p.cleanBass=clean.getToggleState();
        if(room.getSelectedId()!=1&&p.phoneTarget==Plan::correctRoom)
        {p.phoneTarget=Plan::keep;p.phoneCompareOriginal=false;}
        p.room=room.getSelectedId()-1;p.preset=preset.getSelectedId()-1;
        p.content=content.getSelectedId()-1;p.immersive=strength.getSelectedId()==2;
        p.measuredTail=tail.getToggleState();p.sendPercent=int(send.getValue());
        if(p.output==Plan::inherited)p.output=read().xtc?Plan::xtcPair:Plan::direct;
        if(p.valid())editPlan(p);
    }
    juce::Label label,levelLabel,status;juce::ComboBox format;juce::TextButton refreshButton,windowsSound;
    juce::ToggleButton xtc,downmix;juce::ComboBox presentation;juce::Slider level;juce::String localError;
    juce::ToggleButton tracking;juce::ComboBox trackingDistance;
    static constexpr int stackedWidth=480;
    bool presentationHeadphones=false;
    int lastPreferredHeight=-1;
};
}
