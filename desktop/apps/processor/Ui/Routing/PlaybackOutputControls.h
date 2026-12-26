#pragma once
#include "OutputMatrixPage.h"
#include "UiTheme.h"
#include "Ui/Workflow/OutputReviewComponent.h"
#include <cmath>

namespace xtc
{
class PlaybackOutputControls final:public juce::Component,private juce::ChangeListener
{
public:
    explicit PlaybackOutputControls(PlaybackOutputController& c):controller(c)
    {
        setComponentID("playback.outputs");ui::styleComboBox(type);type.addItem(juce::String::fromUTF8("스피커"),1);type.addItem(juce::String::fromUTF8("헤드폰"),2);
        type.setComponentID("playback.outputType");type.onChange=[this]{if(!syncing&&!canonicalNavigation){controller.select((PlaybackOutputType)(type.getSelectedId()-1));refresh();}};
        assignmentHint.setComponentID("playback.optionalOutputHint");assignmentHint.setJustificationType(juce::Justification::topLeft);
        assignmentHint.setColour(juce::Label::textColourId,ui::textColour());
        assignmentHint.setMinimumHorizontalScale(1.f);assignmentHint.setFont(juce::FontOptions(15.f));
        assignOutputs.setButtonText(juce::String::fromUTF8("출력 채널..."));assignOutputs.setComponentID("playback.assignOptionalOutputs");
        ui::styleSecondaryButton(assignOutputs);assignOutputs.onClick=[this]{if(!canonicalNavigation&&onOutputAssignments)onOutputAssignments();};
        addAndMakeVisible(assignmentHint);addAndMakeVisible(assignOutputs);
        const juce::String names[]={juce::String::fromUTF8("Master 전체 음량"),juce::String::fromUTF8("헤드폰 음량"),juce::String::fromUTF8("TR 전체 음량"),juce::String::fromUTF8("선택 TR 음량")};
        for(int i=0;i<4;++i)
        {
            labels[(size_t)i].setText(names[i],juce::dontSendNotification);auto& slider=levels[(size_t)i];slider.setRange(-100,0,.1);slider.setTextValueSuffix(" dB");
            slider.setSliderStyle(juce::Slider::LinearHorizontal);slider.setTextBoxStyle(juce::Slider::TextBoxRight,false,88,28);ui::styleSliderTextBox(slider);
            slider.setComponentID("playback.level."+juce::String(i));slider.onValueChange=[this,i]{if(!syncing&&!canonicalNavigation)controller.setLevel(i,levels[(size_t)i].getValue(),trOutput.getSelectedId()-1);};
            slider.setTooltip(juce::String::fromUTF8("보정된 출력 레벨(0 dB)에 대한 청취 감쇠량입니다. 보정 게인과 필터는 실내 보정에서 변경하세요."));
            addAndMakeVisible(labels[(size_t)i]);addAndMakeVisible(slider);
        }
        levels[0].setTooltip(juce::String::fromUTF8("SUB와 TR를 포함한 전체 출력 음량입니다. 최댓값 0 dB는 원래 게인이므로 입력 여유를 처리 경로에 맞게 설정하세요."));
        levels[2].setTooltip(juce::String::fromUTF8("개별 밸런스와 보정을 유지하면서 모든 TR 레벨을 함께 조절합니다."));
        ui::styleComboBox(trOutput);trOutput.onChange=[this]{refresh();};trOutput.setComponentID("playback.trLevelOutput");
        setup.setComponentID("playback.connectionSetup");correction.setButtonText(juce::String::fromUTF8("출력 보정..."));headphone.setButtonText(juce::String::fromUTF8("헤드폰 EQ..."));
        review.setButtonText(juce::String::fromUTF8("재생 전 최종 확인..."));review.setComponentID("playback.confirmOutput");review.setTooltip(juce::String::fromUTF8("이 출력의 장치·채널과 보정을 확인합니다. 의도적으로 보정을 사용하지 않는 선택도 가능합니다. 지정된 필터가 유효하지 않으면 재생은 계속 차단됩니다."));
        review.onClick={};
        addChildComponent(reviewPanel);
        reviewPanel.onPreferredHeightChanged=[this]{resized();if(inlineReviewHost){if(onInlineReviewHeightChanged)onInlineReviewHeightChanged();}else if(onPreferredHeightChanged)onPreferredHeightChanged();};
        reviewPanel.onClose=[this]{if(canonicalNavigation||inlineReviewHost)return;reviewExpanded=false;reviewPanel.setVisible(false);if(onPreferredHeightChanged)onPreferredHeightChanged();resized();};
        reviewPanel.onConfirm={};
        setup.onClick=[this]
        {
            if(canonicalNavigation)return;
            // Resolve the selected bank at click time, including while held.
            // Navigation never approves connections or changes the output type.
            if(controller.state().selected==PlaybackOutputType::headphones)
            {if(onHeadphoneConnections)onHeadphoneConnections();else if(controller.onPreferences)controller.onPreferences();}
            else if(onOutputAssignments)onOutputAssignments();
        };
        correction.onClick=[this]{if(!canonicalNavigation&&controller.onCorrection)controller.onCorrection();};headphone.onClick=[this]{if(!canonicalNavigation&&controller.onHeadphone)controller.onHeadphone();};
        for(auto* b:{&setup,&correction,&headphone,&review})ui::styleSecondaryButton(*b);
        matrixImport.setButtonText(juce::String::fromUTF8("물리 출력 MIMO 설계..."));ui::styleSecondaryButton(matrixImport);matrixImport.setComponentID("playback.matrixImport");
        matrixRemove.setButtonText(juce::String::fromUTF8("MIMO 연결 해제"));ui::styleSecondaryButton(matrixRemove);matrixRemove.setComponentID("playback.matrixRemove");matrixRemove.setTooltip(juce::String::fromUTF8("MIMO 필터 지정을 해제하고 출력별 보정을 복원합니다. 원본 파일은 유지됩니다."));matrixRemove.onClick=[this]{controller.removeMatrixCorrection();};
        matrixEnabled.setButtonText(juce::String::fromUTF8("물리 출력 MIMO 사용"));matrixEnabled.setComponentID("playback.matrixEnabled");
        matrixEnabled.setTooltip(juce::String::fromUTF8("오프라인 검증을 통과한 다입력·다출력 FIR 보정 필터입니다. 입력을 섞는 믹싱 계수 편집과 별개입니다. 실제 측정 검증이 더 필요합니다. 지정된 행이 모노 EQ/FIR를 대체하며 DirectEQ는 한 번 포함됩니다. 다른 출력은 공통 지연에 맞춘 모노 보정을 유지합니다. 최종 출력 보호도 유지됩니다."));
        matrixImport.onClick=[this]{if(!canonicalNavigation)controller.showMimoDesigner();};matrixEnabled.onClick=[this]{if(!syncing)controller.enableMatrixCorrection(matrixEnabled.getToggleState());};
        matrixInfo.setJustificationType(juce::Justification::centredLeft);
        status.setFont(juce::FontOptions(15.f));status.setJustificationType(juce::Justification::topLeft);
        for(auto* child:std::initializer_list<juce::Component*>{&type,&status,&setup,&correction,&headphone,&review,&trOutput,&matrixImport,&matrixRemove,&matrixEnabled,&matrixInfo})addAndMakeVisible(*child);
        controller.addChangeListener(this);ui::applyThemeRecursively(*this);refresh();
    }
    ~PlaybackOutputControls() override{controller.removeChangeListener(this);}
    std::function<void()> onPreferredHeightChanged;
    std::function<void()> onOutputAssignments;
    std::function<void()> onHeadphoneConnections;
    void setCanonicalNavigation(bool value){canonicalNavigation=value;reviewExpanded=false;reviewPanel.setVisible(inlineReviewHost!=nullptr);reviewPanel.setInlinePresentation(value||inlineReviewHost!=nullptr);refresh();}
    OutputReviewComponent& mountInlineReview(juce::Component& parent,std::function<void()> onHeightChanged)
    {
        inlineReviewHost=&parent;onInlineReviewHeightChanged=std::move(onHeightChanged);reviewExpanded=true;
        parent.addAndMakeVisible(reviewPanel);reviewPanel.setInlinePresentation(true);
        for(auto* component:std::initializer_list<juce::Component*>{&matrixEnabled,&matrixRemove,&matrixInfo})reviewPanel.addChildComponent(component);
        reviewPanel.setMatrixControls(&matrixEnabled,&matrixRemove,&matrixInfo);refresh();return reviewPanel;
    }
    void releaseInlineReview()
    {inlineReviewHost=nullptr;onInlineReviewHeightChanged={};reviewPanel.setMatrixControls(nullptr,nullptr,nullptr);
     for(auto* component:std::initializer_list<juce::Component*>{&matrixEnabled,&matrixRemove,&matrixInfo})addChildComponent(component);
     addChildComponent(reviewPanel);reviewPanel.setInlinePresentation(canonicalNavigation);reviewPanel.setVisible(reviewExpanded);resized();}
    std::function<juce::String()> readInstalledReview,readReviewIdentity;
    int getPreferredHeight(int width=0) const
    {
        const int panelWidth=width>0?width:getWidth();
        if(canonicalNavigation)return inlineReviewHost?0:reviewPanel.getPreferredHeight(panelWidth)+(matrixEnabled.isVisible()?78:0);
        int rows=0;for(const auto& label:labels)if(label.isVisible())++rows;
        return 34+(assignmentHint.isVisible()?50:0)+6+44+rows*36+6+38+(matrixImport.isVisible()?6+38+34:0)+(reviewExpanded?reviewPanel.getPreferredHeight(panelWidth)+8:0);
    }
    void paint(juce::Graphics& g) override{g.fillAll(ui::cardColour());}
    void refresh()
    {
        const int oldHeight=getPreferredHeight();
        const juce::ScopedValueSetter<bool> guard(syncing,true);const auto& s=controller.state();const auto& b=s.active();
        type.setVisible(true);setup.setVisible(true);correction.setVisible(true);status.setVisible(true);review.setVisible(false);
        labels[0].setVisible(true);levels[0].setVisible(true);
        const bool editable=!controller.editsLocked();type.setEnabled(editable);review.setEnabled(editable);
        type.setSelectedId((int)s.selected+1,juce::dontSendNotification);
        bool hasSub=false,hasTr=false;juce::String signature;for(int i=0;i<(int)s.layout.outputChannels.size();++i)
        {const auto role=s.layout.outputChannels[(size_t)i].role;hasSub|=role==OutputRole::lfe;hasTr|=role==OutputRole::tr;if(role==OutputRole::tr)signature+=juce::String(i)+",";}
        const bool savedExclusion=(hasSub&&!b.includeSubs)||(hasTr&&!b.includeTr);
        assignmentHint.setText(juce::String::fromUTF8("SUB·TR은 현재 선택한 출력에서 적용한 개수만 사용합니다. 다른 대상의 배정은 사용을 켜지 않습니다. 0개도 정상 설정입니다."),juce::dontSendNotification);
        assignmentHint.setTooltip(assignmentHint.getText());assignmentHint.setVisible(savedExclusion);
        assignOutputs.setVisible(savedExclusion);assignOutputs.setEnabled(editable);
        if(signature!=trSignature){const int old=trOutput.getSelectedId();trSignature=signature;trOutput.clear(juce::dontSendNotification);
            for(int i=0;i<(int)s.layout.outputChannels.size();++i)if(s.layout.outputChannels[(size_t)i].role==OutputRole::tr)trOutput.addItem(juce::String::fromUTF8("TR / 출력 ")+juce::String(i+1),i+1);
            trOutput.setSelectedId(trOutput.indexOfItemId(old)>=0?old:trOutput.getNumItems()?trOutput.getItemId(0):0,juce::dontSendNotification);}
        levels[0].setValue(s.systemDb,juce::dontSendNotification);levels[1].setValue(b.headphoneDb,juce::dontSendNotification);levels[2].setValue(b.trGroupDb,juce::dontSendNotification);
        levels[0].setEnabled(editable);levels[1].setEnabled(editable);
        const int out=trOutput.getSelectedId()-1;const bool supportedTr=juce::isPositiveAndBelow(out,(int)b.trDb.size());
        levels[3].setValue(supportedTr?b.trDb[(size_t)out]:0,juce::dontSendNotification);
        const bool phones=s.selected==PlaybackOutputType::headphones;
        setup.setButtonText(phones?juce::String::fromUTF8("헤드폰 L/R..."):juce::String::fromUTF8("스피커 채널..."));
        setup.setTooltip(phones?juce::String::fromUTF8("환경 설정에서 헤드폰 좌우 장치 출력을 고르세요. 활성 SUB/TR와 겹치지 않으면 스피커 채널을 재사용할 수 있습니다."):juce::String::fromUTF8("재생 환경·출력 배정에서 FL·FR 등 스피커 역할을 장치의 출력 채널에 연결하세요."));
        matrixImport.setVisible(!phones);matrixEnabled.setVisible(!phones);matrixInfo.setVisible(!phones);
        matrixRemove.setVisible(!phones);matrixRemove.setEnabled(editable&&b.mimoFile.isNotEmpty());
        matrixImport.setEnabled(editable);matrixEnabled.setEnabled(editable&&b.mimoFile.isNotEmpty());matrixEnabled.setToggleState(b.mimoEnabled,juce::dontSendNotification);
        matrixInfo.setText(outputMatrixSummary(b),juce::dontSendNotification);
        matrixInfo.setTooltip(matrixInfo.getText());
        headphone.setVisible(phones);labels[1].setVisible(phones);levels[1].setVisible(phones);
        // Saved exclusions remain visible until an explicit layout commit;
        // keep stored levels and their labels readable at full text contrast.
        for(int i=2;i<4;++i){labels[(size_t)i].setVisible(hasTr);levels[(size_t)i].setVisible(hasTr);levels[(size_t)i].setEnabled(editable&&b.includeTr);}
        trOutput.setEnabled(editable&&b.includeTr);
        levels[3].setEnabled(editable&&b.includeTr&&supportedTr);
        const juce::String trUnavailable=!editable?juce::String::fromUTF8("측정 또는 프로젝트 작업 중에는 TR 청취 조절이 잠깁니다.")
            :!b.includeTr?juce::String::fromUTF8("TR 제외됨: ")+playbackOutputName(s.selected)+juce::String::fromUTF8(". 출력 개수와 배정을 검토한 뒤 배치를 적용하세요."):juce::String();
        levels[2].setTooltip(trUnavailable.isNotEmpty()?trUnavailable:juce::String::fromUTF8("개별 밸런스와 보정을 유지하면서 모든 TR 레벨을 함께 조절합니다."));
        trOutput.setTooltip(trUnavailable.isNotEmpty()?trUnavailable:juce::String::fromUTF8("청취 레벨을 조절할 TR 출력을 선택하세요."));
        levels[3].setTooltip(!supportedTr?juce::String::fromUTF8("이 출력은 32채널 재생 프로필 범위 밖입니다. 저장된 보정은 실내 보정에서 유지됩니다.")
            :trUnavailable.isNotEmpty()?trUnavailable:juce::String::fromUTF8("이 TR 출력의 청취 감쇠량입니다. 세부 처리는 실내 보정에 있습니다."));
        labels[2].setTooltip(levels[2].getTooltip());labels[3].setTooltip(levels[3].getTooltip());
        trOutput.setVisible(hasTr);status.setText(!editable?juce::String::fromUTF8("측정 또는 프로젝트 작업 중에는 출력 선택과 청취 레벨이 잠깁니다."):controller.status().isNotEmpty()?controller.status():playbackOutputName(s.selected)+juce::String::fromUTF8(" 선택됨. 출력 개수와 배정을 적용한 뒤 아래에서 재생을 확인하세요."),juce::dontSendNotification);
        if(reviewExpanded){reviewedIdentity=reviewIdentity();reviewPanel.setSnapshot(reviewedIdentity,reviewPresentation(),editable);}
        if(canonicalNavigation)
        {
            type.setVisible(false);trOutput.setVisible(false);assignOutputs.setVisible(false);
            setup.setVisible(false);correction.setVisible(false);headphone.setVisible(false);matrixImport.setVisible(false);
            for(size_t i=0;i<levels.size();++i){levels[i].setVisible(false);labels[i].setVisible(false);}
            status.setVisible(false);assignmentHint.setVisible(false);review.setVisible(false);
            if(!inlineReviewHost)reviewPanel.setVisible(reviewExpanded);
        }
        resized();if(oldHeight!=getPreferredHeight()&&onPreferredHeightChanged)onPreferredHeightChanged();
    }
    void showReview(){if(!reviewExpanded&&review.onClick)review.onClick();}
    void resized() override
    {
        if(canonicalNavigation)
        {
            if(!inlineReviewHost)
            {auto area=getLocalBounds();reviewPanel.setBounds(area.removeFromTop(reviewPanel.getPreferredHeight(getWidth())));
             if(matrixEnabled.isVisible()){area.removeFromTop(8);auto row=area.removeFromTop(36);matrixRemove.setBounds(row.removeFromRight(160));matrixEnabled.setBounds(row);matrixInfo.setBounds(area.removeFromTop(34));}}
            return;
        }
        auto a=getLocalBounds();auto row=a.removeFromTop(34);type.setBounds(row.removeFromLeft(180));
        if(assignmentHint.isVisible()){a.removeFromTop(6);row=a.removeFromTop(44);assignOutputs.setBounds(row.removeFromRight(180).withSizeKeepingCentre(180,38));row.removeFromRight(8);assignmentHint.setBounds(row);}
        else{assignmentHint.setBounds({});assignOutputs.setBounds({});}
        a.removeFromTop(6);status.setBounds(a.removeFromTop(44));
        for(int i=0;i<4;++i){if(!labels[(size_t)i].isVisible()){labels[(size_t)i].setBounds({});levels[(size_t)i].setBounds({});continue;}row=a.removeFromTop(36);labels[(size_t)i].setBounds(row.removeFromLeft(154));if(i==3){trOutput.setBounds(row.removeFromLeft(std::min(180,row.getWidth()/2)));row.removeFromLeft(8);}levels[(size_t)i].setBounds(row);}
        a.removeFromTop(6);row=a.removeFromTop(38);const int count=headphone.isVisible()?3:2;
        const int budget=juce::jmax(0,row.getWidth()-8*(count-1)),width=budget/count;
        const std::array<juce::TextButton*,4> actions{&setup,&correction,&review,&headphone};
        std::array<int,4> minimum{};int totalMinimum=0;bool equalFits=true;
        for(size_t i=0;i<actions.size();++i)if(actions[i]->isVisible())
        {
            const auto font=actions[i]->getLookAndFeel().getTextButtonFont(*actions[i],38);
            // Match SparcLookAndFeel's 8px text inset for buttons at least40px wide.
            minimum[i]=juce::jmax(40,(int)std::ceil(juce::GlyphArrangement::getStringWidth(font,actions[i]->getButtonText()))+16);
            totalMinimum+=minimum[i];equalFits=equalFits&&minimum[i]<=width;
        }
        const bool redistribute=!equalFits&&totalMinimum<=budget;
        const int extra=redistribute?(budget-totalMinimum)/count:0;int remainder=redistribute?(budget-totalMinimum)%count:0;
        for(size_t i=0;i<actions.size();++i)if(actions[i]->isVisible())
        {
            const int allocated=redistribute?minimum[i]+extra+(remainder>0?1:0):width;
            if(remainder>0)--remainder;
            actions[i]->setBounds(row.removeFromLeft(allocated));row.removeFromLeft(8);
        }
        else actions[i]->setBounds({});
        if(reviewExpanded){a.removeFromTop(8);reviewPanel.setBounds(a.removeFromTop(reviewPanel.getPreferredHeight(a.getWidth())));}
        if(matrixImport.isVisible()){a.removeFromTop(6);row=a.removeFromTop(38);matrixRemove.setBounds(row.removeFromRight(140));row.removeFromRight(8);matrixImport.setBounds(row.removeFromRight(170));matrixEnabled.setBounds(row);matrixInfo.setBounds(a.removeFromTop(34));}
    }
private:
    juce::String reviewIdentity() const
    {
        juce::String id=juce::String((juce::int64)controller.revision())+"/"+juce::String(reviewEpoch)+"/"+controller.status()+"/"+juce::String((int)controller.editsLocked());
        for(const auto& label:controller.outputLabels())id+="|"+label;
        if(readReviewIdentity)id+="|"+readReviewIdentity();
        return id;
    }
    OutputReviewPresentation reviewPresentation() const
    {
        const auto& s=controller.state();const auto& bank=s.active();const auto labels=controller.outputLabels();
        OutputReviewPresentation p;
        p.overview=juce::String::fromUTF8("선택한 출력: ")+playbackOutputName(s.selected)+juce::String::fromUTF8("\n포함 여부: SUB ")+(bank.includeSubs?juce::String::fromUTF8("포함"):juce::String::fromUTF8("제외"))+" / TR "+(bank.includeTr?juce::String::fromUTF8("포함"):juce::String::fromUTF8("제외"));
        if(s.selected==PlaybackOutputType::headphones)
        {
            const auto channel=[](int index){return index>=0?juce::String::fromUTF8("출력 ")+juce::String(index+1):juce::String(juce::String::fromUTF8("미배정"));};
            p.overview+=juce::String::fromUTF8("\n연결: L ")+channel(controller.headphoneOutput(false))+" / R "+channel(controller.headphoneOutput(true));
        }
        else
        {
            int speakers=0,subs=0,tactile=0;
            for(const auto& output:s.layout.outputChannels)
            {speakers+=output.role==OutputRole::speaker;subs+=output.role==OutputRole::lfe&&bank.includeSubs;tactile+=output.role==OutputRole::tr&&bank.includeTr;}
            p.overview+=juce::String::fromUTF8("\n선택한 역할: ")+juce::String(speakers)+juce::String::fromUTF8(" 스피커 / ")+juce::String(subs)+" SUB / "+juce::String(tactile)+" TR";
        }
        p.overview+=" ("+juce::String((int)labels.size())+juce::String::fromUTF8("개 장치 출력 사용 가능 · 전체 이름은 상세 보기).");
        p.overview+=juce::String::fromUTF8("\n상태: ")+(controller.editsLocked()?juce::String(juce::String::fromUTF8("측정 또는 프로젝트 작업으로 잠겨 있습니다.")):
            controller.status().isNotEmpty()?controller.status():juce::String(juce::String::fromUTF8("보고된 현재 출력 상태가 없습니다.")));
        p.overview+=juce::String::fromUTF8("\n처리 적용 여부: 이 요약으로는 확인되지 않습니다. 상세 보고서를 확인하세요.");
        int fir=0,eq=0;for(const auto& output:bank.routing.outputChannels)
        {fir+=output.convolution.mode!=InputConvolutionMode::off;eq+=std::any_of(output.dsp.peqBands.begin(),output.dsp.peqBands.end(),[](const auto& band){return band.enabled;});}
        p.storedCorrection=juce::String::fromUTF8("저장된 보정 설정 · 현재 적용 여부와 별도\nFIR: ")+juce::String(fir)+juce::String::fromUTF8(" / EQ: ")+juce::String(eq)+juce::String::fromUTF8(" / MIMO 필터 ")+
            (bank.mimoFile.isEmpty()?juce::String::fromUTF8("미배정"):bank.mimoEnabled?juce::String::fromUTF8("설정에서 켜짐"):juce::String::fromUTF8("설정에서 꺼짐"))+juce::String::fromUTF8(".\n비활성 출력도 포함합니다. 의도적으로 보정을 사용하지 않아도 됩니다.");
        p.details=reviewText();return p;
    }
    juce::String reviewText() const
    {
        const auto& s=controller.state();const auto& bank=s.active();const auto hardwareLabels=controller.outputLabels();
        juce::String text=playbackOutputName(s.selected)+"\nSUB: "+(bank.includeSubs?juce::String::fromUTF8("포함"):juce::String::fromUTF8("제외"))+" / TR: "+(bank.includeTr?juce::String::fromUTF8("포함"):juce::String::fromUTF8("제외"))+juce::String::fromUTF8("\n\n연결 (장치 출력 이름):\n");
        const auto rows=controller.outputOrder().source;
        for(size_t i=0;i<rows.size();++i)
        {
            if(rows[i]<0)continue;
            const auto& output=s.layout.outputChannels[(size_t)rows[i]];
            const bool hp=s.selected==PlaybackOutputType::headphones&&(rows[i]==bank.headphoneLeft||rows[i]==bank.headphoneRight);
            const bool active=hp||(output.role==OutputRole::speaker&&s.selected==PlaybackOutputType::speakers)||(output.role==OutputRole::lfe&&bank.includeSubs)||(output.role==OutputRole::tr&&bank.includeTr);
            if(!active)continue;
            text+=juce::String::fromUTF8("출력 ")+juce::String((int)i+1)+": "+(i<hardwareLabels.size()?hardwareLabels[i]:juce::String::fromUTF8("사용 불가"))+" / "+(hp?(rows[i]==bank.headphoneLeft?juce::String::fromUTF8("헤드폰 L"):juce::String::fromUTF8("헤드폰 R")):output.role==OutputRole::lfe?"SUB":output.role==OutputRole::tr?"TR":output.speakerPosition)+"\n";
        }
        text+=juce::String::fromUTF8("\n보고된 처리 상태 (저장 설정으로 추정하지 않음):\n");
        text+=readInstalledReview?readInstalledReview():juce::String(juce::String::fromUTF8("여기서는 처리 적용 여부를 알 수 없습니다. 청취 처리 설정에서 확인하세요."));
        text+="\n";
        text+=juce::String::fromUTF8("\n보정: ")+juce::String(bank.mimoEnabled?juce::String::fromUTF8("물리 출력 MIMO 필터 켜짐"):juce::String::fromUTF8("출력별 EQ / FIR 설정"))+"\n";
        int fir=0,eq=0;for(const auto& output:bank.routing.outputChannels){if(output.convolution.mode!=InputConvolutionMode::off)++fir;if(std::any_of(output.dsp.peqBands.begin(),output.dsp.peqBands.end(),[](const auto& band){return band.enabled;}))++eq;}
        if(bank.mimoEnabled)text+=juce::String::fromUTF8("MIMO 필터의 지정 출력은 저장된 개별 EQ/FIR를 대체합니다. 다른 출력은 각자의 보정을 유지합니다.\n");
        text+=juce::String::fromUTF8("저장된 출력 FIR: ")+juce::String(fir)+juce::String::fromUTF8(" / 출력 EQ: ")+juce::String(eq)+juce::String::fromUTF8(". 비활성 출력에도 필터가 남아 있을 수 있습니다.\n");
        if(s.selected==PlaybackOutputType::headphones)text+=juce::String::fromUTF8("헤드폰 EQ 화면에서 현재 프리셋을 별도로 확인하세요.\n");
        text+=juce::String::fromUTF8("의도적으로 보정을 사용하지 않아도 됩니다. 이 확인은 잘못된 필터, 사용 불가 연결, SUB/TR 중복을 우회하지 않습니다.\n\n현재 출력 상태: ")+controller.status();
        return text;
    }
    OutputReviewComponent reviewPanel;bool reviewExpanded=false;int reviewEpoch=0;juce::String reviewedIdentity;
    juce::Component::SafePointer<juce::Component> inlineReviewHost;std::function<void()> onInlineReviewHeightChanged;
    void changeListenerCallback(juce::ChangeBroadcaster*) override{if(isShowing())refresh();}
    void visibilityChanged() override{if(isShowing())refresh();}
    PlaybackOutputController& controller;bool syncing=false,canonicalNavigation=false;juce::String trSignature;
    juce::ComboBox type,trOutput;juce::Label status;
    juce::Label assignmentHint;juce::TextButton assignOutputs;
    std::array<juce::Label,4> labels;std::array<juce::Slider,4> levels;
    juce::TextButton setup,correction,headphone,review;
    juce::TextButton matrixImport,matrixRemove;juce::ToggleButton matrixEnabled;juce::Label matrixInfo;
};

class PlaybackOutputPreferences final:public juce::Component,private juce::ChangeListener,private juce::AsyncUpdater
{
public:
    explicit PlaybackOutputPreferences(PlaybackOutputController& c):controller(c)
    {
        setComponentID("preferences.playbackOutputs");title.setText(juce::String::fromUTF8("헤드폰 물리 출력"),juce::dontSendNotification);title.setFont(juce::FontOptions(21.f,juce::Font::bold));
        const auto help=juce::String::fromUTF8("선택한 헤드폰의 왼쪽·오른쪽 장치 출력을 연결합니다. 스피커의 물리 채널은 재사용할 수 있지만 사용할 SUB/TR과 겹칠 수 없습니다. 공유 SUB/TR 개수와 배정은 아래에서 편집 후 적용하세요.");
        setDescription(help);
        for(auto* combo:{&left,&right})ui::styleComboBox(*combo);
        left.setTitle(juce::String::fromUTF8("헤드폰 왼쪽 물리 출력"));right.setTitle(juce::String::fromUTF8("헤드폰 오른쪽 물리 출력"));
        for(auto* combo:{&left,&right}){combo->setTooltip(help);combo->setDescription(help);}
        left.setTextWhenNothingSelected(juce::String::fromUTF8("헤드폰 왼쪽: 장치·채널 선택"));right.setTextWhenNothingSelected(juce::String::fromUTF8("헤드폰 오른쪽: 장치·채널 선택"));
        left.setComponentID("preferences.headphoneLeft");right.setComponentID("preferences.headphoneRight");
        left.onChange=right.onChange=[this]
        {if(syncing)return;if(!isHeadphoneSelected()||controller.editsLocked()){refresh();return;}draftDropped=false;pairDirty=left.getSelectedId()-1!=baselineLeft||right.getSelectedId()-1!=baselineRight;refresh();};
        apply.setComponentID("preferences.headphoneApply");apply.setButtonText(juce::String::fromUTF8("헤드폰 출력 적용"));ui::stylePrimaryButton(apply);
        pairStatus.setComponentID("preferences.headphoneStatus");pairStatus.setColour(juce::Label::textColourId,ui::textColour());pairStatus.setMinimumHorizontalScale(1.f);pairStatus.setJustificationType(juce::Justification::topLeft);
        apply.onClick=[this]
        {
            refresh();if(!apply.isEnabled())return;
            if(controller.configureHeadphoneChannels(left.getSelectedId()-1,right.getSelectedId()-1)){pairDirty=draftDropped=false;refresh();}
            else pairStatus.setText(controller.status(),juce::dontSendNotification);
        };
        for(auto* child:std::initializer_list<juce::Component*>{&title,&left,&right,&apply,&pairStatus})addAndMakeVisible(*child);
        lastObservedHeadphoneSelection = isHeadphoneSelected();
        controller.addChangeListener(this);ui::applyThemeRecursively(*this);refresh();
    }
    ~PlaybackOutputPreferences() override{cancelPendingUpdate();controller.removeChangeListener(this);}
    static constexpr int height=140;
    static int preferredHeight(int width) noexcept { return width<720?226:height; }
    std::function<void()> onSelectionContextChanged;
    bool isHeadphoneSelected() const noexcept { return controller.state().selected == PlaybackOutputType::headphones; }
    void activatePage(){if(isShowing())triggerAsyncUpdate();}
    void refresh()
    {
        const juce::ScopedValueSetter<bool> guard(syncing,true);auto names=controller.outputLabels();
        if(names.size()>32)names.resize(32);
        const bool editable=isHeadphoneSelected()&&!controller.editsLocked();for(auto* item:std::initializer_list<juce::Component*>{&left,&right})item->setEnabled(editable);
        const int localLeft=left.getSelectedId()-1,localRight=right.getSelectedId()-1;
        const auto mapping=controller.outputOrder();
        const bool portsChanged=mapping.to!=labelPorts;
        if(pairDirty&&portsChanged)pairTopologyConflict=true;
        if(portsChanged||labels!=names){labelPorts=mapping.to;labels=names;left.clear(juce::dontSendNotification);right.clear(juce::dontSendNotification);for(int i=0;i<(int)names.size();++i){left.addItem("L: "+names[(size_t)i],i+1);right.addItem("R: "+names[(size_t)i],i+1);}}
        const int savedLeft=controller.headphoneOutput(false),savedRight=controller.headphoneOutput(true);
        bool conflict=pairDirty&&(pairTopologyConflict||(savedLeft!=baselineLeft&&localLeft!=baselineLeft&&localLeft!=savedLeft)
            ||(savedRight!=baselineRight&&localRight!=baselineRight&&localRight!=savedRight));
        // An ear without a channel is not in the lists, so nobody could return this draft.
        const auto listed=[&](int output){return output>=0&&output<(int)names.size();};
        if(conflict&&(!listed(savedLeft)||!listed(savedRight))){conflict=pairDirty=false;draftDropped=true;}
        // Nothing is selected while a saved ear has no channel on this device.
        const int nextLeft=pairDirty&&localLeft>=0&&localLeft!=baselineLeft?localLeft:savedLeft;
        const int nextRight=pairDirty&&localRight>=0&&localRight!=baselineRight?localRight:savedRight;
        left.setSelectedId(nextLeft+1,juce::dontSendNotification);right.setSelectedId(nextRight+1,juce::dontSendNotification);
        pairDirty=nextLeft!=savedLeft||nextRight!=savedRight;
        if(!pairDirty)conflict=pairTopologyConflict=false;
        if(!conflict){baselineLeft=savedLeft;baselineRight=savedRight;}
        const bool valid=listed(nextLeft)&&listed(nextRight)&&nextLeft!=nextRight;
        const bool reviewNeeded=isHeadphoneSelected()&&controller.connectionReviewNeeded();
        const auto optional=isHeadphoneSelected()?controller.headphoneOptionalChange(nextLeft,nextRight):HeadphoneOptionals{};
        const auto missing=isHeadphoneSelected()?controller.missingPortText(controller.layoutPositions(),0,0,nextLeft,nextRight):juce::String();
        apply.setEnabled(editable&&mapping.error.isEmpty()&&(pairDirty||reviewNeeded||optional.changes)&&valid&&!conflict&&!optional.overlaps);
        const auto applied=[&]
        {
            const auto order=controller.outputOrder();const auto l=controller.portName(order,savedLeft),r=controller.portName(order,savedRight);
            return juce::String::fromUTF8("현재 적용 L/R")+(l.isNotEmpty()&&r.isNotEmpty()?"("+l+", "+r+")":juce::String());
        };
        const auto text=conflict?(pairTopologyConflict?juce::String::fromUTF8("편집 중 장치 채널이 바뀌었습니다. ")+applied()+juce::String::fromUTF8("로 초안을 되돌린 뒤 실제 채널을 다시 지정하세요."):juce::String::fromUTF8("다른 화면에서 헤드폰 출력을 변경했습니다. ")+applied()+juce::String::fromUTF8("과 충돌한 채널을 맞춰 주세요."))
            :missing.isNotEmpty()?missing
            :!valid?juce::String::fromUTF8("서로 다른 실제 왼쪽·오른쪽 출력을 지정하세요.")
            :optional.overlaps?juce::String::fromUTF8("헤드폰 채널이 사용 중인 SUB·TR 출력과 겹칩니다. 다른 헤드폰 채널을 고르거나 SUB·TR 배정을 고쳐 적용하세요.")
            :!optional.off.empty()?juce::String::fromUTF8("적용하면 헤드폰에서 끄는 출력: ")+controller.outputNames(optional.off)+"."
                +(!optional.blocked?juce::String():juce::String::fromUTF8(optional.ahead.empty()?" 지금 채널에서는 함께 쓸 수 없습니다.":" 일부는 지금 채널에서 함께 쓸 수 없습니다."))
                +(optional.ahead.empty()?juce::String():juce::String::fromUTF8(" 쓰지 않던 출력이 앞 순서로 연결됨: ")+controller.outputNames(optional.ahead)
                    +juce::String::fromUTF8(". SUB·TR을 쓰려면 출력 배정에서 개수를 다시 적용하세요."))
            :optional.changes?juce::String::fromUTF8("헤드폰에 쓰는 SUB·TR 수보다 배정된 출력이 적습니다. 적용하면 배정된 만큼만 씁니다.")
            :pairDirty?juce::String::fromUTF8("헤드폰 L/R 초안입니다. 한 번 적용하면 출력을 준비합니다.")
            :controller.status().isNotEmpty()?controller.status():juce::String::fromUTF8("현재 적용된 헤드폰 물리 출력입니다.");
        pairStatus.setText((draftDropped?juce::String::fromUTF8("장치 채널이 바뀌어 적용하지 않은 초안을 지웠습니다. "):juce::String())+text,juce::dontSendNotification);
        pairStatus.setTooltip(pairStatus.getText());
    }
    void paint(juce::Graphics& g) override{ui::paintCard(g,getLocalBounds(),18.f);}
    void resized() override
    {
        auto a=getLocalBounds().reduced(12);auto heading=a.removeFromTop(32);apply.setBounds(heading.removeFromRight(156));title.setBounds(heading);a.removeFromTop(6);
        auto row=a.removeFromTop(38);
        if(getWidth()<720)
        {left.setBounds(row);a.removeFromTop(12);right.setBounds(a.removeFromTop(38));}
        else
        {left.setBounds(row.removeFromLeft((row.getWidth()-12)/2));row.removeFromLeft(12);right.setBounds(row);}
        pairStatus.setBounds(a.removeFromTop(getWidth()<720?70:34));
    }
private:
    friend struct PlaybackOutputPreferencesTestAccess;
    void changeListenerCallback(juce::ChangeBroadcaster*) override
    {
        const bool headphoneSelection = isHeadphoneSelected();
        if (lastObservedHeadphoneSelection != headphoneSelection)
        {
            lastObservedHeadphoneSelection = headphoneSelection;
            if (onSelectionContextChanged) onSelectionContextChanged();
        }
        activatePage();
    }
    void visibilityChanged() override{if(isShowing())activatePage();else cancelPendingUpdate();}
    void handleAsyncUpdate() override{if(isShowing())refresh();}
    PlaybackOutputController& controller;bool syncing=false,lastObservedHeadphoneSelection=false;juce::StringArray labelPorts;
    std::vector<juce::String> labels;
    juce::Label title,pairStatus;juce::ComboBox left,right;juce::TextButton apply;
    bool pairDirty=false,pairTopologyConflict=false,draftDropped=false;int baselineLeft=-1,baselineRight=-1;
};
}
