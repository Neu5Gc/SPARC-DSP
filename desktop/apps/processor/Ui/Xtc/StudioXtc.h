// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "MainComponent.h"
#include "../../../measurement/Ui/Common/StudioCards.h"
#include "Ui/Spatial/SpatialRendererComponent.h"
namespace xtc
{
class StudioXtc final:public juce::Component,private juce::Timer
{
    MainComponent& expert;
    AudioEngine& engine;
    spatial::SpatialRendererComponent& renderer;
    studio::Button load{"BRIR WAV 가져오기",true},result{"측정 결과에서 선택"},remove{"소스 제거"},apply{"재생에 반영",true};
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
        apply.setEnabled(selection.editable&&!expert.designJobInFlight);
        if(!draft&&!gain.isMouseButtonDown())gain.setValue(engine.studioGainDb(),juce::dontSendNotification);
    }
    void timerCallback() override
    {
        if(!isShowing()){stopTimer();return;}
        sync();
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
        if(isShowing()){sync();startTimerHz(24);}else stopTimer();
    }
    bool expanded() const {return advanced.getToggleState();}
    int preferredHeight(int width) const
    {
        return 548+(diagnosis.getToggleState()?52:0)+(expanded()?expert.getPreferredContentHeight(width)+12:0);
    }
    void resized() override
    {
        const int w=getWidth(),centre=w/2,extra=diagnosis.getToggleState()?52:0;
        const bool ready=bool(shown);
        load.setVisible(!ready);result.setVisible(!ready);message.setVisible(!ready);
        apply.setVisible(ready);remove.setVisible(ready);gain.setVisible(ready);
        load.setBounds(centre-200,202,190,38);result.setBounds(centre+4,202,196,38);
        message.setBounds(20,242,w-40,30);
        remove.setBounds(w-140,116,120,38);gain.setBounds(116,159,w-140,38);apply.setBounds(22,210,w-44,38);
        reset.setBounds(w-152,298,130,38);meters.setBounds(22,342,w-44,88);
        diagnosis.setBounds(0,436,w,44);clear.setVisible(extra>0);clear.setBounds(w-152,486,130,38);
        advanced.setBounds(0,494+extra,w,48);
        expert.setVisible(expanded());
        if(expanded())expert.setBounds(0,560+extra,w,expert.getPreferredContentHeight(w));
    }
    void paint(juce::Graphics& g) override
    {
        using namespace studio;
        const int w=getWidth();
        steps(g,{0,0,w,56},!shown?1:active?3:2,{"BRIR 소스 준비","설계 검토","재생 반영"});
        card(g,{0,70,w,204},shown?tr("설계 검토"):juce::String());
        if(!shown)
        {
            text(g,tr("BRIR 소스를 준비하세요"),{0,108,w,36},22,true,juce::Justification::centred);
            text(g,tr("두 귀에서 측정한 실내 임펄스 응답으로 스피커 간 누화를 보정합니다."),{10,150,w-20,30},16,false,juce::Justification::centred);
        }
        else
        {
            text(g,name,{22,116,w-180,30});
            text(g,tr("보정 이득"),{22,159,92,36});
        }
        card(g,{0,288,w,146},tr("실시간 출력 피크"));
        if(diagnosis.getToggleState())text(g,counts,{22,484,w-190,40});
    }
};
}
