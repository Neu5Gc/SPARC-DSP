// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "MainComponent.h"
#include "../../../measurement/Ui/Common/StudioCards.h"
#include "Ui/Spatial/SpatialRendererComponent.h"
namespace xtc
{
class StudioXtc final:public juce::Component,private juce::Timer
{
    friend struct AudioEngineTestAccess;
    MainComponent& expert;
    AudioEngine& engine;
    spatial::SpatialRendererComponent& renderer;
    studio::Button load{"BRIR WAV 가져오기",true},result{"측정 결과에서 선택"},remove{"소스 제거"},apply{"재생에 반영",true};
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
            g.setFont(juce::FontOptions(16.f,juce::Font::bold));
            g.drawText(getButtonText(),40,6,getWidth()-52,32,juce::Justification::centredLeft);
            g.setColour(ui::mutedTextColour());
            g.setFont(juce::FontOptions(15.f));
            g.drawFittedText(description,16,39,getWidth()-30,getHeight()-46,juce::Justification::topLeft,2,.9f);
        }
    };
    std::array<SeatCard,3> seats;
    Mode mode=Mode::front;
    std::shared_ptr<BrirData> installed;
    bool modeReady=true;
    // A bounded first-order inverse of the two measured cross paths.
    // In reflective rooms reduce the correction as late energy increases.
    static Beat::Bank makeBank(const BrirData& data,bool protective)
    {
        if(data.getSampleRate()!=48000)return {};
        float matrix[4*Beat::activeTaps]{};
        matrix[0]=matrix[3]=1.f;
        const auto peak=[](const auto& v){
            return int(std::max_element(v.begin(),v.end(),[](float a,float b){return std::abs(a)<std::abs(b);})-v.begin());
        };
        for(int input=0;input<2;++input)
        {
            const auto& direct=data.getChannel(ResponseChannel(input?0:3));
            const auto& cross=data.getChannel(ResponseChannel(input?2:1));
            if(direct.empty()||cross.empty())return {};
            const int d=peak(direct),x=peak(cross),lag=x-d;
            if(lag<0||lag>=Beat::activeTaps||std::abs(direct[d])<1.e-8f)return {};
            double energy=0,late=0;
            for(int k=0;k<int(cross.size());++k)
            {
                const double e=double(cross[k])*cross[k];
                energy+=e;
                if(k>x+96)late+=e;
            }
            const float limit=protective?float(.15/(1.+late/std::max(energy,1.e-15))):.30f;
            matrix[4*lag+2-input]=-juce::jlimit(-limit,limit,cross[x]/direct[d]);
        }
        return Beat::Bank::certifyR3(matrix,std::size(matrix));
    }
    void updateSeat()
    {
        for(int i=0;i<3;++i)seats[i].setToggleState(i==int(mode),juce::dontSendNotification);
        const bool fixed=installed && mode!=Mode::tracking;
        const auto bank=fixed?makeBank(*installed,mode==Mode::livingRoom):Beat::Bank{};
        modeReady=engine.selectListeningMode(mode,bank)&&(!fixed||bool(bank));
        repaint();
    }
    studio::Button reset{"피크 초기화"},clear{"기록 초기화"};
    studio::Fold diagnosis{"상세 진단"},advanced{"전문 XTC 설정"};
    studio::Meters meters;
    juce::Slider gain;
    juce::Label message;
    std::unique_ptr<juce::FileChooser> chooser;
    std::shared_ptr<BrirData> draft,shown;
    juce::String name,counts;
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
            ?expert.getMeasurement():nullptr;
        if(installed!=current){installed=current;updateSeat();}
        apply.setEnabled(selection.editable&&!expert.designJobInFlight);
        if(!draft&&!gain.isMouseButtonDown())gain.setValue(engine.studioGainDb(),juce::dontSendNotification);
    }
    void timerCallback() override
    {
        sync();
        if(!isShowing())return;
        meters.update(juce::Decibels::gainToDecibels(engine.takeStudioPeak(0),-160.f),
                      juce::Decibels::gainToDecibels(engine.takeStudioPeak(1),-160.f));
        if(diagnosis.getToggleState())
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
            expert.setMeasurement(shown,studio::tr("BRIR로 XTC 필터를 준비하고 있습니다."));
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
    std::function<void()> chooseResult;
    std::function<void(juce::String)> onLoadError;
    void chooseWav(){if(!expert.designJobInFlight)load.onClick();}
    StudioXtc(MainComponent& component,spatial::SpatialRendererComponent& space)
        :expert(component),engine(component.audioEngine),renderer(space)
    {
        for(auto* c:std::initializer_list<juce::Component*>{&load,&result,&remove,&apply,&gain,&meters,&reset,&clear,&diagnosis,&advanced,&message})
            addAndMakeVisible(c);
        const char* titles[]={"정면 초정밀","잔향 거실 보호","이동 추적 안전"};
        const char* descriptions[]={"정면에 앉아 들을 때 좌우 소리를 가장 또렷하게 분리",
                                    "거실 울림이 있어도 원래 음색을 자연스럽게 유지",
                                    "고개를 움직이거나 추적이 끊겨도 끊김 없이 보호"};
        for(int i=0;i<3;++i)
        {
            auto& button=seats[i];
            addAndMakeVisible(button);
            button.setComponentID("studio.xtc.seat."+juce::String(i));
            button.setButtonText(studio::tr(titles[i]));
            button.description=studio::tr(descriptions[i]);
            button.setDescription(button.description);
            button.setToggleState(i==0,juce::dontSendNotification);
            button.onClick=[this,i]{mode=Mode(i);updateSeat();};
        }
        addChildComponent(expert);
        advanced.setComponentID("studio.xtc.expert");diagnosis.setComponentID("studio.xtc.diagnostics");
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
        advanced.onClick=diagnosis.onClick=[this]{layoutChanged();};
        sync();resized();
    }
    void stage(std::shared_ptr<BrirData> source,const juce::String& label)
    {
        if(!source)return;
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
        return 600+(diagnosis.getToggleState()?52:0)+(expanded()?expert.getPreferredContentHeight(width)+12:0);
    }
    void resized() override
    {
        const int w=getWidth(),centre=w/2,extra=diagnosis.getToggleState()?52:0;
        const bool ready=bool(shown);
        load.setVisible(!ready);result.setVisible(!ready);message.setVisible(!ready);
        apply.setVisible(ready);remove.setVisible(ready);gain.setVisible(ready);
        const int stride=(w-44+12)/3;
        for(int i=0;i<3;++i)
        {
            const int x=22+i*stride;
            seats[i].setBounds(x,218,i==2?w-22-x:stride-12,90);
        }
        load.setBounds(centre-200,158,190,38);result.setBounds(centre+4,158,196,38);
        message.setBounds(20,194,w-40,22);
        remove.setBounds(w-140,104,120,38);gain.setBounds(116,158,w-336,38);apply.setBounds(w-200,158,178,38);
        reset.setBounds(w-152,350,130,38);meters.setBounds(22,394,w-44,88);
        diagnosis.setBounds(0,488,w,44);clear.setVisible(extra>0);clear.setBounds(w-152,538,130,38);
        advanced.setBounds(0,546+extra,w,48);
        expert.setVisible(expanded());
        if(expanded())expert.setBounds(0,612+extra,w,expert.getPreferredContentHeight(w));
    }
    void paint(juce::Graphics& g) override
    {
        using namespace studio;
        const int w=getWidth();
        steps(g,{0,0,w,56},!shown?1:active?3:2,{"BRIR 소스 준비","설계 검토","재생 반영"});
        card(g,{0,70,w,256},shown?tr("설계 검토"):juce::String());
        if(!shown)
        {
            text(g,tr("BRIR 소스를 준비하세요"),{0,82,w,36},22,true,juce::Justification::centred);
            text(g,tr("두 귀에서 측정한 실내 임펄스 응답으로 스피커 간 누화를 보정합니다."),{10,118,w-20,30},16,false,juce::Justification::centred);
        }
        else
        {
            text(g,name,{22,116,w-180,30});
            text(g,tr("보정 이득"),{22,159,92,36});
        }
        if(!modeReady&&shown)
            text(g,tr("응답의 형식과 좌우 도착 순서를 확인하세요."),{22,196,w-44,22},15,false,juce::Justification::centred);
        card(g,{0,340,w,146},tr("실시간 출력 피크"));
        if(diagnosis.getToggleState())text(g,counts,{22,536,w-190,40});
    }
};
}
