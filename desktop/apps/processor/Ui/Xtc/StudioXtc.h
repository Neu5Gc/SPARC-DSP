// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "MainComponent.h"
#include "MasterXtcDesign.h"
#include "../../../measurement/Ui/Common/StudioCards.h"
#include "Ui/Spatial/SpatialRendererComponent.h"
namespace xtc
{
class StudioXtc final:public juce::Component,private juce::Timer
{
    friend struct AudioEngineTestAccess;
    friend struct ProjectPromptTestAccess;
    MainComponent& expert;
    AudioEngine& engine;
    spatial::SpatialRendererComponent& renderer;
    studio::Button load{"BRIR WAV 가져오기",true},result{"측정 결과에서 선택"},measure{"음향 측정으로 이동"},remove{"소스 제거"},apply{"재생에 반영",true};
    using Mode=AudioEngine::ListeningMode;
    using Beat=AudioEngine::StereoPipeline::Beat;
    struct SeatCard final : juce::TextButton
    {
        juce::String description;
        void paintButton(juce::Graphics& g,bool over,bool down) override
        {
            const bool selected=getToggleState();
            auto box=getLocalBounds().toFloat().reduced(1);
            g.setOpacity(isEnabled()?1.f:.6f);
            g.setColour(selected?ui::selectionColour():over||down?ui::bodyColour():ui::cardColour());
            g.fillRoundedRectangle(box,9.f);
            g.setColour(selected||hasKeyboardFocus(true)?ui::signalColour():over?ui::strongBorderColour():ui::borderColour());
            g.drawRoundedRectangle(box,9.f,selected?2.f:1.f);
            g.setColour(selected?ui::signalColour():ui::metaColour());
            g.drawEllipse(16.f,15.f,14.f,14.f,1.5f);
            if(selected)g.fillEllipse(19.f,18.f,8.f,8.f);
            g.setColour(ui::textColour());
            g.setFont(juce::FontOptions(17.f,juce::Font::bold));
            g.drawText(getButtonText(),40,6,getWidth()-52,32,juce::Justification::centredLeft);
            g.setColour(ui::mutedTextColour());
            g.setFont(juce::FontOptions(15.f));
            g.drawFittedText(description,16,39,getWidth()-30,getHeight()-46,juce::Justification::topLeft,2,.9f);
        }
    };
    std::array<SeatCard,2> seats;
    juce::ToggleButton preEq{studio::tr("보정 전 BRIR")};
    juce::ToggleButton tracking{studio::tr("머리 추적")};
    juce::ComboBox generator;
    bool master=false;
    const DesignedFilterSet* published=nullptr;
    Mode mode=Mode::front;
    std::shared_ptr<BrirData> installed;
    bool modeReady=true;
    static Beat::Bank makeBank(const BrirData& data,bool protective)
    {
        return master_xtc::makeBank(data,protective);
    }
    void updateSeat()
    {
        for(int i=0;i<2;++i)seats[i].setToggleState(master&&i==int(mode),juce::dontSendNotification);
        const bool fixed=installed && master && expert.activeStaticFilters
            && expert.activeStaticFilters->summary=="SPARC XTC";
        const auto bank=fixed?makeBank(*installed,mode==Mode::livingRoom):Beat::Bank{};
        modeReady=engine.selectListeningMode(mode,bank,tracking.getToggleState())&&(!fixed||bool(bank));
        repaint();
    }
    studio::Button reset{"피크 초기화"},clear{"기록 초기화"};
    studio::Fold advanced{"고급 XTC 설정"};
    studio::Meters meters;
    juce::Slider gain;
    juce::Label message;
    std::unique_ptr<juce::FileChooser> chooser;
    std::shared_ptr<BrirData> draft,shown;
    juce::String name,counts=studio::tr("클리핑 –    보호 –    오류 –");
    bool active=false;
    void layoutChanged(){renderer.resized();resized();repaint();}
    void sync()
    {
        const auto selection=renderer.listeningSelection();
        const bool playing=(selection.xtc||selection.stereoXtc)&&!engine.isXtcBypassed()&&!draft&&engine.hasActiveFilters();
        const auto source=draft?draft:expert.isPersonalizedStaticModeSelected()?expert.getMeasurement():nullptr;
        if(source!=shown||active!=playing)
        {
            shown=source;active=playing;
            if(!draft)name=shown?shown->describe().upToFirstOccurrenceOf("\n",false,false):juce::String();
            apply.setButtonText(studio::tr(active?"XTC 끄기":"재생에 반영"));
            resized();repaint();
        }
        for(auto& button:seats)button.setEnabled(selection.editable&&!expert.designJobInFlight);
        // Staging a different WAV must not change the playing filter.
        const auto current=(selection.xtc||selection.stereoXtc)&&!engine.isXtcBypassed()
            &&engine.hasActiveFilters()&&expert.isPersonalizedStaticModeSelected()&&!expert.designJobInFlight
            ?(expert.getMeasurement() && expert.getMeasurement()->isPreEq()
                ? expert.getEffectiveMeasurementForAnalysis() : expert.getMeasurement()):nullptr;
        auto& controls=expert.generatorControls;
        generator.setEnabled(selection.editable&&!expert.designJobInFlight);
        generator.setSelectedId(controls.selectedGenerator(),juce::dontSendNotification);
        tracking.setEnabled(generator.isEnabled());
        if(installed!=current || master!=controls.masterSelected || published!=expert.activeStaticFilters.get())
        {
            installed=current;master=controls.masterSelected;published=expert.activeStaticFilters.get();updateSeat();
        }
        apply.setEnabled(selection.editable&&!expert.designJobInFlight);
        if(!draft&&!gain.isMouseButtonDown())gain.setValue(engine.studioGainDb(),juce::dontSendNotification);
    }
    void timerCallback() override
    {
        sync();
        if(isShowing())meters.update(juce::Decibels::gainToDecibels(engine.takeStudioPeak(0),-160.f),
                      juce::Decibels::gainToDecibels(engine.takeStudioPeak(1),-160.f));
        {
            const auto p=engine.getRuntimeOutputPeak();
            const auto summary=studio::tr("클리핑 ")+juce::String((juce::int64)p.clippedSamples)
                +studio::tr("    보호 ")+juce::String((juce::int64)p.protectedSamples)
                +studio::tr("    오류 ")+juce::String((juce::int64)p.nonFiniteSamples);
            if(counts!=summary){counts=summary;repaint();}
        }
    }
    void switchPlayback(bool enabled)
    {
        auto s=renderer.listeningSelection();
        if(!s.editable)return;
        if(enabled)
        {
            if(!shown)return;
            if(!expert.isPersonalizedStaticModeSelected())
            {
                expert.sourceFamilyBox.setSelectedId(1,juce::sendNotificationSync);
                expert.sourceLayoutBox.setSelectedId(1,juce::sendNotificationSync);
            }
            engine.setXtcInputGainDb(float(gain.getValue()));
            expert.startupBypassRestorePending=true;
            expert.startupBypassState=false;
            expert.setMeasurement(draft ? shown->taggedPreEq(preEq.getToggleState()) : shown,studio::tr("BRIR로 XTC 필터를 준비하고 있습니다."));
            if(expert.designJobInFlight)expert.studioApplyGeneration=expert.latestDesignGeneration.load();
            draft.reset();
            renderer.editListeningSelection(s.bedDirect||s.stereo,true);
        }
        else
        {
            engine.setXtcBypassed(true);
            if(s.stereo)renderer.editConventionalPlayback();else renderer.editListeningSelection(false,false);
        }
        sync();
    }
public:
    juce::String materialName() const
    {
        if(draft)return name;
        if(auto source=expert.isPersonalizedStaticModeSelected()?expert.getMeasurement():nullptr)
        {
            if(source->getSourceFile()!=juce::File())return source->getSourceFile().getFileName();
            return source->describe().upToFirstOccurrenceOf("\n",false,false);
        }
        return {};
    }
    std::function<void()> chooseResult,openMeasurement;
    std::function<void(juce::String)> onLoadError;
    void chooseWav(){if(!expert.designJobInFlight)load.onClick();}
    StudioXtc(MainComponent& component,spatial::SpatialRendererComponent& space)
        :expert(component),engine(component.audioEngine),renderer(space)
    {
        for(auto* c:std::initializer_list<juce::Component*>{&load,&result,&measure,&remove,&apply,&gain,&meters,&reset,&clear,&advanced,&message})
            addAndMakeVisible(c);
        const char* titles[]={"분리 우선","음색 우선"};
        const char* descriptions[]={"정면에 앉아 들을 때 좌우 소리를 가장 또렷하게 분리",
                                    "거실 울림이 있어도 원래 음색을 자연스럽게 유지"};
        for(int i=0;i<2;++i)
        {
            auto& button=seats[i];
            addAndMakeVisible(button);
            button.setComponentID("studio.xtc.seat."+juce::String(i));
            button.setButtonText(studio::tr(titles[i]));
            button.description=studio::tr(descriptions[i]);
            button.setDescription(button.description);
            button.setTooltip(studio::tr("선택하면 SPARC XTC로 설계합니다. 머리 추적 설정은 유지됩니다."));
            button.setToggleState(false,juce::dontSendNotification);
            button.onClick=[this,i]{
                const bool changed=mode!=Mode(i);
                mode=Mode(i);
                expert.generatorControls.protectRoom=i==1;
                if(!master)
                    generator.setSelectedId(GeneratorSettingsComponent::masterId,juce::sendNotificationSync);
                else if(changed)
                {
                    ++expert.designInputRevision;
                    expert.queueAutoDesignRefresh();
                }
                updateSeat();
            };
        }
        addAndMakeVisible(generator);
        generator.setComponentID("studio.xtc.generator");
        generator.addItem(studio::tr("정규화 역필터"),1+int(generation::GeneratorKind::regularized));
        generator.addItem("RACE",1+int(generation::GeneratorKind::race));
        generator.addItem("SPARC XTC",GeneratorSettingsComponent::masterId);
        generator.setScrollWheelEnabled(false);
        generator.onChange=[this]{expert.generatorControls.chooseGenerator(generator.getSelectedId());sync();};
        addAndMakeVisible(tracking);
        addChildComponent(preEq);
        preEq.setComponentID("studio.xtc.preEq");
        preEq.setTooltip(studio::tr("보정 전 측정에만 선택하세요. 디지털 출력 EQ가 바뀌면 원본에서 XTC를 다시 설계합니다. 스피커나 청취 위치 등 물리 배치가 바뀔 때만 다시 측정하세요."));
        tracking.setComponentID("studio.xtc.tracking");
        tracking.onClick=[this]{engine.setSeatTracking(tracking.getToggleState());};
        tracking.setTooltip(studio::tr("두 음향 모드에서 독립적으로 켜고 끌 수 있습니다. 추적 입력은 장치 설정에서 연결하세요."));
        addChildComponent(expert);
        advanced.setComponentID("studio.xtc.expert");
        load.setComponentID("studio.xtc.import");result.setComponentID("studio.xtc.result");
        gain.setRange(-18.,0.,.1);gain.setTextValueSuffix(" dB");gain.setSliderStyle(juce::Slider::LinearHorizontal);
        gain.setTextBoxStyle(juce::Slider::TextBoxRight,false,86,30);
        gain.setValue(juce::jlimit(-18.,0.,double(engine.studioGainDb())),juce::dontSendNotification);
        gain.onValueChange=[this]{if(active&&!draft)engine.setXtcInputGainDb(float(gain.getValue()));};
        message.setJustificationType(juce::Justification::centred);
        load.onClick=[this]
        {
            chooser=std::make_unique<juce::FileChooser>(studio::tr("4채널 BRIR WAV 선택"),expert.appStateStore.getSharedBrirDirectory(),"*.wav");
            chooser->launchAsync(juce::FileBrowserComponent::openMode|juce::FileBrowserComponent::canSelectFiles,
                [safe=juce::Component::SafePointer<StudioXtc>(this)](const auto& dialog)
                {
                    const auto file=dialog.getResult();
                    if(!safe||!safe->isEnabled()||!file.existsAsFile())return;
                    auto read=BrirData::loadFromFile(file,safe->engine.getFormatManager());
                    if(!read){if(safe->onLoadError)safe->onLoadError(read.error);else safe->message.setText(read.error,juce::dontSendNotification);return;}
                    safe->stage(read.data,file.getFileName());
                });
        };
        measure.setComponentID("studio.xtc.measure");
        measure.onClick=[this]{if(openMeasurement)openMeasurement();};
        result.onClick=[this]{if(chooseResult)chooseResult();};
        remove.onClick=[this]
        {
            if(!draft)
            {
                if(active)switchPlayback(false);
                expert.clearActiveDesign();
                expert.setMeasurement(nullptr,studio::tr("BRIR 소스를 제거했습니다."),false,false);
            }
            draft.reset();sync();
        };
        apply.onClick=[this]{switchPlayback(!active);};
        reset.onClick=[this]{meters.reset();};
        clear.onClick=[this]{engine.resetRuntimeOutputPeak();meters.reset();};
        advanced.onClick=[this]{layoutChanged();};
        timerCallback();resized();
    }
    void stage(std::shared_ptr<BrirData> source,const juce::String& label)
    {
        if(!source)return;
        preEq.setToggleState(source->isPreEq(),juce::dontSendNotification);
        message.setText({},juce::dontSendNotification);draft=std::move(source);name=label;sync();
    }
    void visibilityChanged() override
    {
        if(isShowing())sync();
        // A design can finish after leaving this page.
        startTimerHz(isShowing()?24:5);
    }
    bool expanded() const {return advanced.getToggleState();}
    int preferredHeight(int width) const
    {
        return 612+(expanded()?expert.getPreferredContentHeight(width)+12:0);
    }
    void resized() override
    {
        const int w=getWidth(),centre=w/2;
        const bool ready=bool(shown);
        load.setVisible(!ready);result.setVisible(!ready);measure.setVisible(!ready);message.setVisible(!ready);
        apply.setVisible(ready);remove.setVisible(ready);gain.setVisible(ready);
        generator.setBounds(128,218,juce::jmin(285,w/3),40);
        tracking.setBounds(w/2+16,218,135,40);
        preEq.setVisible(bool(draft));
        preEq.setBounds(22,198,w-44,20);
        const int stride=(w-44+12)/2;
        for(int i=0;i<2;++i)
        {
            const int x=22+i*stride;
            seats[i].setBounds(x,276,i==1?w-22-x:stride-12,90);
        }
        const int slot=juce::jmin(200,(w-20)/3);
        load.setBounds(centre-slot*3/2,158,slot-6,40);
        measure.setBounds(load.getRight()+6,158,slot-6,40);
        result.setBounds(measure.getRight()+6,158,slot-6,40);
        message.setBounds(20,194,w-40,22);
        remove.setBounds(w-140,104,120,40);gain.setBounds(116,158,w-336,40);apply.setBounds(w-200,158,178,40);
        reset.setBounds(w-152,416,130,40);meters.setBounds(22,460,w-44,88);
        clear.setBounds(w-330,560,130,40);
        advanced.setBounds(w-190,560,190,40);
        expert.setVisible(expanded());
        if(expanded())expert.setBounds(0,612,w,expert.getPreferredContentHeight(w));
    }
    void paint(juce::Graphics& g) override
    {
        using namespace studio;
        const int w=getWidth();
        steps(g,{0,0,w,56},!shown?1:active?3:2,{"BRIR 소스 준비","설계 검토","재생 반영"});
        card(g,{0,70,w,322},shown?tr("설계 검토"):juce::String());
        if(!shown)
        {
            const bool headphones=renderer.listeningSelection().headphones;
            text(g,tr(headphones?"가상 스피커 BRIR 필요":"양귀 BRIR 필요"),{0,82,w,36},22,true,juce::Justification::centred);
            text(g,tr(headphones?"두 귀에서 측정한 실내 임펄스 응답으로 스피커 간 누화를 보정합니다.":"FL·FR에서 두 귀까지 측정한 4경로 BRIR를 연결하세요. 보정 전 측정은 가져온 뒤 표시하세요."),{10,118,w-20,30},16,false,juce::Justification::centred);
        }
        else
        {
            text(g,name,{22,116,w-180,30});
            text(g,tr("보정 이득"),{22,159,92,36});
        }
        if(!draft && shown && shown->isPreEq() && modeReady)
            text(g,tr("원본 BRIR · 디지털 EQ 변경 시 자동 재설계 · 물리 배치 변경 시 재측정"),{22,196,w-44,22},14);
        if(!draft&&!modeReady&&shown)
            text(g,tr("응답의 형식과 좌우 도착 순서를 확인하세요."),{22,196,w-44,22},15,false,juce::Justification::centred);
        text(g,tr("필터 생성기"),{22,218,102,40},15,true);
        text(g,tr(master?"두 모드에서 독립 설정":"아래 모드 선택 시 SPARC XTC 사용"),{w/2+144,218,w/2-164,40},14);
        card(g,{0,406,w,146},tr("실시간 출력 피크"));
        g.setColour(ui::cardColour());
        g.fillRoundedRectangle(0.f,560.f,float(w-342),40.f,8.f);
        text(g,counts,{18,560,w-364,40});
    }
};
}
