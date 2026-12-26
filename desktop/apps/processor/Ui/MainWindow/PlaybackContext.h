#pragma once
#include "JuceIncludes.h"
#include "PlatformText.h"
#include "UiTheme.h"
#include "Ui/Routing/PlaybackOutputController.h"
#include "Ui/Routing/PlaybackOutputControls.h"
#include "Ui/Spatial/ListeningControls.h"

namespace xtc::ui
{
inline bool hasSpeakerPosition(const juce::String& position)
{return position.isNotEmpty()&&!position.equalsIgnoreCase("None");}
// Presentation of the existing owners. Reading or laying out this component
// never changes an output bank, requests a device scan, or installs a filter.
class PlaybackContext final : public juce::Component
{
public:
    int preferredContentHeight(int width=0) const
    {const int inner=std::clamp((width>0?width:getWidth())-24,1,maxFormWidth);return 16+22+36+22+34+34+reasonHeight(optionalReason,inner)+reasonHeight(renderReason,inner)
        +(mat21.isVisible()&&inner<550?34:0)
        +(controller.state().selected==PlaybackOutputType::headphones?PlaybackOutputPreferences::preferredHeight(inner)+8:0);}
    explicit PlaybackContext(PlaybackOutputController& owner):controller(owner),headphoneConnections(owner)
    {
        setComponentID("workbench.playbackContext");
        for(auto* label:{&outputHeading,&layoutSummary,&optionalReason,&renderHeading,&renderReason})
        {
            addAndMakeVisible(label);label->setMinimumHorizontalScale(1.f);label->setFont(juce::FontOptions(ui::bodyFontSize));
            label->setJustificationType(juce::Justification::topLeft);label->setColour(juce::Label::textColourId,ui::textColour());
        }
        outputHeading.setText(juce::String::fromUTF8("1  청취 환경"),juce::dontSendNotification);
        renderHeading.setText(juce::String::fromUTF8("2  어떻게 들을까요"),juce::dontSendNotification);
        for(auto* label:{&outputHeading,&renderHeading})label->setFont(juce::FontOptions(ui::bodyFontSize,juce::Font::bold));
        layoutSummary.setComponentID("workbench.context.layoutSummary");optionalReason.setComponentID("workbench.context.optionalReason");
        renderReason.setComponentID("workbench.context.renderReason");
        addAndMakeVisible(rendering);ui::styleComboBox(rendering);rendering.setComponentID("workbench.context.rendering");rendering.setTitle(juce::String::fromUTF8("렌더링 방식"));
        rendering.onChange=[this]
        {
            if(syncing||controller.editsLocked()||!readListening)return;
            const auto s=readListening();if(!s.editable)return;
            const int id=rendering.getSelectedId();
            if(id==1&&!s.headphones&&editConventionalPlayback)editConventionalPlayback();
            else if((id==2||id==3||id==4)&&editListening)editListening(s.stereo,id==3||id==4);
            refresh();if(onChanged)onChanged();
        };
        addAndMakeVisible(downmix);downmix.setComponentID("workbench.context.downmix");
        downmix.setButtonText(juce::String::fromUTF8("다채널·객체 다운믹스"));
        downmix.setTooltip(platformText("켜면 기존 가상 음장에서 채널·객체를 두 귀에 합칩니다. 끄면 이름이 FL/FR인 입력만 사용합니다. Windows 입력 형식은 별도로 선택합니다.",
            "켜면 기존 가상 음장에서 채널을 두 귀에 합칩니다. 끄면 이름이 FL/FR인 입력만 사용합니다."));
        downmix.onClick=[this]
        {
            if(syncing||controller.editsLocked()||!readListening||!downmix.isEnabled())return;
            if(editDownmix)editDownmix(downmix.getToggleState());
            refresh();if(onChanged)onChanged();
        };
        addChildComponent(mat21);mat21.setComponentID("workbench.context.mat21");
        mat21.setButtonText(juce::String::fromUTF8("MAT 2.1 실험 · 7.1.4 + 객체 · 이번 실행만"));
        mat21.setTooltip(juce::String::fromUTF8("SPARC Virtual AVR의 게임 입력만 허용합니다. 최대 20개 객체의 위치는 추정값입니다. 지원하지 않는 신호는 음소거됩니다. 작은 음량에서 시작하세요. Windows 형식과 출력 배정은 바뀌지 않습니다."));
        mat21.onClick=[this]{
            if(syncing||!mat21.isEnabled()||controller.editsLocked()||!readListening)return;
            const auto s=readListening();
            if(s.editable&&s.virtualAvrInput&&editMat21)editMat21(mat21.getToggleState());
            refresh();if(onChanged)onChanged();
        };
        addChildComponent(headphoneConnections);
        headphoneConnections.onSelectionContextChanged=[this]{if(isShowing()){refresh();if(onChanged)onChanged();}};
        refresh();
    }
    std::function<ListeningSelection()> readListening;
    std::function<void(bool)> editSpatialBypass,editStereoXtc,editDownmix,editMat21;
    std::function<void()> editConventionalPlayback;
    std::function<void(bool,bool)> editListening;
    std::function<void()> onChanged;
    bool focusHeadphoneConnections()
    {
        if(controller.state().selected!=PlaybackOutputType::headphones)return false;
        refresh();
        if(auto* control=headphoneConnections.findChildWithID("preferences.headphoneLeft"))
        {
            for(auto* parent=control->getParentComponent();parent;parent=parent->getParentComponent())
                if(auto* viewport=dynamic_cast<juce::Viewport*>(parent))if(auto* viewed=viewport->getViewedComponent())
                {const auto bounds=viewed->getLocalArea(control,control->getLocalBounds());viewport->setViewPosition(viewport->getViewPositionX(),std::max(0,bounds.getY()-16));}
            if(control->isEnabled())control->grabKeyboardFocus();return true;
        }
        return false;
    }
    void refresh()
    {
        const juce::ScopedValueSetter<bool> guard(syncing,true);const auto& s=controller.state();
        const bool editable=!controller.editsLocked();int speakers=0,subs=0,tactile=0;juce::StringArray unassigned;
        const auto positions=controller.layoutPositions();const auto roles=controller.layoutRoles();
        for(size_t i=0;i<roles.size();++i)
        {
            const bool named=hasSpeakerPosition(positions[i]);
            speakers+=roles[i]==OutputRole::speaker&&named;subs+=roles[i]==OutputRole::lfe;tactile+=roles[i]==OutputRole::tr;
            if(roles[i]==OutputRole::speaker&&!named)unassigned.add(juce::String((int)i+1));
        }
        layoutSummary.setText(juce::String::fromUTF8("저장된 공유 배정: 스피커 ")+juce::String(speakers)+" / SUB "+juce::String(subs)+" / TR "+juce::String(tactile),juce::dontSendNotification);
        headphoneConnections.setVisible(s.selected==PlaybackOutputType::headphones);
        if(headphoneConnections.isVisible())headphoneConnections.refresh();
        optionalReason.setText(!editable?juce::String::fromUTF8("진행 중인 작업이 출력을 잠갔습니다. 완료 후 변경하세요."):
            !unassigned.isEmpty()?juce::String::fromUTF8("위치 미지정 스피커: 출력 ")+unassigned.joinIntoString(", ")+juce::String::fromUTF8(". 아래에서 사용할 출력에 FL·FR 등 위치를 배정하고 나머지는 미사용으로 지정한 뒤 배치를 적용하세요."):
            juce::String::fromUTF8("아래에서 출력 개수와 장치 배정을 함께 편집하고 배치를 적용하세요. SUB·TR은 적용한 개수로 사용 여부가 결정됩니다."),juce::dontSendNotification);
        optionalReason.setTooltip(optionalReason.getText());optionalReason.setDescription(optionalReason.getText());optionalReason.setVisible(!editable||!unassigned.isEmpty());
        rendering.clear(juce::dontSendNotification);
        if(readListening)
        {
            const auto listening=readListening();
            mat21.setVisible(listening.virtualAvrInput&&bool(editMat21));
            mat21.setToggleState(listening.mat21Test,juce::dontSendNotification);
            mat21.setEnabled(editable&&listening.editable);
            const bool invalidHeadphoneBed=listening.headphones&&listening.bedDirect;
            const bool speakerBed=listening.bedDirect&&!listening.headphones;
            renderReason.setVisible(invalidHeadphoneBed||!editable||!listening.editable);
            if(!listening.headphones)rendering.addItem(juce::String::fromUTF8("일반 스피커 · BED·객체 / 룸 보정"),1);
            rendering.addItem(listening.headphones?juce::String::fromUTF8("헤드폰 · XTC 없음"):juce::String::fromUTF8("공간 처리 · 스피커 / XTC 없음"),2);
            rendering.addItem(listening.headphones?juce::String::fromUTF8("헤드폰 · 가상 스피커 XTC"):juce::String::fromUTF8("스피커 XTC"),listening.headphones?3:4);
            rendering.setTextWhenNothingSelected(juce::String::fromUTF8("재생 방식을 선택하세요"));
            rendering.setSelectedId(invalidHeadphoneBed?0:!listening.headphones&&(speakerBed||listening.spatialBypassed)?1:(listening.xtc||listening.stereoXtc)?(listening.headphones?3:4):2,juce::dontSendNotification);
            rendering.setEnabled(editable&&listening.editable);
            const bool earDownmixAvailable=!listening.spatialBypassed&&!listening.bedDirect&&(listening.headphones||listening.xtc||listening.stereoXtc);
            const bool earDownmix=earDownmixAvailable&&!listening.stereo;
            downmix.setButtonText(juce::String::fromUTF8(earDownmixAvailable&&!earDownmix?
                "다채널·객체 다운믹스 끔 · FL/FR만":"다채널·객체 다운믹스"));
            if(downmix.isEnabled())downmix.setToggleState(earDownmix,juce::dontSendNotification);else downmix.getToggleStateValue()=earDownmix;
            downmix.setEnabled(editable&&listening.editable&&earDownmixAvailable);
            renderReason.setText(invalidHeadphoneBed?juce::String::fromUTF8("저장된 헤드폰 + 일반 스피커 설정은 유효하지 않습니다. 헤드폰 재생 방식을 선택하세요."):
                !editable||!listening.editable?juce::String::fromUTF8("현재 작업이 재생 방식 변경을 잠갔습니다. 작업이 끝나면 변경할 수 있습니다."):
                speakerBed?juce::String::fromUTF8("BED 채널과 객체를 실제 스피커 배치로 렌더링한 뒤 저역 배분·룸 보정을 적용합니다. 가상 공간은 추가하지 않습니다."):
                !listening.headphones&&!listening.xtc&&!listening.stereoXtc?juce::String::fromUTF8("채널과 객체를 실제 스피커 방향·배치로 렌더링합니다. 두 귀 신호로 합치지 않습니다."):
                listening.stereo?juce::String::fromUTF8("이름이 FL/FR인 입력만 사용합니다. 다른 채널과 객체는 두 귀 신호에 합치지 않습니다."):
                juce::String::fromUTF8("기존 가상 음장으로 채널과 객체를 두 귀 신호에 합칩니다."),juce::dontSendNotification);
        }
        else{rendering.setEnabled(false);downmix.setEnabled(false);renderReason.setVisible(true);renderReason.setText(juce::String::fromUTF8("렌더러 연결 상태를 읽을 수 없어 현재 설정을 유지합니다."),juce::dontSendNotification);}
        if(!readListening)mat21.setVisible(false);
        rendering.setTooltip(renderReason.getText());
        resized();
    }
    void resized() override
    {
        auto area=getLocalBounds().reduced(12,8);
        area.setWidth(std::min(area.getWidth(),maxFormWidth));
        outputHeading.setBounds(area.removeFromTop(22));
        layoutSummary.setBounds(area.removeFromTop(36));
        optionalReason.setBounds(optionalReason.isVisible()?area.removeFromTop(reasonHeight(optionalReason,area.getWidth())):juce::Rectangle<int>{});
        if(headphoneConnections.isVisible())
        {headphoneConnections.setBounds(area.removeFromTop(PlaybackOutputPreferences::preferredHeight(area.getWidth())));area.removeFromTop(8);}
        else headphoneConnections.setBounds({});
        renderHeading.setBounds(area.removeFromTop(22));rendering.setBounds(area.removeFromTop(34));
        auto row=area.removeFromTop(34);
        if(mat21.isVisible()){
            if(row.getWidth()<550)mat21.setBounds(area.removeFromTop(34));
            else mat21.setBounds(row.removeFromRight(286));
        }else mat21.setBounds({});
        downmix.setBounds(row);
        renderReason.setBounds(renderReason.isVisible()?area.removeFromTop(reasonHeight(renderReason,area.getWidth())):juce::Rectangle<int>{});
    }
    void paint(juce::Graphics& g) override{g.fillAll(ui::cardColour());g.setColour(ui::borderColour());g.drawRect(getLocalBounds());}
private:
    static constexpr int maxFormWidth = 860;
    friend struct WorkbenchTestAccess;
    static int reasonHeight(const juce::Label& label,int width)
    {return label.isVisible()?std::max(34,(int)std::ceil(ui::calculateTextHeight(label.getText(),(float)std::max(1,width-4),label.getFont(),ui::textColour()))+8):0;}
    PlaybackOutputController& controller;bool syncing=false;
    PlaybackOutputPreferences headphoneConnections;
    juce::Label outputHeading,layoutSummary,optionalReason,renderHeading,renderReason;
    juce::ComboBox rendering;juce::ToggleButton downmix,mat21;
};
}
